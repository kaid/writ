# Pending input (inbox) — target design

Status: **design draft** (not implemented beyond the pieces listed under "What exists today").
It is the counterpart of `plugins/background/DESIGN.md` for *input admission*: how a human
prompt, a mid-turn steering message, a background-job completion notice and any future
plugin-injected context reach the model, in the right order and at the right moment.

Reference points: DeepSeek Harness `packages/core/agent` (`Inbox` with `next-turn` /
`next-step`, durable `agent/inbox/spliced`, `agent/pre-step` waterfall, `agent/turn-stopping`),
Pi `packages/agent` (`steer` / `followUp` queues, `QueueMode`, `prepareNextTurn` re-poll) and
writ's existing seams (`core/session.blood`, `core/agent.blood`, `core/jobs.blood`).

## What exists today

Three mechanisms grew independently and occasionally fight each other:

| Source | Current path | Timing | Durable? |
|---|---|---|---|
| Human prompt | TUI `start_ask` → `Job.Ask` → `AgentLoop.run_turn_stream(text, cwd)` appends `role: User` at turn start | when the worker picks the job (queued behind any earlier turn) | only once appended |
| Mid-turn human message | TUI calls `AgentLoop.steer(text)` → in-memory `SteerState.pending` | next step boundary, ahead of job notices | **no** (lost on crash/restart) |
| Job completion notice | `Jobs.take_notices(owner)` → `DefaultLoop` appends `role: User, source: "job"` at step boundary; idle poller sends it as a wakeup `Job.Ask` | next step boundary; or a new wakeup turn when idle | pending state lives in the job registry (memory) |
| Other UI notices (`UiMsg.Notice`) | transcript only | n/a | n/a |

Problems that follow from the split:

- Steering is invisible to replay: restart loses it, and `Message.source` had to be added so
  replay stops treating injected notices as human turns (fixed in `a64f922`).
- The poller/worker race that produced stale “late notice” turns (`a67f5e5`) exists because
  *who delivers* a pending item is distributed between the registry, the poller and the loop.
- There is no place to show, edit, cancel or dequeue pending input before the model sees it —
  pi has `Steering:` / `Follow-up:` rows and Alt+Up dequeue; dsh has `queue` / `steering`
  panes and edit/remove/steer actions.
- A long `prepareNextTurn`-style pause (compaction) has no defined rule for input typed during
  it (pi explicitly re-polls after preparation; dsh simply keeps the inbox durable).

## Invariants (non-negotiable)

1. **The JSONL session log stays canonical.** Pending input is recorded as log-only events in
   the same log (`EVENT_INBOX`), folded by a pure projection — exactly like `EVENT_JOB`. No new
   JSON files, no SQLite (SQLite stays derived metadata only).
2. **Only the loop appends `role: User` messages, only at a step boundary.** A notice,
   steering message or prompt must never land between `assistant(tool_calls)` and its `tool`
   results. The TUI never appends to `SessionStore`.
3. **Input admission is a core seam.** Upper layers (TUI, plugins, future frontends) depend on
   `writ.core.Inbox`; plugins never touch the session log directly. A memory session still
   works (in-memory fold), a file session gets durability for free because `SessionStore`
   already persists every event kind.
4. **Provenance is explicit.** Every user-role message carries `Message.source`
   (`""` human, `"job"`, `"steer"`, future plugin kinds). Rendering, undo and “does this input
   wake / release a wait” decisions read `source`, never message text. (The
   `background job … ) finished` envelope check in the TUI is legacy-log compatibility only.)
5. **One writer.** The TUI worker is the only driver that calls `Inbox.claim`; the poller and
   plugins only `deliver`.

## Target model

### Event + projection (`core/session.blood`)

```blood
pub const EVENT_INBOX: str = "inbox"

<- A normalized mutation of the two pending lists. Coordinates are index-based so the fold is
   deterministic from the log alone. `outcome` is empty for a claim (pure removal), `canceled`
   for an edit/remove/clear, `returned` for a claim the turn never opened.
@derive(std.Json)
pub struct InboxSplice {
    @std.Json(rename: "target") pub target: str = "next-step"   // "next-step" | "next-turn"
    @std.Json(rename: "start") pub start: u64 = 0u64
    @std.Json(rename: "removedCount") pub removed_count: u64 = 0u64
    pub inserted: Vec<Message> = []
    @std.Json(omit_empty: true) pub outcome: str = ""
    @std.Json(omit_empty: true, rename: "turn") pub turn: Option<u64> = .None  // owning turn for a claim
}

@derive(std.Json)
pub struct InboxSpliceRecord { ... }   // carried by SessionEvent.inbox

pub struct PendingInput { pub id: str = "", pub message: Message, pub turn: u64 = 0u64 }
pub struct InboxState { pub next_step: Vec<PendingInput> = [], pub next_turn: Vec<PendingInput> = [] }
```

- `Message` gains `@std.Json(omit_empty: true) pub id: str = ""`; ids are minted when the item
  is inserted (`"inbox-<n>"` from the splice seq + index, deterministic from the log, so replay
  reproduces the same ids without a clock).
- `fold_inbox(events)` is a pure function: apply splices in `seq` order, validate coordinates
  the way dsh does (out-of-range or duplicate id in history = malformed log with the seq named),
  and answer `InboxState`.
- `project_log_with` ignores `EVENT_INBOX` (it is not a message). Compaction and shadow marks
  behave as today; a `shadow` range hides the splices inside it so a rolled-back turn's
  claim/insert cannot leak into the projection.
- `Message.source` stays an open string, documented in one place:
  `""` human, `"job"` completion notice, `"steer"` human mid-turn steering,
  `"schedule"` / `"hook"` / future plugin kinds fall through as injected context.

### Seam (`core/inbox.blood`)

```blood
@derive(Copy, std.Show, std.Eq)
pub enum InputTarget { NextStep, NextTurn }

pub service Inbox {
    /// Insert one identified message at the target boundary. Independent of wakeup: callers
    /// that want the driver to start a turn call `wake()` (or `deliver(..., wake: true)`).
    fn deliver(target: InputTarget, message: Message) -> str
    /// The complete pending state (for the UI, `peek`, tests).
    fn state() -> InboxState
    /// Claim a batch at a step boundary: every next-step item, plus (at a turn boundary) the
    /// first next-turn item. Records a pure-deletion splice with the owning turn.
    fn claim(target: InputTarget, turn: u64) -> Vec<PendingInput>
    /// Return a claimed batch the turn never opened: prepend it to next-turn in original order
    /// (skipping ids already queued), recorded as a `returned` splice.
    fn return_claim(items: Vec<PendingInput>)
    /// Pending-queue mutation for the UI. Each is one durable splice.
    fn replace(id: str, message: Message) -> bool
    fn remove(id: str) -> bool
    /// Pop everything for “return queued messages to editor” (single `canceled` splice).
    fn take_all() -> Vec<PendingInput>
    fn clear() -> ()
}
```

Default layer `DefaultInbox` lives in core next to the seam and folds `SessionStore.events()`
(cheap cache keyed by the log length so the loop does not re-fold per step). `NoInbox` is the
inert default for tests/minimal compositions; `MemorySession` gets the same behaviour because
the fold only reads `SessionStore.events()`. No plugin needed, no metadata store needed.

### Durable claim checkpoints (optional, phase 3)

Splices are small and the fold is linear; a long session can accumulate many. If fold cost
shows up in profiles, write a periodic `inbox/snapshot` event (🙂 same trick as compaction
checkpoints) that the fold starts from. Not needed for correctness.

### Wake semantics (`core/inbox.blood` / `core/agent.blood`)

- `deliver` never wakes. A caller that wants a turn decides:
  - human prompt → `deliver(NextTurn, msg)` + `AgentLoop.wake()`
  - idle job notice → `deliver(NextStep, msg)` + `wake()` only when the idle-wakeup budget
    allows (the budget moves out of `tui/main.blood` into a small core seam
    `WakeBudget` / `WakePolicy` so any frontend shares it; `WRIT_JOBS_MAX_WAKES` becomes the
    generic `WRIT_MAX_WAKES`, with the job env name kept as an alias, and **any human-authored
    claim resets the budget** — dsh's rule, and already what the TUI does for job wakes).
  - background job notice while busy / schedule notice / hook context → `deliver(NextStep,
    msg)` with **no** wake; the running turn's step boundary drains it.
- `wake()` is idempotent and latches: if the worker is inside a turn, the latch makes the
  worker start the next turn after the current one ends instead of racing a second
  `Job.Ask` into the channel.

## Admission timing (one path)

```
turn loop:
  turn += 1
  opened = false
  loop:
    decision = InputPolicy.admit(claimed_batch?)   // default: accept as-is
    ...
  step boundary:
    claimed = Inbox.claim(boundary, turn)          // boundary: turn start = NextTurn, else NextStep
    admitted = InputPolicy.admit(claimed)          // seam; default passthrough (phase 4)
    if admitted is rejected: Inbox.return_claim(claimed); close turn; continue
    for m in admitted: SessionStore.append(m); on_event(LoopEvent.Injected/Steered/Notice)
    compaction check (sees the appended messages)
    model request → tools → results
    if no tool calls and Inbox.state().next_step is empty:
        TurnStopping.run(turn)                     // seam (phase 4); may deliver steering
    if no tool calls and Inbox.state().next_step is empty: finish
```

- **Ordering within a batch**: `next-step` (steer, then notices/context in insertion order)
  before the one `next-turn` message; claimed batch is appended in that order. `next-turn`
  contributes at most one message per turn (dsh rule), so queued follow-ups become separate
  turns.
- **Mid-turn human message** = `deliver(NextStep, msg)`; UI shows it immediately as pending
  (not as a `›` bubble until the loop reports the append). This is what `AgentLoop.steer`
  becomes; keep the method as a one-line wrapper during migration so existing tests/callers do
  not break.
- **Idle wakeup notice**: the poller delivers `NextTurn` with `source: "job"` and wakes; the
  loop claims it as the turn's opening message (so it is still one message, one turn, and its
  source survives replay).
- **Compaction**: compaction runs after the claim/append at a step boundary, so input typed
  during compaction stays in the inbox (never lost, never queued twice) as long as the claim
  happens *before* the long preparation — the same guarantee pi gets by re-polling after
  `prepareNextTurn`. If compaction itself blocks the worker, the TUI still renders the pending
  rows because they are in the log projection, not in the worker.
- **Cancel / error / rollback**:
  - `Esc`-cancellation leaves the inbox untouched (`keepInput` is the default; matches dsh
    `keepInbox: true` for the user-facing stop). A claimed-but-unopened batch is returned to
    `next-turn` by `run_loop`'s existing failure/rollback path (`ShadowMark`) plus an explicit
    `return_claim`, so a cancelled turn never eats a queued message.
  - A failed turn's `ShadowMark` hides the claim splices it produced in the projection, so
    replay sees the message still pending; `return_claim` re-queues it at the head.
  - `rewind` (`SessionControl.branch_to`) and `/clear` call `Inbox.clear()` first (one
    `canceled` splice per non-empty list) so a branched session does not inherit pending
    input; forks inherit nothing pending (pending is live input, not history).
- **Crash recovery**: on session load, `DefaultInbox.repair()` returns any claim whose owning
  turn never produced a `user/message` (the log has the pure-deletion splice but no admitted
  message for that turn) by appending a `returned` splice at the next seq. Same idea as dsh's
  `restoreInterrupted` + `admitting` projection, reduced to what a single-process writ needs.

## UI (TUI)

- Pending state is read through `writ.core.Inbox.state()`; `UiMsg.InboxLoaded { next_step,
  next_turn }` is pushed by the worker after every mutation (no polling, no new task).
- Above the prompt: a dock like pi's `Steering:` / `Follow-up:` rows (i18n keys
  `queue.steering`, `queue.followup`, `queue.hint`), one line per item, collapsed when >2.
- Keys: `Alt+Up` dequeues everything into the editor (pi's `app.message.dequeue`), `Esc` on the
  dock (or `/queue`) opens a panel whose Enter actions are **edit** (prefill input),
  **remove**, **steer** (move a `next-turn` item to `next-step` while busy), mirroring dsh's
  QueueDock actions; the two-step arm pattern already used by `/jobs` kill fits.
- Transcript rendering already keys off `Message.source` (`who: "job"` → dim `⚙` block, no undo
  hit); add `"steer"` as a normal `›` bubble (it is human-authored) with no rewind anchor? —
  steering *is* a human message and may be an undo anchor like any `user/message`; only
  injected sources lose undo.
- Status row shows the pending count when non-zero (`⏳ 2`), like the running-jobs chip.

## Plugin surface

- `plugins/background`: keeps the registry, but drops `take_notices` / the notice inbox from
  `LocalJobs`; settlement calls `writ.core.Inbox.deliver(.NextStep, notice)` directly (source
  `"job"`) and asks the wake seam for an idle wake. The `awaited`, `killedByModel` and
  “a `job_output` read withdraws the pending notice” rules stay in `background` (they are
  policy about one job's read cursor), it just finds its pending notice by id through
  `Inbox.state()` / `Inbox.remove(id)` instead of keeping a second queue in memory.
- Any future producer (schedule/cron, hooks, subagent continuation) is just
  `Inbox.deliver(.NextStep, Message { role: .User, content, source: "schedule" })` and optionally
  `wake()`; no changes to the loop or the TUI.
- `InputPolicy` (phase 4) is the writ-sized analogue of dsh's `agent/pre-step`: a default
  passthrough seam `admit(claimed: Vec<PendingInput>) -> InputDecision { Enter { messages } |
  Reject }` so plan-mode/approval/redaction plugins can drop or rewrite a claimed batch
  without editing the loop. `TurnStopping` (phase 4) is the analogue of
  `agent/turn-stopping`: a seam called before a turn closes that may `deliver(.NextStep, …)`
  to keep it going (goal/loop plugins, future scheduled continuations).

## Migration and phases

All phases keep old logs readable: every new JSON field has a default (`InboxSplice` fields,
`Message.id`, `Message.source`), and an old log folds to an empty inbox.

| Phase | Scope | Files | Tests |
|---|---|---|---|
| 0 | `EVENT_INBOX` + `InboxSplice` + `fold_inbox` + `Message.id` + `DefaultInbox`/`NoInbox` seam | `core/session.blood`, `core/message.blood`, `core/inbox.blood` (new), `core/core_tests.blood` | fold/splice validation, claim/return, duplicate-id rejection, old-log decode, MemorySession + FileSession round-trip |
| 1 | Route steering and job notices through `Inbox`; loop claims at step boundary; remove `SteerState` and `Jobs.take_notices`; idle wake = `NextTurn` + wake; `AgentLoop.steer` becomes a wrapper | `core/agent.blood`, `core/jobs.blood`, `plugins/background/background.blood`, `tui/main.blood`, background tests | steering survives resume; notice not duplicated; claim returned on cancel/error; no append between tool call/result |
| 2 | Unified prompt admission: TUI `Job.Ask` carries only text; worker `AgentLoop.submit` delivers `NextTurn` + wakes, so human prompts and wakeup notices share one path and one queue (fixes “queued behind stale turns” structurally) | `core/agent.blood`, `tui/main.blood`, `tui/tui_tests.blood` | busy prompt queues as next-turn; wake latch; undo/replay mapping for `source` kinds |
| 3 | UI dock + `/queue` panel (edit/remove/steer/dequeue), pending count chip, `take_all` back to editor, crash repair on session load | `tui/main.blood`, `tui/i18n.blood`, `tui/tui_tests.blood`, `plugins/session/session.blood` | dock render, keymap, edit/remove/steer splices, repair of dangling claims, dequeue |
| 4 | Wake budget seam (`WRIT_MAX_WAKES`), `InputPolicy` and `TurnStopping` seams with default passthrough | `core/inbox.blood`, `core/agent.blood`, `tui/main.blood`, `plugins/background/background.blood` | budget reset on human claim; reject returns batch; turn-stopping steers one more step |

Phases 0–1 are the ones that pay for themselves immediately (durable steering, no lost
pending work, one delivery authority); 2–3 are the user-visible win; 4 is what future
orchestration plugins need.

## Non-goals

- **No multi-agent mailbox / team protocol.** `Inbox` is one session's input queue. Cross-agent
  messaging, if it ever lands, is a separate seam (a producer that `deliver`s into another
  agent's inbox).
- **No remote/client echo reconciliation.** dsh's `queued` / `steering` local echoes exist
  because a browser client races a remote host. The TUI is in-process; the durable projection
  is the display source.
- **No per-item priority or preemption.** Ordering is FIFO within each list and
  `next-step`-before-`next-turn` at a turn boundary. A human stop is cancellation, not a
  preempting insert.
- **No inbox in SQLite.** Pending input is canonical session state (rebuilt from the log), not
  derived metadata.
