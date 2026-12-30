# writ

`writ` is a minimal, replaceable harness written in Blood. It borrows the service-seam shape of
DeepSeek Harness (everything is a service or plugin) and the compact context style of
[pi](https://github.com/earendil-works/pi) and [oppi](https://github.com/huggingface/oppi).

## Shameless AI-slop disclaimer

This project is, without a shred of shame, shamelessly copied and mashed together from **oppi**,
**pi**, and **DeepSeek Harness**. It was piled together by **pi + oppi + DeepSeek V4.1 Flash** —
in plain words, this is **AI slop**: the kind of code you get when you let pi and oppi feed
DeepSeek V4.1 Flash for long enough. We are not proud of how much of this was "written" by a model
that will never have to maintain it. If AI slop offends your engineering sensibilities, please
avoid using it; consider yourself warned (and honestly, so are we).

```
core/                 writ.core     seams + minimal defaults + manifest host + profile contract
plugins/openai/       writ.openai   shared OpenAI-compatible provider engine (requests, SSE, errors, model cache)
plugins/opencode/     writ.opencode OpenAI-compatible model provider (OpenCode Go/Zen)
plugins/vercel/       writ.vercel   Vercel AI Gateway model provider (AI_GATEWAY_API_KEY)
plugins/tools/        writ.tools    bash, read, edit, write tools
plugins/session/      writ.session  append-only JSONL event log + pure projection + --resume + session control
plugins/background/   writ.background detached background jobs (bg_start/bg_status/bg_kill) + JobBoard
plugins/subagent/     writ.subagent one-shot focused subagent tool
plugins/mcp/          writ.mcp      stdio MCP client tools (mcp__<server>__<tool>)
plugins/codemode/     writ.codemode Code Mode (crimsonjs sandbox) + lazy tool/MCP catalog
plugins/crimsonjs/    crimsonjs      Blood-native JavaScript subset engine (arena heap + bytecode VM)
tui/                  writ.tui      terminal frontend plugin (entry: writ.tui.main)
```

## Architecture

Everything that can vary is a Blood **service**; a replaceable **layer** implements it. The TUI
composition picks the layers with `provide { ... }` and the loop only asks for the seams.

| Seam | Default / current layer | Purpose |
|---|---|---|
| `writ.core.Model` + `ModelSwitch` | `EchoModel` (offline), `writ.opencode.OpenCodeModel`, `writ.vercel.VercelModel`, `writ.openai.MultiOpenAiModel` (composite over provider routes) | complete/stream and switch provider/model at runtime |
| `writ.core.Tools` | `NoTools`, `writ.tools.BuiltinTools`, `writ.mcp.McpTools`, `writ.codemode.CodeModeTools` | expose tool specs and execute tool calls |
| `writ.core.Prompt` | `MinimalPrompt` | build the compact oppi/pi-style system prompt |
| `writ.core.SessionStore` | `MemorySession`, `writ.session.FileSession` | append-only event log (truth) + pure projection to model messages |
| `writ.core.AgentLoop` | `DefaultLoop` | prompt -> model -> tools -> model until done (unlimited steps by default, optional `WRIT_MAX_STEPS` cap), with retries, events/cancellation, token estimate and compaction |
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

## OpenCode model provider

`plugins/opencode` sends OpenAI-compatible chat-completions requests and maps the reply to
`writ.core.ModelReply` (text + tool calls + reasoning + finish reason). `Model.stream` uses SSE
(`http.SseParser` over `Client.open` + `read_body`) and forwards text/reasoning deltas to the
caller as they arrive; `complete` keeps the non-streaming buffered path for tests and simple
callers. Both paths share one request builder: bearer/org/session headers plus
`x-opencode-client: writ`, `User-Agent: writ/0.1.0`, and `Accept` (`application/json` or
`text/event-stream`). Non-stream requests time out after 180s total; streams have no whole-response
timeout (only connect/headers and a 120s idle timeout) so long reasoning turns aren't cut off.
Reasoning is read from `reasoning_content`, `reasoning`, or `reasoning_text` and replayed as
`reasoning_content`; HTTP errors and SSE/API error frames are classified into structured
`ModelErrorKind` values, and `Retry-After` / `Retry-After-Ms` headers become `retry_after_ms`
hints for the core retry loop. `/model` discovers the live catalog from `<base_url>/models`
(OpenAI-style `{ "data": [...] }`, chat models only) and merges any `WRIT_MODELS` / config
`models` extras and the active model. The catalog is cached in memory and on disk at
`~/.cache/writ/models.json` (`WRIT_MODELS_CACHE` overrides the path): the panel shows the cached
list immediately and refreshes from the provider in the background when the cache is older than
5 minutes. If discovery fails it falls back to the built-in choices.

Credential lookup order (same sources pi/opencode-console use):

1. `WRIT_OPENCODE_API_KEY` or `OPENCODE_API_KEY` (plus optional `WRIT_OPENCODE_ORG_ID` / `OPENCODE_ORG_ID`).
2. `~/.pi/agent/auth.json` entries `opencode-go`, then `opencode` (`key` or `access`).
3. `$XDG_DATA_HOME/opencode-console/credential.json` or `~/.local/share/opencode-console/credential.json`
   (`access` OAuth token + `orgID`).

Configuration (environment, read once at startup by `writ.opencode.load_config`):

| Variable | Default | Meaning |
|---|---|---|
| `WRIT_MODEL` / `OPENCODE_MODEL` | `iceman-contributor-free` | model id on the OpenCode Go endpoint; free model works with tools |
| `WRIT_EFFORT` / `OPENCODE_EFFORT` | `high` | `reasoning_effort` sent with the request (matches Pi's default thinking level) |
| `WRIT_MODEL_BASE_URL` / `OPENCODE_BASE_URL` | `https://opencode.ai/inference/go/openai/v1` | endpoint prefix (`/chat/completions` is appended) |
| `WRIT_SESSION_ID` | `writ-opencode-session` | `x-opencode-session` header |
| `WRIT_MODELS` | empty | comma-separated extra model ids merged into the live `/model` catalog (also config `models`) |
| `WRIT_MODELS_CACHE` | `~/.cache/writ/models.json` | on-disk cache of the provider model list (TTL 5 minutes) |
| `WRIT_CONFIG` | `~/.writ/config.json` | JSON config file for model/effort/efforts/base_url/session_id/max_tokens/context_window |
| `WRIT_MAX_STEPS` | `0` (unlimited) | optional per-turn tool-step safety cap; `0` = unlimited like pi/DSH, `N` stops after N model steps |
| `WRIT_MAX_TOKENS` | `16384` | max output tokens per model reply (also config file `max_tokens`); 4096 was too low for reasoning models and could return reasoning-only/empty replies |
| `WRIT_COMPACT_TOKENS` | unset (model-window policy) | explicit auto-compaction threshold override in tokens; `0` disables auto-compaction; unset computes `window - reserve` from the active provider context window |
| `WRIT_CONTEXT_WINDOW` / `WRIT_VERCEL_CONTEXT_WINDOW` | `128000` | model context window used for compaction budgeting (also config file `context_window`) |
| `WRIT_COMPACT_SUMMARIZER` | `pi` | summarization execution mode: `pi` (independent summary request) or `replay`/`prefix`/`dsh` (replay the main request prefix + append instruction for KV-cache reuse) |
| `WRIT_CODEMODE_ALLOW` | empty (allow all) | comma-separated inner-call allowlist for `codemode` (`echo,mcp__server__*`); unlisted calls return a script error |
| `WRIT_PROGRAM_STATUS` | `1` | terminal activity integration: OSC 7501 program status + OSC 9;4 progress + title (`0` disables) |
| `WRIT_LANG` | `en` | UI language: `en` (default) or `zh` (Simplified Chinese); overrides profile `lang` |

Config file fields: `model`, `effort`, `base_url`, `session_id`, `max_tokens`, `context_window`,
`models`, `efforts` (all optional). Precedence is environment > config file > built-in defaults. `/model <id> [effort]`
switches the active model at runtime (provider layer holds the config in a shared mutex;
`ModelSwitch.current()` drives the header and `/model` output). `ModelSwitch` also exposes
`choices()` (unique models, each tagged with its provider), `current_provider()`, `providers()`,
`select_provider()`, `current_model()`, `select_model()`, `current_effort()`, `select_effort()` and
`efforts()` for `/provider`, `/model` and `Ctrl-T`. Provider-qualified specs such as
`/model vercel/deepseek/deepseek-v4.1-flash high` switch both provider and model; a bare model id
applies to the active provider. The selected provider, model and effort are saved per session in
`<session>.jsonl.state.json` whenever they change (also copied on branch/rewind and initialized on
`/new`), and restored automatically when that session is resumed or when writ restarts into it.
Legacy state files without `provider` restore against the active provider.

### Reasoning effort levels and model profiles

Canonical effort levels, in ascending order, are:
`off`, `minimal`, `low`, `medium`, `high`, `xhigh`, `max`. `high` is the default. `off` disables
reasoning by omitting `reasoning_effort` from the provider request entirely; every other supported
level is sent as `reasoning_effort` (`low`, `medium`, `high`, `max`, and `minimal`/`xhigh` where the
model supports them). TUI accent colors follow the same scale: `minimal`/`low` mint, `medium` blue,
`high` violet, `xhigh`/`max` coral, and `off`/empty uses the default palette.

Each model advertises only the efforts it supports. Resolution is model-aware and case-insensitive:

1. An exact model-id rule from the config `efforts` map.
2. Otherwise the most-specific matching `*`/`?` glob rule from `efforts` (most non-wildcard
   characters wins).
3. Otherwise a built-in family profile:
   - `deepseek`: `off`, `low`, `medium`, `high`, `max`
   - `gpt-5` / `gpt5` / `codex` / `o1` / `o3` / `o4`: `off`, `minimal`, `low`, `medium`, `high`, `xhigh`
   - `claude`: `off`, `low`, `medium`, `high`, `max`
   - `gemini` / `glm` / `grok`: `off`, `low`, `medium`, `high`
   - anything else: all seven canonical levels.
4. Rules may contain only canonical levels; unknown entries are ignored and duplicates collapse
   into canonical order.

```json
{
  "model": "deepseek/deepseek-v4.1-flash",
  "effort": "high",
  "efforts": {
    "deepseek/*": ["off", "low", "medium", "high", "max"],
    "zai/glm-5.3": ["off", "low", "high"],
    "*": ["low", "medium", "high"]
  }
}
```

The same `efforts` map is accepted in `~/.writ/vercel.json` (or `WRIT_VERCEL_CONFIG`). When the
active model changes, writ clamps the current effort to the closest level the target model supports
(ties prefer the higher level); an unrecognized configured effort falls back to `high`. `/model
<id> <effort>` and `/effort` reject an effort the target model does not support without mutating
state, while `/model <id>` with no effort preserves the current level clamped to the new model.
The `/effort` panel and `Ctrl-T` cycle through the active model's supported levels only.

Tested end-to-end through the TUI with tool calls:

```sh
./writ                                                    # free iceman-contributor-free, effort high
WRIT_MODEL=deepseek-v4.1-flash WRIT_EFFORT=high ./writ    # DeepSeek V4.1 Flash 1214, high effort
```

The TUI composes `http.Client.Reactor` with `allow_http` + `allow_private_ips` enabled because a
personal machine may use Clash fake-IP DNS (`198.18.0.0/15`), local proxies or loopback model
servers; keep that in mind if you later expose writ to untrusted prompts.

## Vercel AI Gateway provider

`plugins/vercel` (`writ.vercel`) is a thin provider over the shared `writ.openai` engine. It
targets `https://ai-gateway.vercel.sh/v1` by default (OpenAI-compatible chat completions + SSE),
filters `/models` discovery to `type == "language"` models tagged `tool-use`, and defaults to
`deepseek/deepseek-v4.1-flash` with effort `high`.

Credentials are resolved in order:

1. `WRIT_VERCEL_API_KEY`
2. `AI_GATEWAY_API_KEY`
3. `VERCEL_OIDC_TOKEN`
4. `~/.pi/agent/auth.json` entry `vercel-ai-gateway` (`key` or `access`)

Configuration (`~/.writ/vercel.json` or `WRIT_VERCEL_CONFIG`; environment overrides config):
`WRIT_VERCEL_BASE_URL` / `WRIT_MODEL_BASE_URL`, `WRIT_VERCEL_MODEL` / `WRIT_MODEL`,
`WRIT_VERCEL_EFFORT` / `WRIT_EFFORT`, `WRIT_VERCEL_MAX_TOKENS` / `WRIT_MAX_TOKENS`,
`WRIT_VERCEL_CONTEXT_WINDOW` / `WRIT_CONTEXT_WINDOW`, and `WRIT_VERCEL_MODELS` / `WRIT_MODELS`
(comma-separated extras) plus config `models`, `context_window` and `efforts` (the same
per-model effort-capability map described above). The model
catalog is cached at `~/.cache/writ/vercel-models.json` (`WRIT_VERCEL_MODELS_CACHE` /
`WRIT_MODELS_CACHE`), with the same 5-minute memory/disk cache behavior as OpenCode. If `/models`
discovery fails, it falls back to built-in DeepSeek/GLM choices. Use `WRIT_VERCEL_*` to avoid
sharing OpenCode's `WRIT_MODEL_BASE_URL`/`WRIT_MODELS` overrides when both providers are
configured.

## Multi-provider activation

The TUI uses `writ.openai.MultiOpenAiModel` (`plugins/openai/multi.blood`) whenever at least one
credential-backed provider is available. Each `ProviderRoute` carries an id (`opencode`,
`vercel`), display name and its own `OpenAiConfig`/engine, so providers keep independent model,
effort, catalog cache, context-window and output-reserve state.

- `profile.model = "auto"` (default) activates **all** routes with usable credentials. Explicit
  `opencode` / `vercel` profiles activate just that route; `echo` stays offline.
- `ModelSwitch.current()` reports `provider/model · effort` (e.g.
  `opencode/iceman-contributor-free · high` or `vercel/deepseek/deepseek-v4.1-flash · high`).
  `ModelSwitch.choices()` and `refresh_choices()` aggregate every active provider and annotate
  each `ModelChoice` with `provider`.
- Selection parsing matches known provider ids longest-first before the `/`, so model ids that
  contain `/` (Vercel gateway ids) remain intact; `vercel-ai-gateway` is accepted as an alias for
  `vercel` in `/provider` and `/model`. `/provider <id>` switches route while keeping that
  provider's own selected model/effort; `/model` without a provider prefix targets the active
  provider.
- TUI interaction: `/provider` opens a small panel listing active routes with the current one
  marked; `/model` opens the usual model panel with provider-qualified values (`provider/model`)
  and labels (`opencode · <label>`), so picking an entry switches provider when needed. The
  header/status row shows the provider-qualified label, and `/model <provider>/<id> [effort]`,
  `/provider <id>`, `/provider` all persist the selection to the session state file.
- Provider-specific effort rules, context window and output reserve are applied when the active
  provider changes, so compaction budgets follow the selected route.
- Provider-private replay state is route-scoped: `ModelReply.provider` is stored on each
  assistant `Message.provider`, and `writ.openai` only sends an assistant message's
  `reasoning` back as `reasoning_content` when the target engine's provider id matches. Switching
  `/provider` or `/model` to another route drops the old route's reasoning replay (the text stays
  in session history and the TUI thinking block); legacy messages with no provider stamp are
  treated as unattributed and are not replayed to a configured route.

## Built-in tools

`plugins/tools` implements the oppi/pi tool set over `writ.core.Tools`:

- `bash` — fresh shell in the working directory, default 300 s timeout (`timeout` seconds, capped
  at 24 h), combined stdout/stderr, head+tail clip at 12,000 chars, exit/timeout notes. Output is
  captured through a file, and timeouts abort only the foreground shell (not its process group),
  so background jobs started with `nohup CMD > log 2>&1 &` survive both normal return and
  timeout (OPPI-style). When output exceeds 12,000 chars the complete output is saved to
  `/tmp/writ-output/bash-<ns>.log` and the inline marker names the file plus `grep -n` /
  `sed -n 'START,ENDp'` hints. Common argument aliases are accepted (`cmd` for bash,
  `file_path`/`filePath`/`filename`/`file`/`absolute_path` for path, `old_string`/`new_string`/
  `old`/`new` for edit fields, `contents`/`text`/`data` for write content); missing required
  arguments report the parameter name and expected signature.
- `read` — UTF-8 text, 1-based `offset` and `limit` (default 2000 lines), clipped output (no image support; the prompt says text file).
- `edit` — exact `oldText` → `newText` replacements; each `oldText` must match exactly once;
  the result includes `- old` / `+ new` diff lines.
- `write` — create or overwrite a file.

Each tool carries a JSON Schema in `ToolSpec.parameters`, which the OpenCode provider forwards as
the OpenAI tool definition. Relative paths resolve against the working directory captured at
composition.

## Session persistence and resume

`plugins/session` implements `writ.core.SessionStore` as an **append-only JSONL event log** (v2)
plus a pure projection; original user/assistant/tool/reasoning messages are never edited or
deleted. The session file lives under `~/.writ/sessions/<id>.jsonl` by default; `WRIT_SESSION_DIR`
overrides the directory.

- Every log record is a `SessionEvent` with monotonic `seq` and `kind`: `meta` (v2 header),
  `message` (verbatim `Message`), `compaction` (`CompactionCheckpoint` with `shadowFromSeq`,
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
- Legacy JSONL files (bare `Message` lines, no `v`/`kind`) load as version 1 events without being
  rewritten; new events append as v2, and `SessionStore.version()` reports the effective version
  (1 legacy, 2 event log). Old already-compacted legacy files can only recover what they still
  contain; new compactions start preserving full history.

```sh
./writ                        # new session file sess-<timestamp>.jsonl
./writ --resume               # resume the latest session file
./writ --resume <id>          # resume a named session
./writ --session <id>         # use a specific session id
./writ sessions               # list saved sessions with message counts (CLI)
```

In the TUI: `/sessions` lists sessions (current marked), `/resume <id>` switches to a saved
session and restores its transcript, `/new` creates a fresh session file, `/compact` summarizes
the conversation, `/clear` empties the current session.

A resumed session restores its projected messages into the transcript on startup. `/clear`
clears the transcript view and appends a `clear` shadow marker to the session log (the original
JSONL events remain). A profile with `"session": "memory"` passes an empty path and keeps the
append-only log in memory only.

## Composition profile

`writ.profile.json` (lookup: `WRIT_PROFILE`, `./writ.profile.json`, then
`~/.writ/profile.json`) selects the linked layers and is validated against the manifest host:

```json
{
  "plugins": ["writ.core", "writ.session", "writ.opencode", "writ.vercel", "writ.tools", "writ.codemode", "writ.tui"],
  "model": "auto",
  "tools": "builtin",
  "prompt": "minimal",
  "session": "file",
  "approval": "off",
  "lang": "en"
}
```

- `plugins` must name plugins compiled into the binary (unknown ids fail startup). The default
  profile enables core, session, opencode, vercel, tools, Code Mode and TUI. Optional tool plugins
  (`writ.background`, `writ.subagent`, `writ.mcp`) are **opt-in**: add their id to `plugins` to
  make their tools callable. When `writ.codemode` is enabled, MCP tools are hidden from the
  provider-facing tool list (no 133-schema dump) and become discoverable/callable inside a
  `codemode` script; direct tools are `bash`, `read`, `edit`, `write`, `codemode`.
- `model`: `auto` (OpenCode when a credential exists, then Vercel AI Gateway, else echo),
  `opencode`, `vercel` (alias `vercel-ai-gateway`), or `echo`.
- `tools`: `builtin` (the four OPPI-style tools: bash/read/edit/write, plus `codemode` when the
  plugin is enabled) or `none`.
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
   - Default `PiCompactionStrategy` (`pi-default`): safe user/assistant cuts (tool groups intact),
     token-budget recent tail with a 4-message protection floor, verbatim goal anchor for
     single-turn splits, and previous-summary chaining on repeated compactions.
   - Default `PiSummarizer`: independent summary request (Pi-style), carrying the previous
     summary and cumulative file operation list forward when recompacting; the executor also
     appends deterministic `<read-files>` / `<modified-files>` path lists to the checkpoint
     summary and stores them on the checkpoint.
   - Optional prefix replay mode (`WRIT_COMPACT_SUMMARIZER=replay` or the drop-in
     `ReplayPrefixSummarizer` layer): replays the exact main request prefix (same system prompt,
     tool schemas and projected messages up to the cut) and appends only a short summary
     instruction, so providers with prefix KV caching can reuse the main conversation prefix;
     `PiSummarizer` honors the executor's `prefer_prefix_replay` mode request, and custom
     summarizer layers can replace either behavior while keeping the immutable log and executor
     invariants.
   - Budgets are model-window aware: providers expose `ModelSwitch.context_window()` /
     `output_reserve()` (config/env, default 128000/16384). `reserve = max(output reserve,
     min(16384, window/4))`, `keepRecent = min(20000, floor(window * 16%))`, and auto threshold =
     `window - reserve` unless `WRIT_COMPACT_TOKENS` is set (0 disables). Usage counts the system
     prompt, tool schemas and messages; when the provider reports real `usage.prompt_tokens`,
     that is preferred and only messages appended after the request are estimated as tail.
     Auto/manual/overflow triggers are explicit.

`writ.core.MinimalPrompt` follows OPPI's classic, minimal prompt almost verbatim: one identity
line ("no one will answer questions: work until the task is fully done, verify, then summarize"),
`Tools: bash, read, edit, write, codemode.` with short OPPI-style lines for the built-ins and
Code Mode (including the `nohup CMD > /tmp/NAME.log 2>&1 &` background note), the facts line,
optional context files, and `Working directory: cwd`. It adds no filler instructions and no
extra tool lines: optional plugins (background/subagent/MCP) are only listed when enabled, and
MCP schemas are never dumped into the provider tools list while Code Mode is active. Built-in
tool descriptions/schemas are tightened to the same concise style to keep tool-definition
context small.

## Run and test

```sh
blood check                 # whole workspace
blood test                  # core, model provider, tools and TUI tests (headless tui.TestApp)
blood lint
blood build writ.tui.main -o ./writ
./writ                      # interactive TUI (needs a real terminal)
```

The TUI runs the loop on a forked worker task and receives updates through a channel + wake
channel, so model and tool calls do not block rendering.

### TUI interaction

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
- **Multi-provider selection**: the header shows `provider/model · effort`; `/provider` opens the
  active-route picker (current route marked), while `/model` lists provider-qualified choices and
  `/model <provider>/<id> [effort]` switches directly. Session state records provider + model +
  effort and restores it on resume/restart.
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
  `read`/`edit`/`write` display name + path, and resumed sessions recover these titles from the
  preceding assistant `tool_calls`.
- **Cancellation**: while a turn is running, `Esc` or `Ctrl-C` cancels it (the model stream polls
  the cancel flag per chunk, the approval wait polls it too, and the loop stops before the next
  step or tool); a cancelled turn shows `turn cancelled` and the worker is ready for the next
  prompt. When idle, `Esc` clears the input and `Ctrl-C` / `Ctrl-D` quit. `/quit` (and any quit
  key) restores the terminal and exits the process immediately even if a model request is still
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
  as a normal prompt): `/help`, `/model`, `/model <id> [effort]`, `/effort`, `/approve`,
  `/sessions`, `/jobs`, `/resume <id>`, `/new`, `/compact`, `/clear`, `/quit`.
- **Slash completion**: typing `/...` (a command name without arguments) shows a suggestion
  list below the prompt; `↑↓` moves the selection, `Tab` completes it, and `Enter` applies and
  runs the highlighted match (the first match by default) when the command name is unfinished.
  Only whitelisted commands are dispatched (other `/...` input, such as an absolute path, is a
  normal prompt).
- **Panels below the prompt**: `/model`, `/effort`, `/sessions` and `/jobs` open a panel directly
  under the input row (pi-style, not a floating overlay) with `↑↓`/`jk` selection (also
  `PgUp`/`PgDn` and mouse wheel), `Enter` to act, `n` for a new session in the sessions panel,
  `Esc`/`q` to close. The transcript viewport shrinks accordingly while a panel or suggestion
  list is visible.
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
- **Context usage & compaction**: the status row shows `~N tok · M msg`. `/compact` summarizes
  older turns into one structured system summary (Goal/Decisions/Files/Errors/Open tasks) and
  keeps a token-budgeted recent tail (at least the last 4 projected messages, safe user/assistant
  boundaries, complete `assistant(tool_calls) -> tool` groups, and the original user goal
  anchored verbatim for long single-turn splits). The pluggable `CompactionStrategy` /
  `Summarizer` seams (defaults: `pi-default` + independent summary request with previous-summary
  chaining) select and summarize; the executor validates that the projected view is strictly
  smaller before appending a `CompactionCheckpoint` (raw events stay in the log, projection
  hides the shadowed range). The default auto threshold is model-window aware
  (`window - reserve`, with `reserve`/`keepRecent` computed from the window; system prompt,
  tool schemas and output reserve all count, and provider-reported prompt usage is preferred
  with only the appended tail estimated), or an explicit `WRIT_COMPACT_TOKENS` override
  (`0` disables). Auto-compaction runs **between model steps inside the current turn** and after
  a turn; the TUI shows an `auto-compacted context: ~before -> ~after tok` notice. Failure or a
  non-shrinking result leaves the projection unchanged.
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

Pi-style layout: raised header with brand/model/plugin ids, tinted user blocks (`› ...`),
accent assistant markers (`● writ`), red error blocks, a status row with spinner + cwd, a visible
prompt row, and a key-hint footer. UI text is localized (English default, Chinese via
`WRIT_LANG=zh` or profile `"lang": "zh"`): placeholders, statuses, panels, slash-command labels
and help, buttons, undo confirmation, failure notes, compact/reconnect notices, and tool/thinking
hints all switch together; reasoning content and model/tool output stay verbatim.

## Background jobs

`plugins/background` wraps `writ.core.Tools` and appends:

- `bg_start {command}` — spawn a detached shell process (own session) writing output to
  `<jobs_dir>/<id>.log`, returning the job id, pid and log path.
- `bg_status {id?}` — one job's running/exited state and log tail (4000 chars), or a list of all
  jobs.
- `bg_kill {id}` — send `SIGTERM` to the job pid.

Jobs live in memory for the current process; log files outlive it. `WRIT_JOBS_DIR` overrides the
default `~/.writ/jobs`; `WRIT_MCP_CONFIG` overrides the MCP config path. A background poller task
polls `JobBoard.poll()` every 500 ms and posts `background job <id> finished` into the transcript
automatically, even while a model turn is running. `/jobs` opens the panel (Enter kills a job);
while open, the panel refreshes its job list every ~2 s from the same poller.

## Subagent

`plugins/subagent` wraps `Tools` and adds `subagent {prompt}`: one fresh `Model.complete` call
with a focused system prompt, no tools, and a 12,000-char prompt cap. Other tool calls delegate
to the inner layer.

## MCP

`plugins/mcp` reads a stdio MCP config (`~/.writ/mcp.json` or `WRIT_MCP_CONFIG`, overridden by
`WRIT_MCP_CONFIG` env):

```json
{ "servers": [ { "name": "fs", "command": "npx", "args": ["-y", "@modelcontextprotocol/server-filesystem", "/tmp"] } ] }
```

`tools/list` results are exposed as `mcp__<server>__<tool>` with their JSON Schema as tool
parameters; `tools/call` returns text content blocks plus `structuredContent` (appended as JSON)
when a server provides it. `McpTools` keeps one persistent stdio connection per configured server
(initialize handshake once, incrementing JSON-RPC ids for `tools/list` and every `tools/call`),
caches the listed catalog so a 100+ tool server is not re-listed on every model step, and closes
all child processes on layer teardown. When `writ.codemode` is enabled, MCP tools are filtered out
of the provider-facing specs and stay reachable inside Code Mode (`tools.mcp__server__tool(...)`,
`searchTools`, `describeTool`, `describeNamespace`, `api`); `WRIT_CODEMODE_ALLOW` can restrict
which inner tools scripts may call.

## Code Mode (crimsonjs)

`plugins/codemode` runs scripts on **crimsonjs**, the Blood-native JavaScript subset engine in
`plugins/crimsonjs` (arena heap, bytecode VM, Promises and async/await), so Code Mode builds
without a C toolchain or vendored JS runtime. When a script calls a host binding, the VM pauses
on the pending Promise; `writ.codemode` dispatches the request against the underlying
`writ.core.Tools` registry and resumes execution, supporting async/await and multiple pending
calls. See `plugins/crimsonjs/SCOPE.md` for the supported language subset.

Provider-facing tools stay constant (`bash`, `read`, `edit`, `write`, `codemode`); `codemode`
takes `{ code, timeout_ms?, max_output_chars? }` (default 60s, 64MB heap, 32KB result cap). Inside
the sandbox:

- `tools.<name>(args)` — call any underlying tool/MCP tool, returns a Promise (subject to
  `WRIT_CODEMODE_ALLOW` when set)
- `searchTools(query, { namespace?, limit? })` — top matches with compact signatures
- `describeTool(name, { full? })` — signature + first-sentence summary + capped parameter notes
- `describeNamespace(name, { query?, limit? })` — paginated compact namespace index
- `api(...)` — compact index/search/signature lookup (TypeScript-style, generated automatically
  from JSON Schema; `$ref`/enum/union/array/object supported with depth/size caps)
- `loadAllTools()` / `ALL_TOOLS`, `store(k,v)` / `load(k)`, `text(v)`, `console.*`, `return`,
  `exit()`

The consumer side therefore controls large upstream servers (e.g. a 133-tool server): the full
catalog is cached internally, the system prompt/provider tools stay tiny, descriptions are
trimmed to one sentence + parameter notes (full description only via `describeTool(..., {full:
true})`), and schemas are discovered one tool at a time as compact signatures instead of raw
JSON Schema. No Node/fs/network/timer APIs are exposed inside crimsonjs; only script output reaches
the model. Note: inner tool calls from a script do not pass through the outer `codemode` approval
hook again; configure MCP servers/allowlists as trusted, or keep `approval`/tool restrictions in
mind.

## CLI

```sh
writ sessions     # list saved sessions
writ plugins      # table of compiled-in manifests (id/kind/version/provides/requires)
writ profile      # print the active profile JSON
writ --help
```

## Next steps

- Interactive approval for more tools and a modal prompt with full argument preview.
- Automatic background-job completion notifications and `/jobs` UI.
- Real markdown rich rendering / syntax highlighting, subagent and MCP plugins.

## License

Licensed under the **GNU Affero General Public License v3.0 or (at your option) any later
version** (`AGPL-3.0-or-later`). See [LICENSE](LICENSE).
