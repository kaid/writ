# writ.background — background jobs design (working draft)

Status: **mostly implemented** (see the phase notes in §14). Done: phase 0 (seams in
`core/jobs.blood`: `Jobs`/`NoJobs`, `JobMetadataStore`/`NoJobMetadata`, `JobInfo`/`JobRecord`/
`JobEvent`; `core/session.blood`: `EVENT_JOB` + `JobEventRecord` + `job_event`/`job_records`),
phase 1 (in-memory `LocalJobs` registry in `plugins/background`, `bash` as a job in
`plugins/tools`: `run_in_background`, promote-on-timeout, process-group TERM→SIGKILL, exit-code
`EXIT`-trap sidecar, bounded pull reads with a final drain before settlement; `bg_*` removed),
phase 2 (model-facing `job_output` / `job_list` / `job_kill` with consuming cursor, once-only
result, `wait`; prompt guidance only when the job tools exist), phase 3 (completion notices built
at settlement and taken once: `DefaultLoop` drains them at a step boundary into user messages, an
idle TUI poller opens a wakeup turn unless `WRIT_JOBS_WAKE=quiet`, a terminal `job_output` read
suppresses the notice; `job/registered` and `job/settled` records appended through
`SessionStore.append_event` and ignored by `project_log`), the storage half of phase 4
(`writ.store.SqliteJobMetadata` + `jobs` table + `schema_meta` version; records saved on
register/settle) plus `Jobs.recover(owner)` at TUI startup (history rows, live orphans, dead
orphans settled from the sidecar, `prune`), and phase 5 (panel rows with elapsed/exit code/detail,
focused output tail, two-step Enter kill within 4 s, running-jobs status chip). Hardened after an
incident: producer log pulls read at most 256 KiB per pump with UTF-8 boundary handling and
foreground bash reads a bounded head/tail preview above 4 MiB. Phase 6 is done as well:
`writ.core.JobRunner` + `writ.background.QueueJobRunner` carry a data-only `JobTask` (tool name
+ arguments) and the TUI's long-lived runner task executes the tool's foreground path through
`writ.core.Tools.call`, then settles the job with the result (`codemode` and `subagent`
`run_in_background`; `job_kill` drops a queued task or marks a running one killed when it
returns). Idle wakeups are bounded by `WRIT_JOBS_MAX_WAKES` (consecutive wakeup turns per
budget; a notice past the cap stays pending for the next user turn, and any user-authored prompt
refills the budget) with `WRIT_JOBS_WAKE=quiet|wakeup` as the coarse toggle. All phases 0–6 are
implemented; nothing here is left open.

This is the target shape for background jobs in writ, written after reading the DeepSeek Harness
job runtime (`packages/jobs/*`, `packages/shell/tool-bash`, `docs/subsystems/jobs.md`) and
reconciled with the storage direction in `plugins/store/README.md` ("Guidance for jobs and other
metadata"): live registry in memory, canonical append-only session log, narrow metadata seam
over the shared SQLite store, no scattered JSON files. It supersedes the protocol of the shipped
`bg_start` / `bg_status` / `bg_kill` tools while keeping what works in `background.blood`:
detached processes, own process group, log files that outlive the TUI, `ps stat=` liveness
checks, one-shot settlement reporting.

Reference points for the comparison live in the design discussion, not in this repo.
Where this document copies a dsh decision it says so; where writ's constraints force a different
shape (request-driven `AgentLoop`, synchronous `Tools.call`, append-only session log, no daemon,
single binary) it says why.

## 1. What is wrong with the current shape

- `bg_start` / `bg_status` / `bg_kill` are a second tool family next to `bash`. The model has to
  decide up front whether a command will be long; `bash` cannot promote a slow foreground command.
- `JobInfo` carries only `running: bool` — no exit code, no duration, no killed/failed/completed,
  no owner, no kind. `detach` returns after fork, so the exit status is lost forever.
- `bg_status` returns the whole log file tail on every call. `JobBoard.list()` and `poll()` spawn
  one `ps` per job per tick (~1/s per job at idle).
- The completion notice (`background job <id> finished`) goes only into the human transcript. The
  agent loop never sees it, so the model can only learn an outcome by polling — and it will poll
  (`bg_status`, or `bash cat <log>` once the tools are restricted; that is what happened to the
  earlier pi job plugin).
- Metadata is in-memory only: after the TUI exits, running jobs are orphans that `/jobs` cannot
  list and cannot kill, and `~/.writ/jobs` grows without bound.
- Kill signals the leader pid only, so grandchildren in the job's own process group survive, and
  there is no SIGKILL escalation.
- The shipped `writ.profile.json` does not list `writ.background`, so the tool family is off by
  default while the prompt still tells the model to use `nohup CMD > /tmp/NAME.log 2>&1 &` —
  untracked, unnotified, unkillable.

## 2. Design rules

1. **Unify the job, not the executor.** `bash` (child process, process group, signals, exit code),
   `codemode` (in-process crimsonjs VM task, cooperative cancel, return value), and `subagent`
   (in-process model call) have no common execution surface, and pretending otherwise would lie
   about cancellation and durability. What is common — and what everything consumes — is the job:
   identity, kind, owner, label, lifecycle, output stream, cancel handle, durability.
2. **The model is not the scheduler.** The model never has to notice that a job finished. The
   harness delivers the outcome (next step if busy, a woken turn if idle), the notice carries the
   output, and `job_output` is a delta read, not a status check. If a model must act to learn an
   outcome, it will act in a loop; the only robust fix is that nothing is left to act on.
3. **The log file is an implementation detail.** The model reads a job through `job_output` only.
   The spill path is named *only* when the ring has evicted bytes the reader asked for, as an
   explanation of what is missing — never as a place to go and poll.
4. **writ stays small.** Seams in `core` with `No*` defaults, implementations as layers, no event
   bus, no daemon, no new runtime dependency. The registry is a bounded ring + a mutex; the loop
   stays synchronous; the TUI keeps polling.

## 3. The job model (`core/jobs.blood`)

Replace `JobBoard` / `JobInfo` with the registry seam types. Field names follow
`writ.core`'s existing style (snake_case, `@derive(std.Json)`, optional fields defaulted).

```blood
pub enum JobStatus { Running, Stopping, Completed, Failed, Killed }

pub struct JobInfo {
    pub id: str,                  // "<kind>-<n>", per-process counter (bash-3), not a nanosecond stamp
    pub kind: str,                // "bash" | "codemode" | "subagent" (open namespace; registry never branches on it)
    pub label: str,               // one-line model-facing label: the command, the script summary, the delegation
    pub owner: str = "",          // session id; empty for an unowned job
    pub status: JobStatus = .Running,
    pub detail: str = "",         // terminal reason: "exit code: 0", "signal: 9", "max tokens"; cleared progress
    pub exit_code: Option<i64> = .None,
    pub progress: str = "",       // live progress line ("3/10"); cleared at settlement
    pub started_at: u64 = 0u64,   // epoch ms
    pub finished_at: u64 = 0u64,  // 0 while live
    pub durability: str = "process", // "process" (dies with writ) | "durable" (outlives writ)
    pub output_total: u64 = 0u64,    // ring absolute coordinates
    pub output_earliest: u64 = 0u64, // > 0 exactly when retention dropped the head
    pub spill_path: str = "",        // complete-stream file, only when a source keeps one
}
```

A job id is `<kind>-<ordinal>`; ids are never reused inside one process. (dsh uses
`<kind>-<short-uuid>` because one registry serves many compositions and sessions over a long
lifetime; writ's registry lives as long as the TUI process, so an ordinal is enough and reads
better in transcripts.)

`owner` is the session id (`SessionControl.current_id()`), captured once when the registry layer
is composed or when the session changes (`SessionStore` resume/new). `list(owner)` returns that
owner's jobs plus unowned ones — the set `/jobs` shows. Nothing assumes a single global board:
the registry indexes by owner, and sessions may run concurrently.

### 3.1 The durable record (`JobRecord`)

The in-memory `JobInfo` is the runtime truth; the durable record is the **derived, rebuildable**
subset that may outlive the process (see §4.1 and §11). Flat, SQL-friendly, no blobs:

```blood
pub struct JobRecord {
    pub id: str,
    pub owner: str = "",            // session id that fenced the job
    pub kind: str = "bash",
    pub label: str = "",
    pub status: str = "running",     // stored as text: "running"|"stopping"|"completed"|"failed"|"killed"
    pub detail: str = "",
    pub exit_code: Option<i64> = .None,
    pub pid: u64 = 0u64,
    pub started_at: u64 = 0u64,
    pub finished_at: u64 = 0u64,     // 0 = not settled; never invented when the settlement is unknown
    pub log_path: str = "",          // output stays in the log file, never in the metadata store
    pub read_cursor: u64 = 0u64,     // model cursor at last write (settlement); diagnostic only, never used for live delivery
    pub durability: str = "process",
}
```

`JobRecord` is written on register and on settlement/removal only — never on `poll()`, never on
every read, never for live liveness/status checks (those stay in memory, §11).

## 4. The seam: `writ.core.Jobs`

```blood
pub service Jobs {
    /// False in the NoJobs default; producers degrade to foreground-only when false.
    fn available() -> bool
    /// Register a job. The registry allocates the id, commits the record, and calls `run` once.
    fn start(spec: JobStart) -> Option<JobHandle>
    fn list(owner: str) -> Vec<JobInfo>
    fn get(id: str) -> Option<JobInfo>
    /// Consuming read from the model cursor (job_output, completion notices). One consumer.
    fn read(id: str) -> JobRead
    /// Non-consuming read from an absolute byte offset (UI, tests, `job_output` replay only).
    fn read_at(id: str, from: u64) -> JobRead
    fn kill(id: str, reason: str) -> KillOutcome   // Requested | AlreadyFinished | Unknown
    fn poll(owner: str) -> Vec<JobEvent>           // commits for this owner since the last poll (poller + TUI)
}

pub layer NoJobs: Jobs { ... }   // available() false; every call is a no-op / empty result
```

`JobStart` is the producer declaration: `kind`, `label`, `owner`, `attached: bool` (see §5.1),
optional `output` pull sources, and `run: (JobHandle) -> JobHooks`. `JobHandle` is the producer
face: `append(text, channel)` into the ring and `update_progress(line)`. `JobHooks` is what the
registry controls: `cancel: || -> ()` (idempotent, synchronous) and `done: || -> JobOutcome`
(`status`, `detail`, `exit_code`, `result`). The exact Blood encoding of those closures is an
implementation detail; the contract is the same as dsh's `JobSpec` / `JobHandle` / `JobHooks` and
is chosen because it keeps the registry free of any process or VM knowledge.

`JobEvent` mirrors the commits the TUI needs: `Registered`, `Progress`, `Stopping`, `Settled {
info, cause, awaited }`, `Detached`, `Removed`; each carries the job's owner so `poll(owner)` is
owner-scoped like every other call. `poll()` is the only delivery mechanism — writ keeps polling
instead of a subscription bus; there are tens of jobs, not thousands, and the TUI poller already
ticks at 80 ms.

**Implemented split (the dsh registry ↔ `dsh-tool-jobs` line):** state pumps (`pump_state`,
`settle`, `recover`) never write the session log or deliver a notice — they flip the slot terminal
and queue the `Settled` event. The effects (one `job/settled` record + one completion notice per
settlement, honouring `awaited`/already-read) are emitted only where `poll` drains that event, so
observer reads (`list`, `get`, `read_at`) cannot re-deliver anything and a repeated pump cannot
duplicate a settlement. See the README section "Where settlement effects are emitted".

The registry implementation is `writ.background.LocalJobs(...)` in this plugin, composed next to
the tools layer in `tui/main.blood` (and in the profile-driven compositions). `available()` is
false whenever the plugin is not in the profile, which is what makes `bash` degrade instead of
erroring. The plugin keeps its id `writ.background`; the seam is `writ.core.Jobs` (renaming the
manifest id is churn without benefit).

### 4.1 Metadata seam: `writ.core.JobMetadataStore`

Job persistence is optional and goes through a narrow seam next to `Jobs` in `core/jobs.blood` —
job code never imports `bsqlite` and never calls `writ.store` functions directly
(`plugins/store/README.md`, "Guidance for jobs and other metadata"):

```blood
pub service JobMetadataStore {
    /// Durable records for one owner (current + settled), newest first. Empty in the default.
    fn list(owner: str) -> Vec<JobRecord>
    fn get(id: str) -> Option<JobRecord>
    /// Upsert on register and on settlement/removal. Never called from poll()/read()/wait().
    fn save(record: JobRecord)
    fn remove(id: str)
    /// Drop settled records older than max_age_ms (and beyond max_count), returning how many.
    fn prune(now_ms: u64, max_age_ms: u64, max_count: u64) -> u64
}

pub layer NoJobMetadata: JobMetadataStore { ... }   // nothing persisted (default / memory only)
```

Layers, in the order they are expected to exist:

| Layer | Where | Notes |
|---|---|---|
| `NoJobMetadata` | `core/jobs.blood` | default; `list`/`get` return empty, `save`/`remove`/`prune` are no-ops. The TUI runs with this until the SQLite seam is ready. |
| `JsonJobMetadata(path)` | `writ.store` (storage layer) | legacy compatibility only: reads/migrates a pre-existing `~/.writ/jobs/index.json` into the seam, then the seam stops writing JSON. Migration logic lives here, never in job tools. |
| `SqliteJobMetadata(path)` | `writ.store` (storage layer) | the target: adds a `jobs` table and `save_job` / `load_job` / `list_jobs` / `remove_job` / `prune_jobs` to `writ.store`, opened at `WRIT_STORE_DB` / `writ.store.default_db_path()`. |

Rules that come straight from the storage guidance and are part of this design:

- **Live state stays in memory.** `list`/`get`/liveness/ring/cursors/kill/wait/read in `LocalJobs`;
  the metadata store is only read at startup (to show orphans) and written at register/settle/remove.
- **No large output in metadata.** Output stays in `~/.writ/jobs/<id>.log`; the record carries the
  path and a bounded `detail`, nothing more.
- **Schema evolution is the store's job.** `writ.store`'s schema is currently idempotent
  `CREATE TABLE IF NOT EXISTS` with no version row; adding the `jobs` table must come with an
  explicit schema-version/migration step (never assume an old `writ.db` has the new columns).
- **No new `*.json` metadata files.** New mutable job metadata goes to the shared store; legacy
  JSON is read-only input to the migration layer.
- **Owner fencing.** Every record carries `owner`; `list(owner)`/`prune` are owner-scoped at the
  seam, matching `Jobs.list(owner)`.

## 5. Producers

| kind | carrier | cancel | outcome | durability | output |
|---|---|---|---|---|---|
| `bash` | detached child, own process group, stdout+stderr to `<jobs_dir>/<id>.log` | TERM to the **process group**, SIGKILL after 2 s | exit code, signal | durable | pulled from the log file (offset pread) |
| `codemode` | `std.tasks` task running the crimsonjs script | task cancel (cooperative; VM step loop checks) | result text, thrown error | process | `console.*` + result |
| `subagent` | `std.tasks` task running one `Model.complete` | abort token (checked at the call boundary) | final report text; failure text | process | report |
| `pty`, `mcp` | later, if ever | producer-specific | producer-specific | per producer | per producer |

A producer in the registry has exactly two jobs: run the work, and report honestly. It must not
format model-facing text; that is `tool-jobs`' concern (§7).

### 5.1 bash is a job from its start

When `Jobs.available()`, **every** `bash` call registers at spawn, exactly like dsh's
"every command is a job from its start":

- Foreground call: registered with `attached: true`. Attached jobs are hidden from `list()` and
  from the model's `job_list` until promoted; the tool waits on `done` with its timeout and
  returns the normal foreground result (output tail, `[exit code: N]`, truncation note).
- Timeout with `promoteOnTimeout` (default on): **stop waiting, do not kill**. `detach(id)` clears
  `attached`, emits `Detached`, and the tool returns the id plus the output so far:
  `timed out after 300s — still running as background job bash-3; use job_output to collect it`.
  This is the single biggest behavioural win: the model never has to predict how long a command
  will take, and no work is thrown away on a timeout.
- `run_in_background: true`: registered as a visible job, returns `started background job
  bash-3` immediately; no timeout applies.
- The `run_in_background` parameter is advertised in the `bash` schema only when
  `Jobs.available()` (dsh gates it the same way so models never see a parameter they cannot use).
- Kill: `SIGTERM` to the process group (`own_group: true` already gives us one), `SIGKILL` after
  a 2 s grace if the job has not settled. This fixes the leak where grandchildren survived.
- Exit status: obtained from the final wait (foreground or promoted — the tool keeps the child
  handle until settlement), put into the in-memory `JobInfo`, then recorded in three places at
  settlement: the `job/settled` session event (§8), the `JobMetadataStore` upsert (§4.1), and —
  only as the durable fallback for a settlement that happens while no writ process is alive — a
  plain-text single-integer `<jobs_dir>/<id>.exit` sidecar written by the shell wrapper
  (`( eval "$cmd" ); echo $? > <id>.exit`). The sidecar is not JSON metadata: it lives next to
  the job's log and is pruned with it. A missing sidecar means the exit code is unknown and the
  record must say so, never assume success.
- The model-facing start/foreground result names the job id but **not** the log path.

### 5.2 codemode and subagent

Both run on a `std.tasks` task in the TUI process. `run_in_background: true` on `codemode` and
`subagent` registers a `process`-durable job and returns at once. Cancellation is the task's
cancel flag; the existing VM step loop and the model call already have cancellation points to
hook. `codemode`'s `console.*` lines and its `return` value become the job's output and `result`;
a script that calls `tools.bash` with `run_in_background` produces a child job whose `parent` id
is recorded on the child (add `parent: str = ""` to `JobInfo` when this lands) so cancelling the
outer task does not silently orphan the inner one. A codemode `timeout_ms` stays a foreground
concern: a backgrounded script has no timeout, and a foreground script that times out is killed,
not promoted (a suspended VM cannot be "promoted" without keeping the host call stack alive).

## 6. The output ring

One bounded ring per job, absolute byte offsets, chunks `{ at, text, channel, gap_before }`.

- `channel`: `stdout` | `stderr` | `log`. `log` is producer narration (phase changes, "preparing
  sandbox…") for observers only — **never** part of the model's consuming read, exactly as dsh
  does it.
- Retention: 256 KiB live, 16 KiB after settlement (dsh's defaults, good sizes for a terminal).
  Trimming only advances `earliest` to a chunk boundary, so concatenating chunks under `next` is
  always safe.
- Two readers: the model's single consuming cursor (`read`) and any number of observer cursors
  (`read_at(id, from)` for the TUI panel and tests). Neither disturbs the other. This is the dsh
  rule the TUI repo states explicitly ("the UI never calls `read()`").
- `read` returns chunks since the cursor, `lossy` when the cursor fell below `earliest`, the
  one-time `result` after settlement, and the `JobInfo`. An empty delta is `(no new output)` for
  the model — the common answer to a repeated poll, by design.
- `job_output` and the completion notice append `[status: …]` (below). Dropped bytes are named
  once, with the spill path, when the reader asked for an offset below `earliest`:
  `[some output was dropped from memory; full output: <path>]`.

## 7. Model-facing protocol

Three tools, registered by the tool layer in this plugin, independent of producer kind — the same
`job_output` / `job_list` / `job_kill` for bash, codemode and subagent. No `job_status`.

### 7.1 `job_output {job_id, wait?, timeout_ms?}`

- Non-blocking unless `wait: true`. Consuming delta from the model cursor. Renders stdout first,
  then one `[stderr]` section. Ends with `[status: …]`:
  - `[status: running · 12.4s · 3/10]` (progress when the producer set one)
  - `[status: completed · exit 0 · 12.4s]`
  - `[status: failed · exit 2 · 3.1s]`
  - `[status: killed · 0.4s]` / `[status: stopping …]`
  - `[status: running, user steered]` / `[status: running, timed out]` — see below
- `wait: true` ends on exactly three things (dsh's contract): the job **settling**, the timeout
  (`timeout_ms`, default 30 000, clamped to 600 000), or **a user-authored message waiting to
  start the next turn**. A timeout or a steer returns the current running state, leaves the job
  alive, and never cancels the producer; a later read still collects the completion. Input that
  is not user-authored (plugin notices, injected context, clock ticks) never ends a wait.
- A job's `result` (codemode return value, subagent report) is delivered once, on the first read
  after settlement.
- `job_output` also drops any pending completion notice for that job from the inbox (§7.3), so a
  collected job is never reported twice.

writ note: implemented with `writ.core.Jobs.wait(id, timeout_ms, owner, interrupted)` in
`LocalJobs`. Settlement and owner turn cancellation (`cancel_attached(owner)` bumps the owner's
cancel epoch) wake waiters through the registry's wake channel; the tool's `interrupted`
closure checks the inbox's `next-step` lane for a human-authored message (`is_user_authored`),
so completion notices and other injected context never end a wait. The wait is capped at
`WAIT_SLICE_NS` slices only to observe that inbox signal; it never polls `Jobs.get` on a sleep
loop and never touches the read cursor. A steer returns `user steered`, turn cancellation
returns `cancelled`, both leave the job running with its completion notice still pending.

### 7.2 `job_list` and `job_kill`

- `job_list` → `<id> [<kind>] <status> — <label>` per line; `(no background jobs)` when empty.
  No timings, no progress, no log paths. (Progress and durations live on `job_output`, `/jobs`
  and the completion notice; a list that always changes is another thing to poll.)
- `job_kill {job_id, reason?}` → `requested cancellation of job <id>` or the terminal snapshot.
  Records the reason into `detail`, forwards it to the producer. Killed ids are remembered until
  removal so the completion notice is skipped for a job the model itself killed.

### 7.3 Completion notices

When an owned job settles, the owner gets one notice, self-contained, with the unread output when
it fits:

```
background job bash-3 (bash: npm run build) finished [status: completed · exit 0 · 12.4s]. Output:
<unread output tail, at most inline_output_bytes (default 2048)>
```

If the complete output does not fit the inline cap, the notice carries only the status line and
`Output exceeds the inline limit; collect it with job_output {"job_id":"bash-3"}.`, and the
consuming read is left for `job_output` — never both, so a notice cannot consume output twice.

Skip rules (all copied from dsh because each one removes a duplicate-delivery bug):

- settlement already collected by a live `wait` (the `awaited` flag on `Settled`) — the waiter's
  caller got the terminal projection as its own result;
- jobs the model killed through `job_kill`;
- teardown settlements (owner disposal), and unowned jobs;
- a job whose notice was already claimed by a step that then failed or was cancelled returns its
  read to `job_output` (the notice is not logged). In writ this is concrete: `run_loop`'s failure
  path appends a `ShadowMark` from the turn's baseline seq, which hides a notice appended inside
  the failed turn — so the registry holds the consuming read from claim time until the turn
  commits, and a rolled-back turn hands the read back to `job_output` instead of losing it.

**Delivery lanes in writ** (this is the one place where writ's structure differs from dsh):

- **Busy (a turn is running):** the notice goes into a pending-notice queue, **not** directly
  into `SessionStore`. The loop drains the queue at a **step boundary** — after the tool results
  of the current step are appended and before the next model call — and appends the notice as a
  `user`-role message (`SessionStore.append`, i.e. an `EVENT_MESSAGE`). Reason: `SessionStore` is
  append-only and the projection rebuilds from it; a concurrent *message* append from the poller
  between an assistant `tool_calls` message and its `tool` results would make tool-pair repair
  drop or reorder a pair. Only the loop appends a notice message, and only at a boundary. (The
  non-message `job/*` records of §8 are ignored by `project_log`, so those may be appended as
  soon as the settlement happens.)
- **Idle (no turn running):** with `completion_delivery: wakeup` (default) the TUI enqueues an
  internal turn whose user message is the notice text — the analogue of dsh's woken turn. With
  `completion_delivery: quiet` the notice stays pending until the next user message starts a turn,
  and is drained at that turn's first step boundary.
- **Wake budget:** `max_consecutive_wakes` (config, unset = unbounded as in dsh) caps how many
  turns one session may open by wakeup before further notices degrade to the pending-queue lane;
  any user-authored message refills the budget. This bounds the self-exciting chain "woken turn
  starts a background job whose completion wakes it again". A notice that was never claimed is
  dropped when the owner session is disposed (dsh: pending notices do not survive owner disposal).

### 7.4 System prompt

Registered by the tool layer as a prompt section **only while `Jobs.available()`** (dsh does the
same and keeps the guidance independent of tool visibility). Writ's wording:

```
- Background jobs: track every job id you start. You are notified in-session when a job finishes
  — do not busy-poll or sleep on one; keep working on independent steps and do not duplicate a
  running job's work. Before giving a final answer, collect every still-relevant job with
  job_output (set wait: true only when you are genuinely blocked on it), and job_kill jobs that
  stopped mattering.
```

The existing prompt line "Start servers and long jobs in the background: nohup CMD > ... &" is
replaced by this section when the registry is available, and stays as the fallback only when it is
not.

## 8. Session log records

The append-only session log is the canonical truth (`writ.session` JSONL); job lifecycle records
live there so a session can be replayed, audited and resumed without the memory registry. They
follow the storage guidance in `plugins/store/README.md`:

- **Two new event kinds? No — one kind, two phases.** `EVENT_JOB = "job"` with a defaulted
  optional payload, additive to `SessionEvent` (fields default to `.None` so old logs decode
  unchanged; `SESSION_LOG_VERSION` stays `2` because nothing existing changes meaning):

```blood
pub const EVENT_JOB: str = "job";

@derive(std.Json)
pub struct JobEventRecord {
    pub event: str = "",            // "registered" | "settled"
    pub job_id: str = "",
    pub kind: str = "",
    pub label: str = "",
    pub owner: str = "",
    pub status: str = "",           // present on "settled" (completed|failed|killed)
    pub detail: str = "",
    pub exit_code: Option<i64> = .None,
    pub started_at: u64 = 0u64,
    pub finished_at: u64 = 0u64,     // "settled" only; never invented when unknown
    pub cause: str = "",            // producer | kill | teardown
    pub awaited: bool = false,       // a live wait already delivered this settlement
}

// SessionEvent gains one field: @std.Json(omit_empty: true) pub job: Option<JobEventRecord> = .None
```

- **Written through `SessionStore.append_event(job_event(...))` only** — never by touching
  `.jsonl`; `FileSession.append_event` already assigns the seq, version and handles the lazy
  file (`events_have_conversation` is only true once an `EVENT_MESSAGE` exists, so a job record
  before the conversation starts stays in memory and is materialized with the first message).
- **Non-message events are ignored by projection.** `project_log` already skips anything whose
  kind is not `EVENT_MESSAGE`; job records must stay skippable: no compaction checkpoints, no
  shadow marks and no rewind depend on them. `rewind` hides projected *messages* by seq range;
  job records are audit, not conversation, and stay. Add a pure helper
  `writ.core.job_records(events) -> Vec<JobEventRecord>` for the UI/resume/tests.
- **What the model sees is a separate, intentional surface message.** The completion notice
  (§7.3) is a `user`-role `EVENT_MESSAGE` appended by the loop at a step boundary; the
  `job/registered` and `job/settled` records cost no context tokens at all.
- **`job/settled` may follow the end of a turn.** A settlement with no turn running is recorded
  as a non-message event (safe mid-anything) and may open a wakeup turn (§7.3). A missing
  `job/settled` record is *incomplete*: consumers must not invent a finish time (dsh states the
  same rule for its session lifecycle records).
- **Owner fencing.** Records carry the owning session id; `/jobs` and resume read the current
  session's records only.

## 9. TUI surface

Minimum, in writ's existing panel/notice machinery (`PanelKind.Jobs`, `UiMsg.JobsLoaded`,
`UiMsg.JobFinished`, `Job.KillJob`, the 80 ms poller):

- Panel row: `<id>  <kind>  <status glyph>  <elapsed>  <exit/detail>  <label>`; the focused row
  expands to the log tail from `read_at` (the unused `PanelItem.detail` field finally gets read).
- `k` twice within 4 s kills the focused live job (armed confirmation, decays); Enter no longer
  kills outright.
- Status line: a running-jobs chip when `list()` is non-empty (the poller already asks).
- Completion notice in the transcript is the same text the model received; no separate card
  system, no waterfall, no grouping/folding, no side-panel variant.
- `/jobs` lists the current session's jobs; jobs of another session are counted, not listed.
  The panel reads the registry (`list(current_session_id)`) for live state and, when a metadata
  store is composed, its `list(owner)` for records left by earlier processes — it never owns
  lifecycle semantics.

## 10. Ownership, limits, approval

- Owner = session id at start. `list`/`get`/`read`/`kill` take the caller's owner; a caller sees
  its own jobs plus unowned ones. `/new` and `/resume` do **not** kill jobs (writ's detached jobs
  already outlive the process; killing on session switch would be surprising) — the registry
  only re-fences new starts.
- `max_concurrent_jobs_per_owner` (default 10, `running + stopping` count) refuses new starts
  with a clear error instead of growing without bound.
- Approval: a backgrounded command is approved once, when the tool starts it, by the same hook
  the foreground call uses; `job_kill` never needs approval; inner tool calls made by a codemode
  script do not re-enter the outer approval (existing, documented caveat).

## 11. Durability across process exit

Writ is a one-shot CLI, not a daemon, so "long-horizon" means the job outlives the TUI. The
split is the storage guidance's, made concrete:

- **Runtime is memory.** The `LocalJobs` registry (pid, status, ring, cursors, kill/wait/read)
  is the authority for the whole life of the process; nothing about live state is written to
  SQLite on a poll or a read.
- **The session log records lifecycle** (§8): `job/registered` on start, `job/settled` (with
  status/detail/exit code/cause/awaited) on settlement — canonical, append-only, replayable.
- **Derived metadata goes through `JobMetadataStore`** (§4.1): `JobRecord` upserted at register,
  settlement and removal only. The target layer is `SqliteJobMetadata` inside `writ.store` (a
  `jobs` table + `job_*` functions added there, opened at `WRIT_STORE_DB` /
  `writ.store.default_db_path()`); `plugins/background` depends on the seam, never on `writ.store`
  or `bsqlite`. A legacy `~/.writ/jobs/index.json` (if one ever exists) is migrated inside the
  storage layer; no new `*.json` metadata file is written.
- **Startup (with a live metadata store):** load `list(owner)` records, show them in `/jobs`,
  serve `read_at` from the log path, kill live orphans via their pid (the job's process-group
  leader; `ps stat=` confirms liveness), and report settled orphans from the record or the
  `<id>.exit` sidecar. A record without `finished_at` and without a sidecar stays *incomplete* —
  `exit unknown`, no invented finish time.
- **`bash` jobs are `durable`; `codemode` / `subagent` jobs are `process`-durable** and are
  never loaded back.
- **Retention** is `prune` on the metadata seam (default: settled records older than 7 days or
  beyond 200 entries) plus the matching log/exit files; nothing scans `~/.writ/jobs` on every
  poll.

## 12. Loop, compaction, step caps

- The loop's only new inputs are the drained notice queue at step boundaries and the
  `steer_pending` predicate for `wait`. Nothing suspends the loop.
- A notice is a `user`-role `EVENT_MESSAGE` appended by the loop; the `job/*` records are
  non-message events appended through `SessionStore.append_event` and ignored by `project_log`.
  Compaction, rewind, shadowing and resume therefore treat the log exactly as they do today.
- **Rollback interaction:** `run_loop`'s failure/cancel path hides everything appended during
  the turn with a `ShadowMark` from the baseline seq. A notice appended in a failed turn is
  hidden with it, so the registry holds the consuming read from claim time until the turn
  commits and gives it back to `job_output` on rollback (§7.3).
- A wakeup turn counts as an ordinary turn for steps and usage; `max_steps` and `WRIT_MAX_STEPS`
  are unchanged. A `wait: true` sleeps inside a single tool call and consumes no steps.
- Cancellation: Esc/Ctrl-C cancels the turn (existing flag). A cancelled `wait` returns at once and
  leaves the job running; its later settlement is notified normally unless it was awaited (§7.3).
- The loop change is deliberately tiny: one drain call at the step boundary and one predicate on
  the wait context. It must not touch the compaction budget/summary-validation/overflow-retry
  code that the in-flight work added (§13).

## 13. Integration with in-flight work

Not started on purpose: another branch is landing storage (`plugins/store`, `workspace.blood`,
`package.lock`) and compaction/model-window/TUI-usage changes (`core/compaction.blood`,
`core/agent.blood`, `plugins/openai/*`, `plugins/opencode/model.blood`,
`plugins/vercel/vercel.blood`, `tui/main.blood`). When implementation starts, this is the
checklist:

| File | In-flight change to preserve | Our change |
|---|---|---|
| `core/agent.blood` | compaction summary validation/retry, `overflow_retried` overflow recovery, `request_cut_seq` inside the retry loop, budget helpers | step-boundary notice drain; `steer_pending` for `wait`; leave the rollback `ShadowMark` logic intact |
| `tui/main.blood` | `State.context_window`, `compact_token_count` / `context_percent`, `status.context` usage row, `UiMsg.ModelChanged/ModelRestored` `context_window`, `failure.context` | jobs panel rows/detail/armed kill, status chip, wakeup wiring (`Job.Ask` analogue), `steer_pending`, `UiMsg.JobsLoaded/JobFinished` shape |
| `plugins/session/session.blood` | `FileSession.append_event`, lazy-file `record_event(..., conversation)` via `events_have_conversation` | nothing — `EVENT_JOB` rides the existing `append_event` path; add decode defaults in `core/session.blood` only |
| `core/session.blood` | `SessionEvent` v2 JSON, `project_log` skipping non-message kinds, `repair_tool_pairs` | additive `EVENT_JOB` constant, optional `job` field, `job_event(...)` constructor, `job_records(events)` helper |
| `core/jobs.blood` | new file | `Jobs`, `JobMetadataStore`, `NoJobs`, `NoJobMetadata`, `JobInfo`, `JobRecord`, `JobEvent` |
| `plugins/background` | current `bg_*` + `BackgroundTools` (to be replaced) | registry, tools, metadata seam consumer; **no** `bsqlite`/`writ.store` import, no `*.json` writes |
| `plugins/store` | `SCHEMA`, `default_db_path`, existing tables | only when the seam is ready: `jobs` table + `job_*` + schema version; migration layer there |
| `workspace.blood` / `package.lock` | already lists `plugins/store` and the `bsqlite` dep | touch only through `blood` tooling for our deps (`writ.background` → `writ.core`; no new SQLite dep), never hand-edit `package.lock` |
| `writ.profile.json` | current default `plugins` list | add `writ.background` (phase 1) |

Rules for the merge: re-read the current `tui/main.blood`, `core/agent.blood` and
`plugins/session/session.blood` before the first edit; never rewrite whole files (targeted
edits); `blood check` / `blood lint` / `blood test` after edits; **one** `blood build
writ.tui.main -o ./writ` after both sides have merged, never concurrently.

## 14. Phases

Each phase is shippable and testable on its own; `blood check` + `blood test` stay green.
Implementation does not start until the storage work in §13 has landed.

0. **Seam.** `core/jobs.blood`: `Jobs`, `JobMetadataStore` + `NoJobMetadata`, `JobInfo`,
   `JobRecord`, `JobEvent`, `NoJobs`; `core/session.blood`: additive `EVENT_JOB` + `JobEventRecord`
   + `job_event(...)` + `job_records(...)`. Keep the current `bg_*` tools working on top of it
   (they become thin clients of `LocalJobs`). Tests: `NoJobs`/`NoJobMetadata` degrade
   (`available()` false, `start` → `None`, store is a no-op); old session logs without `job`
   still decode; `project_log` / `repair_tool_pairs` ignore `EVENT_JOB`; defaults for every
   new `JobInfo`/`JobRecord`/`JobEventRecord` field.
1. **Registry + bash as a job.** `LocalJobs` (ring, cursors, owner index, id counter, `poll`);
   `bash` registers every call, `run_in_background`, `promoteOnTimeout`, group kill + SIGKILL
   escalation, exit code into `JobInfo`; delete `bg_start` / `bg_status` / `bg_kill`.
   `writ.profile.json` gains `writ.background` by default. Tests: promote-on-timeout returns the
   same id; non-zero exit lands in `detail` (`exit code: N`) and `status: completed`; kill
   reaches a grandchild; ring offsets; consuming read vs observer read; repeated read is
   `(no new output)`; `list(owner)` fences by owner.
2. **Model protocol.** `job_output` / `job_list` / `job_kill` with status lines, `result` once,
   `wait` (3 ending conditions, clamp 600 000), prompt section, prompt line replacement.
   Tests: wait ends on settle / timeout / steer and leaves the job alive; killed-by-model skip;
   `job_list` format.
3. **Completion notices + session records.** Settled events → inline notice (cap 2048, spill
   fallback, held read) and `job/registered` / `job/settled` records through
   `SessionStore.append_event`; busy lane through the step-boundary queue; idle wakeup turn +
   `completion_delivery` + `max_consecutive_wakes`; `awaited` / unowned / teardown skip rules;
   held read returned on rollback; drop on owner disposal. Tests: notice carries output when it
   fits and withholds the read when it does not; busy turn sees the notice at the next step and
   not mid-step (tool-pair order intact); failed turn returns the read; records replay through
   `job_records`; idle wake opens one turn; budget refills only on a user message.
4. **Durability (gated on the storage seam).** `SqliteJobMetadata` in `writ.store` (`jobs` table +
   `job_*` + schema version/migration), `JobMetadataStore` layer composition, `<id>.exit`
   fallback, startup orphan listing/kill, `prune`, `durability` on `JobInfo`; legacy
   `index.json` migration lives in the storage layer only. Tests: simulated restart lists an
   orphan, kills it, reports its exit code; missing exit/settlement never invents
   `finished_at`; `prune` drops only settled records past the limits; no JSON file is written.
5. **TUI.** Panel row/detail/armed kill, status chip, owner filtering, wakeup wiring (the `Job.Ask`
   analogue) and `steer_pending`; preserve `context_window` and the usage row. Tests at the
   existing `tui_tests` level where pure.
6. **codemode / subagent backgrounds.** `run_in_background` on both, task-backed, `parent` link,
   cancel wiring, `console.*` + result as output. Tests: background script returns id at once,
   `job_output` collects console + result, `job_kill` cancels the task.

## 15. Lifecycle boundaries (process vs executable vs job vs owner)

DeepSeek Harness layers four different owners of lifetime (see `docs/subsystems/{subprocess,shell,jobs,ptc-runtime,exec-host,mcp}.md`). Writ collapses them to what it needs, but the boundaries are worth naming so later producers do not blur them:

| DSH layer | Owns | Writ counterpart |
|---|---|---|
| `ctx.subprocess` — spawn with explicit per-stream stdio, managed process range, bounded output + spill + offset reads, `terminate()`/`waitForExit()`, `spawnTerminal`, scrubbed env; disposal terminates and joins the whole range; **process lifetime survives consumer reload** | the process itself | **not a separate seam.** `std.sys.spawn_io` + `IoChild` inside the producer. One consumer (`bash`); the MCP client spawns its own stdio child and closes it on layer teardown. Extract a `writ.core.Processes` seam only when a second consumer appears (PTY, LSP, out-of-process subagent, remote host), moving bash's own-group + TERM→KILL + log capture down into it. |
| `ctx.shell` (`ShellExecutor.resolve/execute`) — command semantics: timeout vs caller cancel, merged reads, `done` settles once, handle has **no** job id/owner; the tool registers it with `ctx.jobs`; executor-only reload leaves processes running | what a command *means* | the `bash` producer in `plugins/tools`: it resolves args/timeout, spawns, and registers the handle with `writ.core.Jobs`; the registry never spawns or kills on its own. |
| `ctx.ptcRuntime` — `resolve`/`run` of a model program; Node provider spawns a managed process per run (or one retained REPL per `stateOwner`, `release(owner)`, `reportStateLoss`); **not** a job by default | program execution | `codemode` (crimsonjs in-process VM, no retained environment): background mode is a `std.tasks` task, `process`-durable, cooperative cancel. If retained VM state ever lands it needs the owner-scoped release + state-loss notice. |
| `ctx.execHosts` — remote execution hosts (local/SSH), `daemon.js serve --stdio` per connection, handshake, worker-thread runs, copy, reconnect-once | remote execution world | out of scope (no remote hosts in writ). |
| `ctx.jobs` — identity (`<kind>-<n>`), owner fencing, lifecycle state, output ring + cursors, read/kill/wait, settled/cause/awaited | the **job** | `writ.core.Jobs` (`LocalJobs` in this plugin). Never spawns, never signals: `kill()` only requests cancellation, the producer's wait loop acts on `cancel_requested(id)` and reports `settle(id, outcome)`. |
| MCP SDK transport + mcp-client connection supervisor + mcp-manager fleet — generations, reconnect budget, probe process, disposal drains attempts | MCP server connection | `plugins/mcp`: one persistent stdio child per configured server, catalog cache, children closed on layer teardown. **MCP servers are not jobs and must not be registered as one**; an MCP `tools/call` is a tool call. |
| owner session's live `Agent` / plugin fiber | who may see and stop what | session id on every record (`owner`), `list(owner)`/`poll(owner)`, `/jobs` scoped to the current session; writ has no composition reload, so `durable` (bash, outlives the TUI) vs `process` (codemode/subagent, dies with it) is the only lifetime split. |

Rules that follow from the table: settlement `cause` distinguishes `producer` / `kill` / `teardown`; the registry holds only in-memory live state plus the `JobMetadataStore` records (§4.1); `JobRecord` carries `pid` (process-group leader for bash) so a restarted process can list and kill orphans.

## 16. Non-goals (things dsh has that writ deliberately does not)

- A subscription event bus / scoped owner listeners / remote browser controller.
- Remote execution hosts, sandbox escalation, per-tool `outputLimitBytes` negotiation.
- Timeline events, progress-bar protocol, transcript job cards with a 3-line waterfall, grouped and
  folded card runs, side-panel variant, system notifications, "attach job to next message".
- File-system log paths in any model-facing text except the dropped-output notice.
- `job_status` (a cheap peek tool) and any "check the log" affordance in the prompt.
- Unowned jobs as a user-facing concept, and a job hierarchy beyond the optional `parent` field.
- Blocking the agent loop until a job settles (dsh ends the turn and opens a wakeup turn; writ
  does the same — the loop is never suspended on a job).
- `bsqlite` / `writ.store` imports or DB handles inside job tools or the registry; new `*.json`
  metadata files; job output blobs in the metadata store; global (owner-less) job lists.

## 17. Open questions

- **Rename `writ.background` → `writ.jobs`?** The seam is `writ.core.Jobs` either way; keeping the
  manifest id avoids touching profiles, manifests and the TUI registration table. Leaning keep.
- **Wakeup default cost.** dsh defaults to `completionDelivery: wakeup` with no wake cap. For writ
  the default should be `wakeup` too, but consider a default cap (e.g. 8) since a local model
  burning turns on a noisy job is expensive and the cap only degrades to injection.
- **`promoteOnTimeout` for `codemode`.** Not proposed (a suspended VM has no promotion without
  keeping the host stack alive); a script's `timeout_ms` still kills. Revisit only if it hurts.
- **`JobInfo` growth in `core`.** `JobInfo` is `@derive(std.Json)` and crosses the seam by value;
  keep it flat and small. If `parent` and `description` land, consider splitting a `JobDetail`
  returned only by `get`/`read`.
- **Notice role.** dsh logs notices as a `user/message`. Writ's projection would treat a user-role
  notice as a user turn for UI purposes; the TUI must mark these entries (e.g. `who: "job"`)
  rather than `who: "you"`.
- **`read_cursor` in `JobRecord`.** It is persisted at settlement only and never drives live
  delivery (the live cursor is in the registry). Decide at phase 4 whether it is worth a column
  at all or whether it should be dropped from `JobRecord` (the storage guidance lists it among
  optional metadata).
- **Exit sidecar vs `exit unknown`.** The `<id>.exit` plain-text file is the only write a shell
  wrapper can still make after writ is gone. Alternative: drop it and report `exit unknown` for
  settlements that happened without a writ process (dsh's Codex backend does exactly that).
  Leaning keep the sidecar; it is one integer next to the log, not a metadata file.
- **Legacy `index.json`.** We never shipped one, so the `JsonJobMetadata` migration layer may be
  unnecessary; keep the slot in the seam table until the storage layer confirms the legacy
  `*.json` set.
