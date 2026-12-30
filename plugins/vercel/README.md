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
(comma-separated extras) plus config `models`, `context_window` and `efforts` (the same
per-model effort-capability map described in
[plugins/opencode/README.md](../opencode/README.md#reasoning-effort-levels-and-model-profiles)).
The model
catalog is cached at `~/.cache/writ/vercel-models.json` (`WRIT_VERCEL_MODELS_CACHE` /
`WRIT_MODELS_CACHE`), with the same 5-minute memory/disk cache behavior as OpenCode. If `/models`
discovery fails, it falls back to built-in DeepSeek/GLM choices. Use `WRIT_VERCEL_*` to avoid
sharing OpenCode's `WRIT_MODEL_BASE_URL`/`WRIT_MODELS` overrides when both providers are
configured.
