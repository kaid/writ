# writ.tui

Terminal frontend plugin (entry: `writ.tui.main`). Part of [writ](../README.md).

## Runtime

The TUI runs the agent loop on a forked worker task inside one `scope` and receives updates over
channels, so model and tool calls never block rendering; exiting cancels and joins both tasks
before releasing channels and shared flags.

## Interaction

- **Input**: multiline prompt visible with the terminal cursor (IME-friendly). `Enter` sends;
  `Shift+Enter` or `Ctrl+J` inserts a newline; a trailing `\` + `Enter` also inserts a newline for
  terminals that do not report Shift+Enter. The input grows up to 5 lines.
- **Readline/editline prompt editing**: Blood's `tui.TextInputState` provides the base document
  editing/undo primitives; writ layers a readline-style keymap on top. Motions:
  `Ctrl+A`/`Ctrl+E` line start/end, `Ctrl+B`/`Ctrl+F` char, `Alt+B`/`Alt+F` and
  `Ctrl+Left`/`Ctrl+Right` word, `Ctrl+P`/`Ctrl+N` line/history, `Home`/`End`, `Up`/`Down`.
  Editing: `Ctrl+H`/`Backspace`, `Ctrl+D` delete forward (quits only when the input is empty),
  `Ctrl+K`/`Ctrl+U`/`Ctrl+W` and `Alt+D`/`Alt+Backspace`/`Ctrl+Backspace` kill with a kill
  ring (`Ctrl+Y` yank, `Alt+Y` yank-pop), `Ctrl+T` transpose chars, `Ctrl+Z` undo,
  `Ctrl+Shift+Z`/`Alt+Z`/`Ctrl+_` undo/redo, `Ctrl+L` redraw. Context-aware defaults:
  `Ctrl+E` moves to line end when the draft is non-empty, otherwise toggles tool expansion;
  `Ctrl+T` transposes when non-empty, otherwise cycles effort.
- **History**: `Up` / `Down` browse previous prompts from the first/last input line; the draft is
  restored when returning to the bottom. `Ctrl+P`/`Ctrl+N` do the same at the multiline edges.
  `Ctrl+R` / `Ctrl+S` open incremental reverse/forward history search (`bck-i-search: ...` in the
  status row); type to filter, `Ctrl+R`/`Ctrl+S` step matches, `Enter` accepts the match into the
  editor, and `Esc`/`Ctrl+G` cancels back to the original draft.
- **Voice/IME input**: an Enter queued for submit is canceled if text arrives immediately after
  it in the same input burst, and on Kitty-capable terminals an Enter/newline event without a
  physical `us_key` identity is treated as a line break rather than submit, so voice input
  methods that emit a newline/Enter between phrases no longer submit the previous phrase.
- **Multi-provider selection**: the header shows `writ` and `provider/model · effort`; `/provider` opens the
  active-route picker (current route marked), while `/model` lists provider-qualified choices and
  `/model <provider>/<id> [effort]` switches directly. Session state records provider + model +
  effort as log-only `prefs` events in the session JSONL and restores it on resume/restart.
- **Pending-input queue dock (conditional)**: while the session inbox (`writ.core.Inbox`) holds
  pending input, a dock appears directly above the prompt and disappears when nothing is queued.
  Rows are tagged `steer:` (`next-step` human/input), `job:` (`source == "job"` notices), or
  `queued:` (`next-turn` prompts); up to 3 are shown with a hint
  line. `Alt+↑`/`Alt+↓` select, `Enter` on an empty prompt edits the selected row in place
  (`Enter` saves, `Esc` cancels), `Alt+S` moves a `next-turn` row to `next-step`, `Alt+X` removes
  it, and `Alt+Q` returns every pending row to the editor. Queued prompts are not echoed into the
  transcript until the loop admits them (`LoopEvent.UserMessage`), so the transcript always
  matches the durable log; a `source: "job"` notice renders as a dim `⚙` context block rather
  than a user bubble and has no undo control. Idle `next-step` job notices wake the worker and
  are promoted to a `next-turn` wakeup turn instead of sitting in the dock. When a first-call
  failure/cancel rolls a prompt back into the inbox, the queue holds the single copy (it is not
  also restored into the input box or retry button while transient bubbles are rebuilt from the log).
- **Scrolling**: the transcript follows the newest entry; `PgUp` / `PgDn` scroll manually.
- **Streaming**: assistant text appears as `● writ (writing)` while deltas arrive; each model
  step emits `AssistantEnd` so a streamed block closes before its tool cards appear, and the
  final `Done` reuses that block instead of duplicating it. Streaming `Delta`/`Reasoning` messages
  only update state; an 80 ms busy pulse (the poller `Tick`) coalesces and redraws at most ~12 fps
  while a turn is running, and idle ticks are no-ops, keeping high-frequency output cheap. The
  spinner in the status row shows `thinking...`, `responding...`, `running <tool>...`, or
  `cancelling...`.
- **Thinking / reasoning**: provider `reasoning_content` deltas accumulate into a
  `▸ thinking (N chars) — click to show` block above the assistant text; clicking it toggles
  `▾ thinking ... click to hide` and shows the full reasoning in faint text. Reasoning is
  persisted on assistant `Message.reasoning` together with the producing provider route
  (`Message.provider`), and replayed as `reasoning_content` **only to the same provider route**
  (Pi/OPPI-style within a route; switching providers or legacy unattributed messages drops the
  replay state before dispatch), so long tool loops keep their plan across steps and resumes
  without leaking one provider's private replay text to another. Resumed sessions restore the
  collapsed thinking block from history; compaction transcripts include reasoning (clipped per
  message) so summaries do not lose the rationale behind earlier steps.
- **Tool cards**: every tool call is a raised card with a running/done/failed marker and its
  output (display-capped at 3000 chars); `ToolEnd` updates the same card in place. The card
  header shows the actual call: `bash` displays its full command (wrapped if long/multiline),
  `read`/`read_image`/`edit`/`write` display name + path, and resumed sessions recover these
  titles from the preceding assistant `tool_calls`. A `read_image` result shows the image (see
  below) instead of the text envelope the model receives.
- **Images in the transcript**: a tool result or user message that carries `writ.core.ImageRef`s
  shows the image itself in the card when the terminal speaks the Kitty graphics protocol
  (`tui/images.blood`). Images are transmitted once with a virtual placement (`a=T,f=100,U=1`)
  written straight to stdout before the frame that shows them, and drawn as grid cells: each cell
  is the Kitty placeholder `U+10EEEE` plus the row and column diacritics, colored with a
  foreground RGB whose 24-bit value is the image id (`PackedColor.rgb`). Because the picture lives
  in ordinary cells, scrolling, clipping, selection geometry and redraws all behave like text —
  the plain-text transcript projection reserves the same number of rows as blank lines so the
  layout matches. Detection: `terminal.caps_from_env()` plus Kitty/WezTerm/Ghostty environment
  signals fed through `terminal.Caps.resolve_image_protocol` (tmux, screen and zellij stay
  text-only); truecolor is required because the id rides the cell foreground color. PNG objects
  are transmitted as stored; JPEG/GIF/WebP are converted with `sips` (macOS) or `magick` and
  cached under the attachment store's `derived/` directory. Either way every image also gets a
  caption line; terminals without image support show `[Image: shot.png [image/png] 800x600]`
  instead. `WRIT_IMAGE_PROTOCOL=none|kitty` forces text or Kitty, and `WRIT_ATTACHMENTS_DIR`
  relocates the store the TUI reads bytes from.
- **Cancellation**: while a turn is running, `Esc` or `Ctrl-C` cancels it (the model stream polls
  the cancel flag per chunk, the approval wait polls it too, and the loop stops before the next
  step or tool); a cancelled turn shows `turn cancelled` and the worker is ready for the next
  prompt. When idle, `Esc` and `Ctrl-C` clear the input and `Ctrl-D` quits. `/quit` (and `Ctrl-D`
  on an empty input) restores the terminal and exits the process immediately even if a model request is still
  streaming — in-flight work is cancelled, not awaited. A failed or cancelled turn restores the
  session snapshot, so no dangling user prompt or unpaired `assistant(tool_calls)`/`tool`
  messages remain for the next turn.
- **Failed requests (429/403/quota/network)**: provider HTTP failures never enter the model
  conversation history or session file, and the token/message counters stay unchanged (the turn
  is rolled back atomically). `ModelError` carries structured `kind`/`retryable`/`retry_after_ms`
  metadata mapped by the provider from HTTP status/body (stream errors now include the provider's
  HTTP body). Core auto-retries retryable `rate_limit`/`server`/`network` failures up to 3 times
  with exponential backoff (2s base, 30s cap), emitting `Retrying` so the TUI shows
  `retry N/3 in Ns` and clears partial streamed text; auth (401/403), quota/balance, and billing
  errors are not auto-retried. After the retry budget/final failure, the error row classifies the
  failure (`rate limited`, `quota/balance exhausted`, `authentication/forbidden`,
  `network/service unreachable`, `provider server error`), restores the failed prompt into an
  empty input, and shows **Retry / Cancel** controls beside the input row (Chinese: `重试` /
  `取消`). Retry resends the failed prompt (or the current draft), Cancel clears the restored
  prompt and dismisses the failure, and
  submitting any new message clears the controls. Prompt history still keeps the failed prompt
  for `Up` / `Ctrl+R` recall (local only, never replayed to the model unless resubmitted);
  auto-compaction is skipped on failed turns.
- **Token usage & cache hit rate**: provider-reported `usage` from chat-completion responses
  and the final SSE chunk (requested with `stream_options.include_usage`) is normalized by the
  shared `writ.openai` engine into `writ.core.TokenUsage` (`prompt_tokens`, `completion_tokens`,
  `cached_tokens: Option<u64>`, `reasoning_tokens`), returned on `ModelReply.usage`, and emitted
  per model step as `LoopEvent.ModelUsage` -> `UiMsg.ModelUsage`. The status row shows the latest
  model call's cache hit rate (`cache 75%`, Chinese `缓存 75%`) computed as
  `cached / prompt` and rounded to a percent. OpenAI `prompt_tokens_details.cached_tokens`,
  DeepSeek `prompt_cache_hit_tokens` / `prompt_cache_miss_tokens`, and Anthropic-style
  `cache_read_input_tokens` are recognized; when a provider reports no cache accounting (or
  before the first reply of a new turn) the indicator is hidden rather than shown as 0%.
- **Jump to latest**: scrolling up shows a clickable pill over the bottom row of the transcript
  (`↓ Jump to latest message · Ctrl+End`, tinted with the active effort accent). Click it or press
  `Ctrl+End` to jump back to the newest message and resume tail-follow; `Ctrl+Home` jumps to the
  top and disables tail-follow.
- **Effort-themed UI**: the active effort selects a whole-UI accent palette rather than only a
  text suffix — `minimal`/`low` mint, `medium` blue, `high` violet, `xhigh`/`max` coral, `off`
  default — applied to accent inks
  (header brand, status spinner, input prompt, assistant labels, running tool markers, selection
  highlight, jump pill) and subtle tints of raised/selected surfaces, while `/effort`, `Ctrl-T`,
  and the effort panel keep the text label in sync. Effort is stored per assistant/tool session
  message (and inferred for the preceding user bubble), so historical messages keep the colors of
  the effort they were produced with; switching effort only restyles the chrome/non-message UI and
  new messages.
- **Undo history (rewind)**: each persisted user message shows a small `↶` control at the right
  edge of its block. Clicking it opens a centered yes/no confirmation (`Yes` / `No`, also `y`/`n`,
  `Enter`/`Esc`; Chinese: `是` / `否`) with the message preview; confirming branches at that user message into a new
  session file (`SessionControl.branch_to`) and switches to it, leaving the original session
  intact and resumable via `/sessions`. Tool-call pairing is preserved, and the prompt-prefix
  cache stays reusable up to the cut point. The core `SessionHistory` seam still exposes
  in-place truncation (`DefaultSessionHistory` layer, boundary validation), while the TUI only
  renders the button/modal and queues `Job.Rewind`.
- **Slash commands** (whitelist only; any other `/...` text, such as an absolute path, is sent
  as a normal prompt): `/help`, `/info`, `/model`, `/model <id> [effort]`, `/effort`, `/approve`,
  `/sessions`, `/jobs`, `/resume [id]`, `/new`, `/compact`, `/clear`, `/quit`. `/info` opens a
  scrollable session-info panel with the session id, model, context occupancy, message count,
  cwd, approval mode and loaded plugins (the handler no longer prints the session id or plugin
  list in the header). On exit, writ prints a resume hint using the current session id:
  `resume: writ -r <id>  (or writ --resume <id>)`. Passing the id resumes directly; bare
  `writ -r` / `writ --resume` opens the searchable session picker at startup (cancel with `Esc`
  or `Ctrl-C` to exit without creating a session file).
- **Slash completion**: typing `/...` (a command name without arguments) shows a suggestion
  list below the prompt; `↑↓` moves the selection, `Tab` completes it, and `Enter` applies and
  runs the highlighted match (the first match by default) when the command name is unfinished.
  Only whitelisted commands are dispatched (other `/...` input, such as an absolute path, is a
  normal prompt).
- **Panels below the prompt**: `/model`, `/effort`, `/sessions` and `/jobs` open a panel directly
  under the input row (pi-style, not a floating overlay) with `↑↓`/`jk` selection (also
  `PgUp`/`PgDn` and mouse wheel), `Enter` to act, `Ctrl+N` for a new session in the searchable sessions panel,
  `Esc`/`q` to close. The `/sessions` and `/resume` panels instead use the input row as a live
  search box: local multi-term fuzzy matches over id/first prompt/path appear immediately, and
  async full-text recall then reorders to matching sessions with the matched message snippet in
  the detail row (so `j`/`k`/`q` type into the query; navigate with arrow keys/PgUp/PgDn/wheel,
  close with `Esc`; stale worker responses are ignored by generation/query checks). The transcript viewport shrinks accordingly while a panel or suggestion
  list is visible. The `/jobs` panel lists the current session's jobs with kind, status, elapsed
  time, exit code/detail and label; the focused row shows a bounded tail of the job's output
  under the list. `Enter` is a two-step kill (it arms on the first press, and a second press
  within 4 s requests cancellation; the armed state clears when the panel closes), and the
  status row shows a running-jobs count while any job is live.
- **Model fuzzy search**: opening `/model` turns the input row into a live search box
  (placeholder `Search models...`). Typing filters and ranks the model list by case-insensitive
  fuzzy subsequence match over provider, model id and display label; space-separated terms must
  all match (for example `verc flash`). `↑↓`/`PgUp`/`PgDn`/mouse wheel move the selection,
  `Enter` switches to the highlighted model, and `Esc` closes and clears the search. While the
  model panel is open, letters such as `j`, `k` and `q` are search text rather than panel keys.
- **Terminal activity / Rex Program Activity**: `writ.tui` (`tui/activity.blood`) is the terminal
  integration layer. It sets the tab title to `writ - <cwd basename>`, reports OSC 7501 program
  status (`working` while a turn/compaction runs, `blocked` while an approval or undo dialog
  waits, `done` on a finished turn, `error` on failure, `idle` otherwise) and emits OSC 9;4
  indeterminate progress with a 1 s keepalive while working. The records clear on exit. In Rex,
  enabling Program Activity → Play sounds / Show notifications gives working dots in the tab and
  a completion/error sound automatically; `WRIT_PROGRAM_STATUS=0` disables all of it. Keeping this
  in the TUI frontend keeps core free of terminal escape sequences and lets a different frontend
  replace the behavior.
- **Model vs effort**: `/model` selects only the model (unique list, current marked);
  effort/thinking level is separate: `/effort` opens the effort panel listing the current model's
  supported canonical levels (`off`/`minimal`/`low`/`medium`/`high`/`xhigh`/`max` as supported),
  and `Ctrl-T` cycles through them. Switching models preserves the other dimension by clamping
  effort to the nearest supported level, and selecting an unsupported effort is rejected atomically.
- **Mouse wheel & overlay scrollbar**: scrolling up/down over the transcript scrolls it by 3
  lines and disables tail follow, exactly like PgUp/PgDn. The scrollbar is hidden while idle,
  appears as a thin thumb while mouse-scrolling (fading out after ~1.2s), and widens into a
  thick draggable thumb only when the pointer is in the right-edge gutter (hover or drag).
- **Text selection & copy**: drag over transcript text to select it (highlighted); releasing
  copies the selected text automatically (pi-style), with `copied N chars` in the status row.
  Double-click selects a word, triple-click selects a line, dragging beyond the transcript edge
  scrolls while extending the selection, and selections are anchored to content across scrolls.
  Copy uses `pbcopy` on macOS, `wl-copy`/`xclip`/`xsel` on Linux, `clip` on Windows, with an
  OSC 52 fallback for terminals that support it.
- **Context usage & compaction**: the status row shows `~used/window tok (percent%) · M msg`
  (for example `~51.6k/1M tok (5%) · 72 msg`) using the active model's resolved context window,
  turning warning-colored at 90%+, and refreshes the window on model/provider/session switches.
  `/compact` summarizes
  older turns into one structured system summary (Goal/Decisions/Files/Errors/Open tasks) and
  keeps a token-budgeted recent tail (at least the last 4 projected messages, safe user/assistant
  boundaries, complete `assistant(tool_calls) -> tool` groups, and the original user goal
  anchored verbatim for long single-turn splits). The pluggable `CompactionStrategy` /
  `Summarizer` seams (defaults: `pi-default` + independent summary request with previous-summary
  chaining) select and summarize; the executor validates that the projected view is strictly
  smaller before appending a `CompactionCheckpoint` (raw events stay in the log, projection
  hides the shadowed range). Summaries are validated (shape, size and length-stop checks;
  transcript-like output is retried once and rejected without committing). The default auto
  threshold is model-window aware (`window - reserve`, with a 10%/32k headroom and
  `keepRecent = min(32768, 16% of window)`; per-model `model_context_windows` rules override the
  provider fallback; system prompt, tool schemas and output reserve all count, and
  provider-reported prompt usage is preferred with only the appended tail estimated), or an
  explicit `WRIT_COMPACT_TOKENS` override (`0` disables). Auto-compaction runs **between model
  steps inside the current turn** and after a turn; a provider-confirmed context-overflow error
  compacts once and retries the same request. The TUI shows an
  `auto-compacted context: ~before -> ~after tok` notice. Failure or a non-shrinking result
  leaves the projection unchanged.
- **Collapsible tool output**: cards longer than 8 lines show the first 8 plus a
  `[... N more lines — Ctrl+E or click to expand]` hint. Clicking that hint toggles that card
  individually (and shows `[click or Ctrl+E to collapse]` when open); `Ctrl+E` remains the
  expand/collapse-all shortcut and resets per-card overrides.
- **Markdown rendering**: assistant text strips inline `**`/`__`/backtick markers, renders
  headings without `#`, code fences as indented quiet lines with comment/keyword tinting, and
  markdown pipe tables (header + `---` separator + rows, including `:---` / `---:` alignment) as
  box-drawn grids fitted to the transcript width.
- **Diff cards**: `edit` results carry `- old` / `+ new` lines; tool cards color added lines green
  and removed lines red, and `write`/`read`/`bash` cards show their output.
- **Tool approval is opt-in**: the default policy is `off`, like pi — all tools run directly.
  Set `approval: "dangerous"` (only risky bash commands such as `rm -rf`, `sudo`, `git push
  --force`) or `"all"` (bash/edit/write) in the profile, or cycle with `/approve`
  (`off → dangerous → all → off`). When a tool does ask, `bash` uses `run bash? y/n`; `edit`/
  `write` also show their full arguments preview. `y`/`Enter` allows, `n`/`Esc` denies,
  `Ctrl-C` cancels the turn. While approval is pending, scrolling/history/typing still work;
  only y/n/Esc and empty-input Enter are reserved for the decision. A denied call returns
  `tool call denied by user` to the model as an error result.

Pi-style layout: raised header with brand/model, tinted user blocks (`› ...`),
accent assistant markers (`● writ`), red error blocks, a status row with spinner + cwd, a visible
prompt row, and a key-hint footer. UI text is localized (English default, Chinese via
`WRIT_LANG=zh` or profile `"lang": "zh"`): placeholders, statuses, panels, slash-command labels
and help, buttons, undo confirmation, failure notes, compact/reconnect notices, and tool/thinking
hints all switch together; reasoning content and model/tool output stay verbatim.

## Headless frontends (the machine surface)

Besides the interactive TUI the same binary is a headless agent a middleware/orchestrator can
drive. Nothing here schedules, leases or verifies work: one prompt in, an event stream and a
record out. The sources are `tui/run.blood` (`run`, `describe`, `record`) and `tui/serve.blood`
(`serve`); tests live in `tui/run_tests.blood` and `tui/serve_tests.blood`.

### `writ run` — one headless turn

```sh
writ run --prompt "fix the failing test" --cwd ./worktree --json --tag task=42 --tag attempt=1
writ run --prompt-file brief.md --append-prompt acceptance.md --session task-42 --events run.ndjson
```

Flags (all optional except a prompt source; `writ run --help` prints the same list):
`--prompt <text>` / `--prompt-file <path>` / `--prompt -` (stdin), `--append-prompt <path>`
(text appended to the prompt — brief / acceptance / budget), `--cwd <dir>`, `--profile <path>`,
`--model <spec>`, `--effort <name>`, `--approval off|dangerous|all`,
`--approval-policy deny|allow`, `--max-steps <n>`, `--max-wakes <n>`, `--tag key=value`
(repeatable, opaque to writ), `--session <id>`, `-r/--resume [id]`, `--json`, `--events <path>`,
`-h/--help`.

The prompt is delivered into the durable inbox (`next-turn`) and the run drives the same
`AgentLoop.run_next` the TUI drives: it drains every queued prompt, waits for background jobs to
settle, and promotes a job completion notice into a wakeup turn (subject to `--max-wakes`,
0 = unlimited). `--json` prints one JSON object per line on stdout, each with `"schema":1` and a
`"type"`:

| `type` | Shape (camelCase) |
|---|---|
| `started` | `session`, `sessionPath`, `provider`, `model`, `effort`, `profile`, `cwd`, `approval`, `approvalPolicy`, `tags` |
| `user_message` | `text`, `source` (empty = human, `steer`, `job`, …), `msgIndex` |
| `text_delta` / `reasoning_delta` | `delta` |
| `assistant_end` | `text` (one model reply finished) |
| `model_usage` | `promptTokens`, `completionTokens`, `totalTokens`, `cachedTokens`, `reasoningTokens` |
| `tool_start` | `id`, `name`, `arguments` |
| `tool_end` | `id`, `name`, `content`, `isError` |
| `approval_request` | `id`, `name`, `arguments`, `decision` (`allow`/`deny`) — the headless policy's answer |
| `retrying` | `attempt`, `maxRetries`, `delayMs`, `message` |
| `compacted` / `pruned` | `beforeTokens`, `afterTokens`, (`beforeMessages`, `afterMessages`) / `pruned` |
| `job` | `jobEvent` (`registered`/`progress`/`stopping`/`detached`/`settled`/`removed`), `job` (the run-record job row) |
| `error` | `message` (`exitReason` of a failed run; the `done` record repeats it) |
| `done` | `exit`, `record` (the run record envelope below) — always last |

`--approval-policy` is what a headless run does when a tool call needs approval (there is no
human attached): `deny` (default) answers `deny` — the loop returns `tool call denied by user`
to the model and the run exits `2` — and `allow` answers `allow`. The gate itself is the profile
policy: `off` asks nothing, `dangerous` asks for risky bash, `all` asks for bash/edit/write.

Exit codes (stable contract):

| code | meaning |
|---|---|
| 0 | ok |
| 2 | at least one tool call was denied by the approval policy (`exitReason: approval_denied`) |
| 3 | the model call failed after the loop's retry budget (`model_error*`) |
| 4 | the turn was cancelled |
| 5 | the per-turn step cap was reached (`max_steps`) |
| 6 | usage: unknown flag, missing/empty prompt, unknown model/effort |
| 7 | internal |

Without `--json` the run streams the assistant text to stdout (nothing else); errors go to
stderr with the same exit codes. `--events <path>` writes the ndjson stream (the same lines the
`--json` run printed) to a file when the run ends.

### The run record

`writ run`'s `done` event and `writ record` share one envelope (`RunRecord`, `"schema":1`):
`session`, `sessionPath`, `tags[]`, `provider`, `model`, `effort`, `profile`, `cwd`, `approval`,
`exit`, `exitReason`, `result` (the final assistant text), `usage{promptTokens, completionTokens,
totalTokens, cachedTokens, reasoningTokens, contextTokens, messages, steps, toolCalls,
modelCalls}`, `jobs[]{id, kind, label, status, detail, exitCode, startedAt, finishedAt,
durability, spillPath}`, `files{read[], modified[]}` (the compaction file-op projection of the
session: modified wins over read-only), `approvals{asked, denied, policy}`, `durationMs`.

### `writ record <session-id|path> [--json]`

Rebuilds the same envelope from a stored session log: `result` (last assistant text), `usage`
(counts/estimates: steps = assistant messages, toolCalls = their tool calls), `files` (checkpoint
chain + projected tool calls), `jobs` (from the log's `EVENT_JOB` records: `registered` opens a
row, `settled` closes it with status/detail/exitCode/finishedAt). Facts only a live run knows
(provider token usage, exit code, tags, profile, cwd) keep their defaults and `exitReason` reads
`from_log`. Exits 6 when the session file does not exist.

### `writ describe [--json]`

Prints the capability card (always JSON): `name`, `version`, `profile`, `approval{default, modes,
policy}`, `capabilities{headless, describe, record, steer, inbox, jobs, resume, approval, serve,
worktree:"cwd-only", acp}`, `current{provider, model, effort, label, contextWindow,
inputModalities}`, `models[]` (cached provider choices), `tools[]{name, summary}`, `host{rex,
rexBlock?, rexServer?, herdr}` (detected from `REX_BLOCK`/`REX_SERVER`/`HERDR_ENV=1`) and
`paths{sessionDir, jobsDir}`. `serve`/`acp` are false until those surfaces land.

### `writ serve --stdio` — the long-lived control plane

Newline-delimited JSON on stdin/stdout. Requests are `{"id":N,"method":"...","params":{...}}`;
responses are `{"id":N,"ok":true,"result":{...}}` or `{"id":N,"ok":false,"error":{"code":...,
"message":...}}`; everything the loop emits is a notification line with `"type"` — the same
shapes as `writ run --json` (`started` is not repeated; `turn_done{text}`, `turn_failed{message}`,
`turn_cancelled{message}`, `approval_request{id,name,arguments}` and
`approval_decision{id,decision}` bracket the turn events).

| method | params | result |
|---|---|---|
| `ping` | — | `{pong:true}` |
| `describe` | — | the capability card |
| `session` | — | `{session, sessionPath, messages, tokens, busy}` |
| `record` | — | the run record envelope built from the live log |
| `task.submit` | `{prompt}` | `{queued:true, session, pending}` — queues a next-turn prompt and wakes the loop |
| `task.steer` | `{text}` | `{steered, queued}` — mid-turn `next-step` (`source: steer`) when a turn runs, otherwise queued as the next prompt |
| `task.cancel` | — | `{}` — cancels the running turn (the loop rolls the claim back, so the prompt is pending again; `inbox.remove`/`inbox.clear` drop it) |
| `approval.respond` | `{id, decision: allow\|deny}` | `{accepted}` — answers the pending `approval_request` |
| `inbox.state` | — | `{nextStep[], nextTurn[]}` rows `{id, target, text, source}` |
| `inbox.remove` | `{id}` | `{removed}` |
| `inbox.clear` | — | `{n}` — returned to the sender, not run |
| `shutdown` | — | `{}` then EOF-like exit: cancel, join the worker, drain the writer |

One turn runs per queued prompt; a failed or cancelled turn ends the drain (the rolled-back
prompt stays pending, the client decides what to do with it). Approval-gated tools block the
turn until `approval.respond` arrives (or the turn is cancelled); the profile's `approval` is
the gate, same as `run`'s `--approval`. EOF on stdin is a shutdown. `writ serve --help` prints
the method list.

A background **pump task** (80 ms, the same duty the TUI poller and `writ run`'s pump do) runs
next to the loop worker: it drains `JobRunner` tasks (`codemode`/`subagent` background tools),
calls `Jobs.poll(owner)` — under the single-delivery-point rule that is where a settlement's
`job/settled` record and completion notice are emitted — and streams every `JobEvent` as a
`{"type":"job","jobEvent":"registered|progress|stopping|detached|settled|removed","job":{…}}`
notification. When the owner is idle and a job-origin notice is pending, the pump promotes it to
a queued prompt (`source: "job"`) and wakes the loop, so a finished background job gets its
wakeup turn without the client asking (the `writ run` rule, unbounded wakes). Background jobs
need `writ.background` in the profile (and a job-capable `bash` tool).


## Host adapters and the skill

`tui/host.blood` keeps writ a good tenant of the terminal hosts that carry several agents
(Rex, Herdr):

- `host_context_of(rex_block, rex_server, rex_client, herdr_env, herdr_pane)` (pure, tested) and
  `host_context()` detect a host from the environment values it sets in every terminal
  (`REX_BLOCK`/`REX_SERVER`/`REX_CLIENT`, `HERDR_ENV=1` + `HERDR_PANE_ID`). Rex wins if both are
  present.
- The frontends compose `HostPromptFrom(host_line)` instead of `writ.core.MinimalPrompt`: the
  minimal prompt plus one line naming the host, its block/pane and the CLI that reaches peers
  (`rex ls|split|block call|block stream`, `herdr agent list|prompt|wait|pane split`). The line is
  read once at startup because `std.sys.Env` is not shareable and the prompt is built on the
  loop's worker task. With no host in the environment the prompt is byte-identical to
  `MinimalPrompt` (core stays Env-free; `writ.core.minimal_prompt_text(input)` is the shared
  pure body). `writ describe`'s `host{rex, rexBlock, rexServer, herdr}` reports the same
  detection.
- `writ skill show` prints the skill (markdown with YAML frontmatter) that teaches another agent
  to drive writ: `writ run --json` flags/events/exit codes, the `writ serve --stdio` method
  table, `writ describe` and `writ record`. `writ skill setup` installs it where the agents on
  this machine read skills — `~/.claude/skills/writ/SKILL.md` (or `$CLAUDE_CONFIG_DIR`) when
  `~/.claude` exists, and `~/.agents/skills/writ/SKILL.md` (Codex, OpenCode, Pi, Antigravity CLI)
  when `~/.agents` or `~/.codex` exists — reporting `created` / `updated` / `unchanged` per
  target (`skill_targets` is pure and tested). No settings file is edited and no hook is
  installed: writ's own prompt already carries the host line.

### Idle job wakeup coalescing

Idle job notices are promoted with `promote_job_notice`: all pending `source: "job"` items in
`next-step` are coalesced into **one** `next-turn` wakeup message (each item bounded to 3 KiB,
combined cap 16 KiB). This preserves the "one wakeup prompt" intent—`Inbox.claim(.NextTurn)` also
claims the `next_step` queue, so promoting only one item used to let the first wake sweep up to a
dozen stale job notices into a burst of `role: user` history entries.

### Control plane vs turn worker

The TUI main worker is a lightweight dispatcher. Model/effort/provider/job-board commands are
handled immediately there even while a turn is streaming; only agent-lifecycle jobs (Wake,
Resume/NewSession/Compact/Rewind/SetApprovalMode) are forwarded to a separate sequential turn
worker running `AgentLoop`. `/model` returns cached choices immediately and requests a catalog
refresh through a non-blocking channel handled by its own worker, so a slow network refresh
cannot stall `/model` selection or Ctrl-T effort cycling. All auxiliary workers block on
channels/sleep and do not poll or spin while idle.

### Cancellation

Ctrl-C/Esc cancels the turn and immediately calls `Jobs.cancel_attached(owner)`, which marks every
running foreground job for cancellation. Bash foreground children poll their registry cancel flag
every ~100ms and terminate the process group (SIGTERM, then SIGKILL after 2s). Foreground CodeMode
registers an attached job, slices its crimsonjs engine (`Engine.set_job_budget`, default 4000
instructions per `run_step`) so cancellation is observed even in synchronous `while(true)` loops,
and is settled as Killed. Foreground Subagent delegates to cancellable `Model.stream()` and settles
Killed on cancellation. Background/detached jobs are never touched by turn cancellation.
