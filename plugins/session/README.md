# writ.session

Append-only JSONL session log, pure projection, resume and session control.
Part of [writ](../../README.md).

## Session persistence and resume

`plugins/session` implements `writ.core.SessionStore` as an **append-only JSONL event log** (v2)
plus a pure projection; original user/assistant/tool/reasoning messages are never edited or
deleted. The session file lives under `~/.writ/sessions/<id>.jsonl` by default; `WRIT_SESSION_DIR`
overrides the directory.

- Every log record is a `SessionEvent` with monotonic `seq` and `kind`: `meta` (v2 header),
  `message` (verbatim `Message`, including any `images` references — metadata only, never image
  bytes; old records without the field decode with an empty list), `compaction` (`CompactionCheckpoint` with `shadowFromSeq`,
  `shadowThroughSeq`, `summary`, cumulative `readFiles`/`modifiedFiles`, `keptFromSeq`, optional
  `anchorSeq`, `strategy`, `tokensBefore`, `tokensAfter`, message counts), or `shadow`
  (`fromSeq`/`throughSeq`/`reason`).
- `SessionStore.messages()` is derived by the pure functions `writ.core.project_log` /
  `project_messages`: apply shadow ranges, apply the latest active compaction checkpoint
  (summary system message + optional verbatim goal anchor + message events from `keptFromSeq`
  onward), and repair tool-call/result pairing. `SessionStore.len()` is the projected count;
  `events()` exposes the raw log truth. `ProjectionOptions` / `project_messages_with` allow the
  same log to produce raw/debug views (`raw_messages`), time-travel replay (`throughSeq`), or
  future budget/retention views without touching the log.
- `/compact` and auto-compaction append a checkpoint; the raw events stay recoverable for audit,
  replay and strategy changes. A checkpoint is committed only if the projected view is strictly
  smaller; summary failure or a non-shrinking projection leaves the log/projection untouched.
- `/clear`, failed-turn rollback (`reason: "rollback"`), and `SessionHistory.rewind_to` append
  shadow markers instead of rewriting the file; events after the marker remain visible.
  `SessionControl.branch_to` copies the log events before the target user message into a fresh
  branch session file, leaving the original file untouched.
- Every log line is a v2 event (`v`, `seq`, `kind`, payload); unparseable lines are skipped by the
  tolerant reader.
- New sessions are materialized lazily: opening writ, `/new`, or a fresh `--session` writes no
  file until the first user/assistant message (setup/clear entries stay in memory), so entering
  and immediately leaving produces no 0-message session file. The same rule applies when
  resuming an empty file. This follows pi (`_hasConversation()` before `_persist`) and dsh
  (session persistence creates a pending handle whose artifact appears on first append/flush).

```sh
./writ                        # new session (file appears on first message: sess-<timestamp>.jsonl)
./writ --resume               # open the interactive session picker (-r is an alias)
./writ --resume <id>          # resume a named session directly
./writ -r <id>                # short alias for direct resume
./writ --session <id>         # use a specific session id
./writ sessions               # list saved sessions with message counts (CLI)
```

In the TUI: `/sessions` and bare `/resume` open the searchable session picker (current marked,
with first-prompt previews; type to fuzzy-match id, prompt, or path, `Enter` resumes, `Ctrl+N` starts a new
session, and `Esc` closes). In the `writ -r` startup picker, `Esc`/`Ctrl-C` cancels and exits.
`/resume <id>` switches directly to a saved session and restores its transcript, `/new` starts a
fresh session (its file appears on the first message), `/compact` summarizes
the conversation, `/clear` empties the current session.

A resumed session restores its projected messages into the transcript on startup. `/clear`
clears the transcript view and appends a `clear` shadow marker to the session log (the original
JSONL events remain). A profile with `"session": "memory"` passes an empty path and keeps the
append-only log in memory only.

## Metadata service integration

`FileSession` keeps the append-only JSONL event log as the canonical session truth and uses
`writ.core.SessionMetadata` (today `writ.store.SqliteMetadataStore`) for derived session index
entries (`messages`, rough `tokens`, path, file mtime). Provider/model/effort selection changes
are appended as log-only `prefs` events (`EVENT_PREFS`, carrying `provider`, `model`, `effort`
and a monotonic `atNs`), so a resumed session restores the last selection from canonical history
and the change trail is auditable; consecutive identical selections are deduplicated. Legacy
logs without `prefs` events fall back to the derived `session_prefs` table until a new event is
appended. `SessionControl.list()` reads the index and revalidates it against the JSONL file
mtime, rescanning stale entries; log-only job/inbox/prune/prefs events do not re-upsert the
index. `writ.core.NoMetadataStore` keeps memory-only/no-persistence compositions inert.
