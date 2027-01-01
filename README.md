# writ

`writ` is a minimal, replaceable harness written in Blood. It borrows the service-seam shape of
DeepSeek Harness (everything is a service or plugin) and the compact context style of
[pi](https://github.com/earendil-works/pi) and [oppi](https://github.com/huggingface/oppi).

## Shameless AI-slop disclaimer

This project is, without a shred of shame, shamelessly copied and mashed together from **oppi**,
**pi**, and **DeepSeek Harness**. The first round was piled together by **pi + oppi + DeepSeek
V4.1 Flash** — in plain words, **AI slop**: the kind of code you get when you let pi and oppi feed
DeepSeek V4.1 Flash for long enough. Then it went **self-hosted**: pi built the thing that builds
writ, and now writ is busy building itself — same questionable output, now produced by the very
thing it runs, which is either a beautiful ouroboros or a very confident garbage fire. We are not
proud of how much of this was "written" by a model that will never have to maintain it; we are only
slightly less sure how to feel about the part that maintains itself. If AI slop offends your
engineering sensibilities, please avoid using it; consider yourself warned (and honestly, so are
we).

```
core/                 writ.core     seams + minimal defaults + manifest host + profile contract
plugins/store/        writ.store    SQLite metadata/cache backend (model catalogs, session index, prefs)
plugins/openai/       writ.openai   shared OpenAI-compatible provider engine (requests, SSE, errors, model cache)
plugins/opencode/     writ.opencode OpenAI-compatible model provider (OpenCode Go/Zen)
plugins/vercel/       writ.vercel   Vercel AI Gateway model provider (AI_GATEWAY_API_KEY)
plugins/attachment/   writ.attachment content-addressed image attachment store (writ.core.Attachments)
plugins/tools/        writ.tools    bash, read, edit, write, read_image tools
plugins/session/      writ.session  append-only JSONL event log + pure projection + --resume + session control
plugins/background/   writ.background background job registry (writ.core.Jobs) + job_output/job_list/job_kill tools
plugins/subagent/     writ.subagent one-shot focused subagent tool
plugins/mcp/          writ.mcp      stdio MCP client tools (mcp__<server>__<tool>)
plugins/codemode/     writ.codemode Code Mode (crimsonjs sandbox) + lazy tool/MCP catalog
plugins/recall/       writ.recall  Blood mcut/lexf + cross-session FTS5 recall engine
plugins/memory/       writ.memory  Autonomous evidence-backed curated memory + human reports
plugins/crimsonjs/    crimsonjs      Blood-native JavaScript subset engine (arena heap + bytecode VM)
tui/                  writ.tui      terminal frontend plugin (entry: writ.tui.main)
```

## Architecture

Everything that can vary is a Blood **service**; a replaceable **layer** implements it. The TUI
composition picks the layers with `provide { ... }` and the loop only asks for the seams.

| Seam | Default / current layer | Purpose |
|---|---|---|
| `writ.core.Model` + `ModelSwitch` | `EchoModel` (offline), `writ.opencode.OpenCodeModel`, `writ.vercel.VercelModel`, `writ.openai.MultiOpenAiModel` (composite over provider routes) | complete/stream and switch provider/model at runtime; reports declared input modalities (text/image) per model |
| `writ.core.Tools` | `NoTools`, `writ.tools.BuiltinTools`, `writ.tools.ImageReadTools`, `writ.mcp.McpTools`, `writ.codemode.CodeModeTools` | expose tool specs and execute tool calls (images via `read_image` when an attachment store is mounted) |
| `writ.core.Attachments` | `NoAttachments`, `writ.attachment.LocalAttachments` | content-addressed image store referenced by messages and tool results |
| `writ.core.Prompt` | `MinimalPrompt` | build the compact oppi/pi-style system prompt |
| `writ.core.SessionStore` | `MemorySession`, `writ.session.FileSession` | append-only event log (truth) + pure projection to model messages |
| `writ.core.SessionMetadata` / `ModelCatalogCache` | `writ.core.NoMetadataStore` (JSON fallback), `writ.store.SqliteMetadataStore` | rebuildable metadata/cache seams: session index/prefs and provider model catalogs (JSONL remains canonical) |
| `writ.core.AgentLoop` | `DefaultLoop` | prompt -> model -> tools -> model until done (unlimited steps by default, optional `WRIT_MAX_STEPS` cap), with retries, events/cancellation, token estimate and compaction |
| `writ.core.SessionControl` | `writ.session.FileSession` | list/resume/new sessions for `/sessions`, `/resume`, `/new` and CLI |

TUI startup activates **every** provider whose credential is reachable (OpenCode, Vercel AI
Gateway) and composes them into one `writ.openai.MultiOpenAiModel`, so `/model` can switch
providers at runtime; with no credentials it falls back to `EchoModel` and still runs offline.
`profile.model` can force a single route with `opencode`, `vercel` (alias `vercel-ai-gateway`) or
`echo`; the default `auto` activates all credential-backed routes.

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
| `plugins/attachment/` | `writ.attachment` | `storage` | `attachments.local` | `writ.core` |
| `plugins/tools/` | `writ.tools` | `tools` | `tools.builtin` | `writ.core` |
| `plugins/mcp/` | `writ.mcp` | `tools` | `tools.mcp` | `writ.core` |
| `plugins/codemode/` | `writ.codemode` | `tools` | `tools.codemode` | `writ.core` |
| `tui/` | `writ.tui` | `frontend` | `frontend.tui` | `writ.core`, `writ.attachment`, `writ.opencode`, `writ.vercel`, `writ.tools`, `writ.codemode` |

`writ.core.Manifest.parse`, `Manifest.validate` and `writ.core.PluginHost` implement the format in
`core/manifest.blood`. `plugins/openai/` is a shared library package (`writ.openai`), not a
separate plugin manifest. See [core/README.md](core/README.md) for the host and profile contract.

## Where things are documented

| Doc | Covers |
|---|---|
| [core/README.md](core/README.md) | seams, manifest host, composition profile, compaction budgets, prompt, run/test |
| [plugins/openai/README.md](plugins/openai/README.md) | shared OpenAI engine and multi-provider activation |
| [plugins/opencode/README.md](plugins/opencode/README.md) | OpenCode provider, credentials, env/config table, effort levels |
| [plugins/vercel/README.md](plugins/vercel/README.md) | Vercel AI Gateway provider |
| [plugins/attachment/README.md](plugins/attachment/README.md) | image attachment store, limits, Kitty PNG conversion |
| [plugins/tools/README.md](plugins/tools/README.md) | `bash`, `read`, `read_image`, `edit`, `write` |
| [plugins/session/README.md](plugins/session/README.md) | append-only event log, projection, resume, branching |
| [plugins/background/README.md](plugins/background/README.md) | job registry, `job_output`/`job_list`/`job_kill`, `/jobs`, job metadata |
| [plugins/subagent/README.md](plugins/subagent/README.md) | `subagent` tool |
| [plugins/mcp/README.md](plugins/mcp/README.md) | MCP config and `mcp__<server>__<tool>` tools |
| [plugins/codemode/README.md](plugins/codemode/README.md) | Code Mode sandbox and crimsonjs bindings |
| [plugins/crimsonjs/SCOPE.md](plugins/crimsonjs/SCOPE.md) | supported crimsonjs language subset |
| [tui/README.md](tui/README.md) | TUI keymap, panels, streaming, rendering, activity, i18n, headless frontends (`run`/`record`/`describe`/`serve`) |

## Quick start

```sh
blood check                 # whole workspace
blood test                  # core, model provider, tools and TUI tests (headless tui.TestApp)
blood lint
blood build writ.tui.main -o ./writ
./writ                      # interactive TUI (needs a real terminal)
```

## CLI

```sh
writ sessions     # list saved sessions with message counts
writ recall "数据库迁移"   # full-text search saved history (JSON; includes compacted-away text)
writ recall --project "MCP 配置"  # prefer sessions from the current workspace (project scope)
scripts/install-mcut-model.sh sm  # optional Blood mcut zh model (without it recall uses fallback)
writ memory run                    # run autonomous curated-memory maintenance (JSON)
writ memory review                 # list pending high-uncertainty memory reports
writ plugins      # table of compiled-in manifests (id/kind/version/provides/requires)
writ profile      # print the active profile JSON
writ -r           # open searchable session picker (alias: --resume)
writ -r <id>      # resume a named session directly
writ --help
```

Headless machine surface (for an external orchestrator/middleware; details in
[tui/README.md](tui/README.md#headless-frontends-the-machine-surface)):

```sh
writ run --prompt "..." --cwd ./worktree --json   # one headless turn: ndjson events + run record + exit code
writ describe                                     # capability card (JSON): models, tools, capabilities, host
writ record <session-id>                          # rebuild the run record from a session log
writ serve --stdio                                # newline-delimited JSON control plane (submit/steer/cancel/approve/inbox)
writ skill show | setup                           # the skill that teaches other agents to drive writ
```

When writ runs inside a host terminal (a Rex block via `REX_BLOCK`/`REX_SERVER`, a Herdr pane via
`HERDR_ENV=1`) the prompt carries one line naming that host and the CLI that reaches peers
(`tui/host.blood`: `HostPromptFrom`); `writ describe` reports the detected host too.

`writ run` exit codes: 0 ok, 2 approval denied, 3 model failure, 4 cancelled, 5 step limit,
6 usage, 7 internal. Nothing in writ schedules, leases or verifies work — that belongs to the
middleware.

## License

Licensed under the **GNU Affero General Public License v3.0 or (at your option) any later
version** (`AGPL-3.0-or-later`). See [LICENSE](LICENSE).
