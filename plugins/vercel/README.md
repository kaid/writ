# writ.vercel

Vercel AI Gateway model provider. Part of [writ](../../README.md).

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
(comma-separated extras) plus config `models`, `context_window`, `efforts` and
`model_context_windows` (`{ "model-or-glob": tokens }` per-model compaction-window overrides,
same matching rules as efforts).
The `/models` catalog's declared `context_window` (e.g. 1,048,576 for
`deepseek/deepseek-v4.1-flash`) is cached and used for the selected model's compaction budget,
ahead of the `context_window` fallback and behind explicit `model_context_windows` rules. The
model catalog is cached at `~/.cache/writ/vercel-models.json` (`WRIT_VERCEL_MODELS_CACHE` /
`WRIT_MODELS_CACHE`), with the same 5-minute memory/disk cache behavior as OpenCode: a stale or
legacy cache (missing the timestamp) auto-refreshes on `choices()`, and resolving the active
model's window probes the provider once per TTL when the cached catalog has no window for that
model, so a newly published 1M window takes effect on the next run without opening `/model`. If `/models`
discovery fails, it falls back to built-in DeepSeek/GLM choices. Use `WRIT_VERCEL_*` to avoid
sharing OpenCode's `WRIT_MODEL_BASE_URL`/`WRIT_MODELS` overrides when both providers are
configured.

Model catalog snapshots are stored through `writ.core.ModelCatalogCache` when the composition
provides one (`writ.store.SqliteMetadataStore` in the TUI); otherwise the provider keeps its
legacy JSON cache file (`~/.cache/writ/...-models.json`). The provider never calls SQLite
directly.
