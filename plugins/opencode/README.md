# writ.opencode

OpenAI-compatible model provider (OpenCode Go/Zen). Part of [writ](../../README.md).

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
`models` extras and the active model. A stale or legacy catalog (missing the fetch timestamp) auto-refreshes on `choices()`, and
resolving the active model's context window probes the provider once per TTL when the cached
catalog carries no window for that model. The catalog is cached in memory and on disk at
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
| `WRIT_CONFIG` | `~/.writ/config.json` | JSON config file for model/effort/efforts/base_url/session_id/max_tokens/context_window/model_context_windows |
| `WRIT_MAX_STEPS` | `0` (unlimited) | optional per-turn tool-step safety cap; `0` = unlimited like pi/DSH, `N` stops after N model steps |
| `WRIT_MAX_TOKENS` | `16384` | max output tokens per model reply (also config file `max_tokens`); 4096 was too low for reasoning models and could return reasoning-only/empty replies |
| `WRIT_COMPACT_TOKENS` | unset (model-window policy) | explicit auto-compaction threshold override in tokens; `0` disables auto-compaction; unset computes `window - reserve` from the active provider context window |
| `WRIT_CONTEXT_WINDOW` / `WRIT_VERCEL_CONTEXT_WINDOW` | `128000` | fallback model context window used for compaction budgeting when neither `model_context_windows` nor the catalog's declared `context_window` applies to the selected model (also config file `context_window`) |
| `WRIT_COMPACT_SUMMARIZER` | `pi` | summarization execution mode: `pi` (independent summary request) or `replay`/`prefix`/`dsh` (replay the main request prefix + append instruction for KV-cache reuse) |
| `WRIT_CODEMODE_ALLOW` | empty (allow all) | comma-separated inner-call allowlist for `codemode` (`echo,mcp__server__*`); unlisted calls return a script error |
| `WRIT_PROGRAM_STATUS` | `1` | terminal activity integration: OSC 7501 program status + OSC 9;4 progress + title (`0` disables) |
| `WRIT_LANG` | `en` | UI language: `en` (default) or `zh` (Simplified Chinese); overrides profile `lang` |

Config file fields: `model`, `effort`, `base_url`, `session_id`, `max_tokens`, `context_window`,
`models`, `efforts`, `model_context_windows` (`{ "model-or-glob": tokens }` per-model compaction
window overrides; exact id wins, then the most specific glob, then `context_window`) (all
optional). Precedence is environment > config file > built-in defaults. `/model <id> [effort]`
switches the active model at runtime (provider layer holds the config in a shared mutex;
`ModelSwitch.current()` drives the header and `/model` output). `ModelSwitch` also exposes
`choices()` (unique models, each tagged with its provider), `current_provider()`, `providers()`,
`select_provider()`, `current_model()`, `select_model()`, `current_effort()`, `select_effort()` and
`efforts()` for `/provider`, `/model` and `Ctrl-T`. Provider-qualified specs such
as `/model vercel/deepseek/deepseek-v4.1-flash high` (or the `vercel-ai-gateway` alias) switch both
provider and model; a bare model id applies to the active provider. The selected provider, model
and effort are saved per session in `<session>.jsonl.state.json` whenever they change (also copied
on branch/rewind and initialized on `/new`), and restored automatically when that session is
resumed or when writ restarts into it. State files always carry `provider`, `model` and
`effort`.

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

Model catalog snapshots are stored through `writ.core.ModelCatalogCache` when the composition
provides one (`writ.store.SqliteMetadataStore` in the TUI); otherwise the provider keeps its
legacy JSON cache file (`~/.cache/writ/...-models.json`). The provider never calls SQLite
directly.
