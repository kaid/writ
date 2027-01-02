# `writ.memory`

Evidence-backed curated memory with autonomous maintenance and exception-only human reports.
Full architecture and rationale are in [DESIGN.md](DESIGN.md).

## Enable

`writ.memory` is a trusted compile-time plugin and Blood layer composition. Add `"writ.memory"`
to the profile's `plugins` list (this repository's local `writ.profile.json` includes it):

```json
{ "plugins": ["writ.core", "writ.session", "writ.memory", "writ.tui"] }
```

Required layer composition (wired in `tui/main.blood`):

- `SqliteMemoryStore` (`plugins/store/memory_store.blood`) implements `writ.core.MemoryStore` in
  the shared `writ.db` / `WRIT_STORE_DB`;
- `LocalMemory` implements `writ.core.Memory` using `MemoryStore`, `Recall`, `RecallStore`,
  `SessionMetadata` and the configured `Model`;
- `MemoryTurnContext` implements `writ.core.TurnContext` for non-persisted turn overlays.

`writ.core.default_profile()` includes `writ.memory` so all projects (including sessions outside
the Writ repo) enable recall/memory automatically. `WRIT_MEMORY_AUTO=0` disables scheduled runs
while keeping manual commands and read-only retrieval active. Set `WRIT_MEMORY_AUTO=0` to disable the in-process daily
timer while keeping manual commands and read-only retrieval active.

## How the model sees memory

- **Automatic turn context**: each user turn queries `Memory.auto_context` once and injects at most
  5 active project/user preferences or constraints (default cap 2400 bytes), reserving up to two slots
for cross-project `user` rules so project constraints cannot crowd out language/safety preferences. `DefaultLoop` inserts
  them in a temporary copy of `ModelRequest.messages` immediately before the user's prompt. They
  are never appended to `SessionStore`, never shown as fake user bubbles and never fed into
  compaction/summarization. Quarantined and superseded items are excluded.
- **On-demand Code Mode search**: `await memory.search({ query, scope, cwd?, kind?, limit? })` is
  preloaded in Code Mode and calls `Memory.search` directly. It is **read-only** and does not
  appear in provider `ToolSpec`s. Verify evidence with existing `recall.context(...)`.
- **Static prompt hint**: the `codemode` prompt section explains when and how to use these APIs.

## Autonomous maintenance

`LocalMemory.maintain`:

1. Acquires a SQLite lease (10 min TTL) and skips scheduled runs if a scheduled run succeeded
   within 20 hours.
2. Syncs `Recall` and reads new messages per JSONL source according to stored watermarks. The first
   non-backfill run only inspects the last 20 events of each source (up to 4 sources per manual run,
   2 per scheduled run) rather than rescanning all history. Pass `backfill` to start from seq 0.
3. Calls the active model through `Model.complete` with no tools and a strict JSON response
   contract (one bounded retry on malformed JSON). Evidence `session_id` + `seq` + `quote` is
   verified against indexed original messages; path/role come from the database, not model text.
4. Applies deterministic policy:
   - user-backed preferences/constraints with sufficient confidence auto-apply;
   - lessons/facts/decisions require user backing or corroboration across sessions;
   - scope uncertain between global/project narrows to project (`user` scope needs explicit global
     wording cues such as "所有项目" / "全局规则" — bare technical "全局变量" is not a global cue);
   - duplicates merge evidence; verified `supersede` marks old items superseded, never deletes proof;
   - `conflict` items become `quarantined` and open a report; secrets and low-value noise are skipped.
5. Risky operations (`supersede`, `conflict`, user-global scope) also pass an independent JSON
   verifier `Model.complete` call, subject to a per-run verifier budget (default 4).
6. Commits item changes, before/after operation journal rows, reports and watermarks in one SQLite
   transaction. Failed batches do not advance their source watermarks.

Every run gets a `run_id` and can be rolled back as a unit (`Memory.rollback` restores item
snapshots in reverse journal order).

## Human triggers and reports (trusted control plane)

TUI commands (handled by the frontend, not sent to the model):

- `/memory` or `/memory review` — open the memory report panel:
  `↑↓` select, `Enter`/`y` accept, `x` reject, `d` snooze, `q` close.
- `/memory run` — queue manual maintenance on a **dedicated memory worker task** so the main agent
  loop is not blocked. A completion notice summarizes changes without demanding diff review.

CLI commands (JSON output):

```sh
writ memory status
writ memory run                 # manual bounded incremental run
writ memory run backfill        # explicitly include history from seq 0 (still source-capped per run)
writ memory run --trigger scheduled  # idempotent daily form, for cron/launchd
writ memory review              # pending reports as JSON
writ memory search [query]      # active curated items as JSON
writ memory decide <report-id> accept   # also reject | snooze
writ memory rollback <run-id>
```

Only explicit user-facing frontend/CLI paths call `Memory.decide`. Code Mode deliberately exposes
no `decide`, `rollback` or `maintain` methods, so the model cannot approve its own proposals.

## Daily timer

When `writ.memory` is enabled and `WRIT_MEMORY_AUTO` is not `0`, the TUI spawns a lightweight timer
task targeting 04:00 UTC (and every 24h thereafter). It only enqueues jobs onto the dedicated memory
worker queue. Restart duplicates are suppressed by the service's 20-hour scheduled-run idempotency.

For runs while no Writ process is open, use your OS scheduler (macOS `launchd` or systemd timer) to
invoke `writ memory run --trigger scheduled` with `WRIT_PROFILE` pointing at an enabled profile.
No daemon is installed by the plugin itself.

## Privacy and safety

- Curated memories store original quotes and `(session_id, path, seq)` provenance; `Recall` can
  re-read surrounding original messages at any time.
- Secret-like tokens/keys are blocked from curated writes.
- Curated auto-context excludes quarantined/superseded/archived entries and only applies to its
  recorded project cwd (plus `user`-scoped global entries).
- Maintenance model calls run without tools; the plugin never auto-edits `AGENTS.md`, skills, lint
  or repository code.
