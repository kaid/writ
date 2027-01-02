# writ.background

Background jobs: the in-memory job registry (`writ.core.Jobs`) and the model-facing job tools
(`job_output` / `job_list` / `job_kill`) as a `writ.core.Tools` wrapper. Part of
[writ](../../README.md). The target design (registry seam, producer contract, completion
notices, metadata seam) is [DESIGN.md](DESIGN.md); this file describes what is implemented.

## Background jobs

Two layers compose the feature:

- `LocalJobs(JobsConfig { cwd, dir, enabled })` provides `writ.core.Jobs`. It owns job identity
  (`<kind>-<n>`), the owner session id, lifecycle state, the output ring and its two readers (the
  model's consuming cursor and non-consuming offset reads), cancellation requests and the commit
  events drained by `poll(owner)`. Live state stays in memory for the life of the process.
- `BackgroundTools(JobsConfig)` wraps `writ.core.Tools` and appends the job controls while
  `Jobs.available()`:

  - `job_output {job_id, wait?, timeout_ms?}` — read the job's **new** output since the previous
    read (consuming cursor), stdout first then one `[stderr]` section, `log` narration never
    reaches the model; the producer `result` is delivered once after settlement. Every response
    ends with `[status: <word> · <detail> · <elapsed>s]`. `wait: true` blocks until the job
    settles, the timeout elapses (default 30 s, clamped to 600 s), the user steers, or the turn
    is cancelled, and leaves the job running. Settlement and cancellation wake the waiter
    through `Jobs.wait`'s registry channel (no sleep loop); a human-authored next-step steer
    releases it too and the result's detail reads `user steered` (or `cancelled` after a turn
    cancel). Completion notices (`source: "job"`) never release a wait.
  - `job_list` — `<id> [<kind>] <status> — <label>` for the caller's session, or
    `(no background jobs)`.
  - `job_kill {job_id, reason?}` — request cancellation. `kill` itself never signals: it marks
    the job `stopping` and sets the cancellation flag the producer (or the registry's pump for a
    detached process job: SIGTERM to the process group, SIGKILL after 2 s) acts on; the job
    settles as `killed` only once its work actually stops.

`QueueJobRunner()` is the `writ.core.JobRunner` layer: `codemode` and `subagent` cannot run
detached on their own, so they register a job and queue a data-only `JobTask` (tool name +
arguments). The frontend runs one long-lived runner task (`next()` → `writ.core.Tools.call` on
the tool's foreground path → `Jobs.settle` → `finish`); `job_kill` before the task starts drops it
(settled `killed before start`), and a running task is reported `killed` when it returns.
`writ.core.NoJobRunner` is the inert default for compositions without a runner.

`bash` (in `plugins/tools`) is the process producer today: every call is registered as a job while the
registry is available. `run_in_background: true` returns the job id at once; a foreground
command that outlives its timeout is **promoted** to a background job (same id, not killed); a
finished job's output is pulled from the producer's capture file in bounded chunks, and its exit
code comes from the `<capture>.exit` sidecar the shell wrapper writes with an `EXIT` trap.

`WRIT_JOBS_DIR` overrides the default `~/.writ/jobs`; `WRIT_MCP_CONFIG` overrides the MCP config
path. The TUI poller drains `Jobs.poll(owner)` every ~640 ms: `Settled` events post the
`background job <id> finished` notice into the transcript, and an open `/jobs` panel refreshes
from `Jobs.list(owner)` on the same pump (each row carries elapsed time and exit code/detail;
the focused row shows a bounded output tail, and `Enter` kills in two presses within 4 s). The
status row shows a running-jobs count. `WRIT_JOBS_WAKE=quiet` keeps completion notices pending
for the next user turn instead of opening a wakeup turn; `WRIT_MAX_WAKES=<n>` (alias
`WRIT_JOBS_MAX_WAKES`) caps
consecutive idle wakeup turns (0/unset = unlimited) — past the cap a notice stays pending until
the next user-authored prompt, which refills the budget.

On startup `Jobs.recover(owner)` adopts durable `JobMetadataStore` records this process has not
seen: terminal records become history rows, a still-alive pid keeps running (the pump pulls its
log and settles it later), a dead orphan settles from its `<log>.exit` sidecar, and the store is
pruned (settled records older than 7 days or beyond 200 entries). Recovered history and orphans
that settled while no process was polling never emit a completion notice: their output remains
readable via `job_output`, but resuming a session must not auto-wake on a stale notice. The TUI
also drops any still-pending `source: "job"` inbox notice when it opens/resumes a session.

## Completion notices and session records

When a job settles the registry builds one model-facing notice (`background job <id> (<kind>:
<label>) finished [status: …]. Output:` plus the unread output and result, capped at
`INLINE_OUTPUT_BYTES`). If the unread output is larger than the cap the notice only points at
`job_output` and the consuming read is left intact; otherwise the notice spends the read
(cursor advanced, result delivered), so output is never delivered twice. The notice is delivered
once into the session inbox (`writ.core.Inbox`, `next-step` lane, `Message.source = "job"`)
when the settlement's `Settled` event is drained by `Jobs.poll(owner)` (live settlements only;
recovered settlements are history and emit no stale notice); `LocalJobs` remembers the inbox id:

- **while a turn is running**, the loop claims it at the next step boundary and appends it as a
  user-role message — nothing else appends to the log mid-step;
- **while idle**, the frontends wake a `next-turn` turn for a job-origin pending row (subject
  to `WRIT_MAX_WAKES`/`WRIT_JOBS_WAKE`) through the core helper
  `writ.core.promote_job_notice` — the TUI poller, `writ run` and `writ serve` all share it;
  the loop then claims it as the turn's opening message.

A terminal `job_output` read withdraws the pending inbox notice by id; if the notice had not
been claimed yet it hands back the held inline output/result, otherwise the read stays spent.
Foreground (`awaited`) settlements never produce a notice. The TUI renders `source: "job"`
messages as injected context (`who: "job"`), never as a human `›` bubble and never as an
undo/rewind anchor; legacy logs from before this field are recognized by the notice's
`background job … ) finished …` envelope. Human prompts keep an empty `source`.

Settlement is also written to the append-only session log as a log-only `EVENT_JOB` record
(`job/registered` on start, `job/settled` with status/detail/exit code/cause/awaited) through
`SessionStore.append_event` — never by touching `.jsonl`. `writ.core.project_log` ignores
non-message events, so compaction, rewind and replay are unaffected; `job_records(events)` reads
them back for audit/resume.

### Where settlement effects are emitted (single delivery point)

States pump and events drain are separate, as in dsh (`JobRegistry` ↔ `dsh-tool-jobs`):

- `settle`, the pump inside `pump_state` and `recover` only move the slot to its terminal state
  and queue a `Settled` event. They write no session record and deliver no notice.
- `poll(owner)` is the only place a settlement's effects are emitted: one `job/settled` record
  and (unless `awaited`, already read, or already noticed) one completion notice per `Settled`
  event it drains. The event is drained once, so re-delivery is impossible by construction — not
  by a flag that a discarded state copy could revert.
- Observer reads (`list`, `get`, `read_at`) never pump, settle, record or notice. `read_at` is a
  pure projection at an absolute offset (`job_tails` in the TUI); `read` is the single consuming
  read (it pumps and commits the slots, and its terminal read marks `notice_taken`, which the
  drain honours).
- This is the fix for the "same dead job re-settled hundreds of times" incident: `read_at` used
  to pump without committing the pumped slots while the pump recorded settlements and delivered
  notices, so every UI refresh re-settled one job (211 duplicate `job/settled` records and 211
  pending notices in one session log). The regression tests are "read_at is a pure observer and
  never re-settles or re-notices a dead job" and "settlement effects happen only when poll drains
  the Settled event, never inside a pump".

## Derived metadata

`LocalJobs` writes a `writ.core.JobRecord` through `writ.core.JobMetadataStore` on register and
on settlement (never on poll/read). The SQLite layer is `writ.store.SqliteJobMetadata` (a `jobs`
table in the shared metadata database at `WRIT_STORE_DB` / `writ.store.default_db_path()`);
`writ.core.NoJobMetadata` is the inert default. Output bytes stay in the capture/log files —
the record carries the path, state, exit code, pid and cursor. Metadata never replaces the
in-memory registry while the process lives.

## Recovery safety (canonical log first)

On startup `Jobs.recover(owner)` cross-checks `SessionStore` `EVENT_JOB settled` records before
adopting `JobMetadataStore` rows. A job that already has a canonical settlement is adopted as
history only (`notice_taken`, `result_delivered`), never re-settled and never re-notified; if its
derived SQLite row was stale `running` (e.g. a dropped/locked metadata write), `recover` heals the
row back to the canonical status and `finished_at`. Dead orphans that are genuinely unsettled in
the session log use a non-fabricated completion timestamp (`started_at` when exact completion time
is unknown) rather than stamping recovery `now` into huge fake durations.

Metadata writes retry transient failures with backoff and, if all attempts fail, append a warning
line to `<db>.jobmeta-warnings.log` instead of silently losing the failure. `save_job` also refuses
cross-owner updates on colliding local job IDs (`ON CONFLICT(id) ... WHERE jobs.owner = excluded.owner`),
so another session/process's `bash-N` cannot overwrite a row owned by this session. Registration
allocates ordinals above both in-memory and persisted job IDs.
