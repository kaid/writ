# writ.core

Seams + minimal defaults + manifest host + profile contract. Part of [writ](../README.md).

## Architecture

Everything that can vary is a Blood **service**; a replaceable **layer** implements it. The TUI
composition picks the layers with `provide { ... }` and the loop only asks for the seams.

| Seam | Default / current layer | Purpose |
|---|---|---|
| `writ.core.Model` + `ModelSwitch` | `EchoModel` (offline), `writ.opencode.OpenCodeModel`, `writ.vercel.VercelModel`, `writ.openai.MultiOpenAiModel` (composite over provider routes) | complete/stream and switch provider/model at runtime; `ModelChoice.input_modalities` / `ModelSwitch.input_modalities()` report declared text/image input; `ModelSwitch.resolve_model(model)` returns exact-model `ModelInfo` (context/output reserve, input modalities, optional `ModelReasoning` efforts + default) merged from config overrides, provider catalog and reference specs |
| `writ.core.Tools` | `NoTools`, `writ.tools.BuiltinTools`, `writ.tools.ImageReadTools`, `writ.mcp.McpTools`, `writ.codemode.CodeModeTools` | expose tool specs and execute tool calls |
| `writ.core.Attachments` | `NoAttachments`, `writ.attachment.LocalAttachments` | content-addressed image store: `save_image(bytes, name) -> ImageRef`, `image_bytes(ref)` |
| `writ.core.Prompt` | `MinimalPrompt` | build the compact oppi/pi-style system prompt |
| `writ.core.SessionStore` | `MemorySession`, `writ.session.FileSession` | append-only event log (truth) + pure projection to model messages |
| `writ.core.Recall` / `RecallStore` | `NoRecall` / `NoRecallStore`, `writ.recall.LocalRecall` + `writ.store.SqliteRecallStore` | read-only cross-session and pre-compaction history search/context; canonical `EVENT_MESSAGE` entries are indexed even when later shadowed/compacted; consumed by preloaded Code Mode `recall` API, `writ recall` CLI and optional `writ mcp` adapter |
| `writ.core.SessionMetadata` / `ModelCatalogCache` / `ModelMetadataCache` | `NoMetadataStore` (inert/JSON fallback), `writ.store.SqliteMetadataStore` | rebuildable session index/prefs, provider model catalog caches (`model_cache`) and reference model capability specs (`model_spec_cache`); the JSONL log remains canonical |
| `writ.core.Jobs` | `NoJobs` (inert), `writ.background.LocalJobs` | in-memory background-job registry: identity, owner, lifecycle, output ring/cursors, kill/poll; producers (`bash`) register and settle |
| `writ.core.JobMetadataStore` | `NoJobMetadata` (inert), `writ.store.SqliteJobMetadata` | optional derived job records (`JobRecord`: id/owner/kind/label/status/exit code/pid/log path/cursor); written on register/settle only |
| `writ.core.JobRunner` | `NoJobRunner` (inert), `writ.background.QueueJobRunner` | data-only queue of background tool tasks (`JobTask`: id/kind/tool/arguments) drained by the frontend's runner task, which executes `writ.core.Tools.call` and settles the job (`codemode` / `subagent` `run_in_background`) |
| `writ.core.AgentLoop` | `DefaultLoop` | prompt -> model -> tools -> model until done (unlimited steps by default, optional `WRIT_MAX_STEPS` cap), with retries, events/cancellation, token estimate and compaction; claims pending inbox input (`writ.core.Inbox`) at step boundaries (`run_next` claims one `next-turn` prompt plus all `next-step` items), runs claimed batches through `InputPolicy`, and calls `TurnStopping` before closing a turn |
| `writ.core.Inbox` | `NoInbox` (inert), `DefaultInbox` over the session log | durable pending input (`next-step` steering / injected context, `next-turn` queued prompts) folded from log-only `EVENT_INBOX` splices: `deliver`/`state`/`claim`/`return_claim`/`replace`/`remove`/`take_all`/`clear`/`repair`; see [INBOX.md](INBOX.md) |
| `writ.core.InputPolicy` / `TurnStopping` | `AllowAllInput` / `NoTurnStopping` | pre-step admission gate (reject or rewrite a claimed batch) and the turn-closing boundary (a listener may deliver a `next-step` item to keep the turn open) |
| `writ.core.ToolResultPruner` | `NoToolPruner` (inert), `RecentToolPruner` (TUI default) | no-model pre-compaction: replaces old tool results in the projection with short placeholders (`EVENT_PRUNE` log record) before an LLM summary is attempted |
| `writ.core.SessionControl` | `writ.session.FileSession` | list/resume/new sessions for `/sessions`, `/resume`, `/new` and CLI |

TUI startup activates **every** provider whose credential is reachable: OpenCode when its
credential is available and Vercel AI Gateway when `AI_GATEWAY_API_KEY` / `WRIT_VERCEL_*` / pi
auth is available. Both are composed into one `writ.openai.MultiOpenAiModel` layer (one engine per
provider route) so `/model` can switch between them at runtime; when neither credential exists it
falls back to `EchoModel` so the TUI still runs offline. `profile.model` can force a single route
with `opencode`, `vercel` (alias `vercel-ai-gateway`) or `echo`; the default `auto` activates all
credential-backed routes. Tools are always the built-in layer in the current composition.

Today's wiring is static (Blood compiles trusted plugins into the binary). The manifest host is
the contract for composition and validation; a future CLI/profile loader can use it to select
and check plugins before `provide` runs.

Pending input admission (human prompts, mid-turn steering, job notices, injected context) goes
through the `Inbox` seam described in [INBOX.md](INBOX.md), which also records the event schema,
timing rules and implementation notes.

## Plugins and manifests (trusted)

Every plugin is a trusted Blood source project with a `writ.plugin.json` manifest at its root:

```json
{
  "id": "writ.tools",
  "name": "Built-in coding tools",
  "version": "0.1.0",
  "kind": "tools",
  "entry": "",
  "description": "...",
  "provides": ["tools.builtin"],
  "requires": ["writ.core"],
  "capabilities": ["fs", "process"],
  "trusted": true
}
```

- `id`, `name`, `version` are required and non-empty.
- `kind` is free-form (`core`, `frontend`, `model`, `tools`, ...).
- `provides` / `requires` name plugin ids; the host refuses missing requirements and duplicate ids.
- `trusted` must be `true` for now: writ only loads trusted plugins.
- `capabilities` is descriptive metadata.
- Unknown JSON keys are ignored, so manifests can grow compatibly.

Shipped manifests:

| Project | id | kind | provides | requires |
|---|---|---|---|---|
| `core/` | `writ.core` | `core` | core defaults | — |
| `plugins/opencode/` | `writ.opencode` | `model` | `model.opencode` | `writ.core` |
| `plugins/vercel/` | `writ.vercel` | `model` | `model.vercel` | `writ.core` |
| `plugins/tools/` | `writ.tools` | `tools` | `tools.builtin` | `writ.core` |
| `plugins/mcp/` | `writ.mcp` | `tools` | `tools.mcp` | `writ.core` |
| `plugins/codemode/` | `writ.codemode` | `tools` | `tools.codemode` | `writ.core` |
| `tui/` | `writ.tui` | `frontend` | `frontend.tui` | `writ.core`, `writ.opencode`, `writ.vercel`, `writ.tools`, `writ.codemode` |

`writ.core.Manifest.parse`, `Manifest.validate` and `writ.core.PluginHost` implement the format in
`core/manifest.blood`. The compiled TUI registers `writ.core`, `writ.opencode`, `writ.vercel`,
`writ.tools` and `writ.tui` at startup and shows their ids in the title bar. `plugins/openai/` is a
shared library package (`writ.openai`), not a separate plugin manifest: both provider plugins wrap
it with their own credentials, headers and model filters.

## Composition profile

`writ.profile.json` (lookup: `WRIT_PROFILE`, `./writ.profile.json`, then
`~/.writ/profile.json`) selects the linked layers and is validated against the manifest host:

```json
{
  "plugins": ["writ.core", "writ.attachment", "writ.session", "writ.opencode", "writ.vercel", "writ.tools", "writ.background", "writ.codemode", "writ.tui"],
  "model": "auto",
  "tools": "builtin",
  "prompt": "minimal",
  "session": "file",
  "approval": "off",
  "lang": "en"
}
```

- `plugins` must name plugins compiled into the binary (unknown ids fail startup). The default
  profile enables core, attachment, session, opencode, vercel, tools, background jobs, Code Mode
  and TUI. `writ.background` supplies the job registry (`writ.core.Jobs`) and the
  `job_output` / `job_list` / `job_kill` tools; `bash` advertises `run_in_background` and
  promotes a timed-out foreground command to a background job while it is listed. Optional tool
  plugins (`writ.subagent`, `writ.mcp`) stay **opt-in**: add their id to `plugins` to make their
  tools callable. When `writ.codemode` is enabled, MCP tools are hidden from the
  provider-facing tool list (no 133-schema dump) and become discoverable/callable inside a
  `codemode` script; direct tools are `bash`, `read`, `read_image`, `edit`, `write`, `codemode`.
- `model`: `auto` (OpenCode when a credential exists, then Vercel AI Gateway, else echo),
  `opencode`, `vercel` (alias `vercel-ai-gateway`), or `echo`.
- `tools`: `builtin` (the OPPI-style tools: bash/read/read_image/edit/write, plus `codemode`
  when the plugin is enabled) or `none`.
- `prompt`: `minimal` (compact OPPI-style prompt).
- `session`: `file` (append-only JSONL event log + projection) or `memory`.
- `approval`: `off` (default, pi-like: no approval prompts), `dangerous` (only risky bash
  commands need y/n), or `all` (every bash/edit/write needs y/n). `/approve` cycles the policy.
- `lang`: `en` (default) or `zh` (Simplified Chinese) for TUI UI strings; `WRIT_LANG` overrides
  the profile at runtime. English is the source/default language; translations live in
  `tui/i18n.blood`.

Invalid profiles print `writ: ...` and exit 2; `Profile` lives in `core/profile.blood`.

## Compact context

The session architecture is intentionally split into three layers:

1. **Immutable session log** (`SessionStore.events()`): append-only truth. Compaction never
   deletes or rewrites original messages; it appends a `CompactionCheckpoint`.
2. **Context projection** (`project_log` / `project_messages`): a pure function from the log (and
   current shadow/checkpoint markers) to the messages sent to the model, including tool-pair
   repair.
3. **Compaction strategy/executor** (`core/compaction.blood` + `core/agent.blood`): pluggable
   `CompactionStrategy` (`should_compact(view, budget, trigger)` + `plan(view, budget)`;
   selection-only) and `Summarizer` (`summarize(SummaryRequest)`) seams. The executor validates
   that the candidate projection is strictly smaller and only then appends the checkpoint;
   failure or a non-shrinking result leaves the log/projection untouched.
   - `ToolResultPruner` seam (`NoToolPruner` inert; `RecentToolPruner` is composed by the TUI):
     before an LLM compaction is attempted on `Auto` pressure or on a provider `ContextOverflow`,
     the executor asks the pruner for old tool results to replace with short placeholders.
     Replacements are committed as a log-only `EVENT_PRUNE` record (raw events stay intact and a
     shadow/rollback hides the prune); `project_log` applies them (content replaced, images
     dropped), `raw_messages` keeps the original bytes. `RecentToolPruner` keeps the recent tail
     within `keep_recent_tokens` plus the newest two tool results verbatim and prunes older tool
     results above 128 estimated tokens (or carrying images). If pruning alone brings the request
     under the budget, the LLM summary is skipped (`LoopEvent.Pruned` / `UiMsg.Pruned` notice);
     otherwise compaction proceeds with the pruned view. Checkpoints also record the summarizer
     mode (`summarizer: "pi" | "replay"`).
   - Default `PiCompactionStrategy` (`pi-default`): safe user/assistant cuts (tool groups intact),
     token-budget recent tail with a 4-message protection floor, verbatim goal anchor for
     single-turn splits, and previous-summary chaining on repeated compactions.
   - Default `PiSummarizer`: independent summary request (Pi-style), carrying the previous
     summary and cumulative file operation list forward when recompacting; the transcript uses
     explicit `[User]`/`[Assistant]`/`[Assistant tool calls]`/`[Tool result name id]` labels,
     clips per-field content (reasoning 1k, tool results 2k, tool args 1k, message text 8k
     bytes), caps the whole transcript (120k bytes, keeping the first goal and newest messages),
     wraps it in `<conversation>` with an explicit "summarize, do not continue" instruction.
     Complete summaries that stop at the output cap are rejected; the executor also validates
     the summary shape/size (24k bytes max, no transcript/role-play markers), retries once on a
     malformed result, and refuses to commit if still invalid. The executor appends deterministic
     `<read-files>` / `<modified-files>` path lists to the checkpoint summary and stores them on
     the checkpoint.
   - Optional prefix replay mode (`WRIT_COMPACT_SUMMARIZER=replay` or the drop-in
     `ReplayPrefixSummarizer` layer): replays the exact main request prefix (same system prompt,
     tool schemas and projected messages up to the cut) and appends only a short summary
     instruction, so providers with prefix KV caching can reuse the main conversation prefix;
     `PiSummarizer` honors the executor's `prefer_prefix_replay` mode request, and custom
     summarizer layers can replace either behavior while keeping the immutable log and executor
     invariants.
   - Budgets are model-window aware: providers expose `ModelSwitch.context_window()` /
     `output_reserve()`. The selected model's window resolves from explicit
     `model_context_windows` rules (`model-or-glob` → tokens), then the provider catalog's
     declared `context_window` (in-memory or disk-cached), then the provider fallback
     (`context_window`/env, default 128000). The default formulas are
     `reserve = max(min(output reserve, window/4), min(max(floor(window * 10%), 32768), window/2))`,
     `keepRecent = min(32768, floor(window * 16%))`, and auto threshold = `window - reserve`
     (for 128k: reserve 32,768, threshold 95,232, keepRecent 20,480) unless `WRIT_COMPACT_TOKENS`
     is set (0 disables). Usage counts the system prompt, tool schemas and messages; when the
     provider reports real `usage.prompt_tokens`, that is preferred and only messages appended
     after the request are estimated as tail. Auto/manual/overflow triggers are explicit:
     provider-confirmed context-overflow errors (`ContextOverflow`) compact once with the
     overflow trigger (bypassing the pressure threshold) and retry the request once per turn.

`writ.core.MinimalPrompt` follows OPPI's classic, minimal prompt almost verbatim: one identity
line ("no one will answer questions: work until the task is fully done, verify, then summarize"),
`Tools: bash, read, edit, write, codemode.` with short OPPI-style lines for the built-ins and
Code Mode (including the `nohup CMD > /tmp/NAME.log 2>&1 &` background note), the facts line,
optional context files, and `Working directory: cwd`. It adds no filler instructions and no
extra tool lines: optional plugins (background/subagent/MCP) are only listed when enabled, and
MCP schemas are never dumped into the provider tools list while Code Mode is active. Built-in
tool descriptions/schemas are tightened to the same concise style to keep tool-definition
context small.

## Images in messages

`writ.core.Message` and `writ.core.ToolResult` keep `content` as the text part and add
`images: Vec<ImageRef>` (defaulted, `omit_empty` in JSON, so logging and projections predating
images decode unchanged). `ImageRef` is metadata only: BLAKE3 digest id, `mediaType`, `bytes`,
`width`, `height`, optional `name`, and `originalWidth`/`originalHeight` when the store shrank the
image. An image enters a turn through `read_image` (`plugins/tools`): it sniffs the header, calls
`Attachments.save_image`, and returns the text envelope (`<path>`, `<type>image</type>`, format,
pixel size) beside the reference.

- `estimate_message_tokens` bills `ESTIMATED_IMAGE_TOKENS` (2000) per attached image, and
  `compaction_transcript` writes `[images: image/png 800x600]` so summaries keep track of them.
- `modalities_allow_images` / `modalities_refuse_images` interpret the modality list a provider
  declares: an **empty** list means "unknown" and never blocks an image request; only a declared
  list without `"image"` marks the model text-only.
- Providers encode `images` into request parts (`writ.openai`); a message replayed to a text-only
  model degrades to `[image omitted: model <id> does not accept images; attachment <digest>]`.
