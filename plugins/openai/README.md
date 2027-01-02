# writ.openai

Shared OpenAI-compatible provider engine (requests, SSE, errors, model cache) and the
multi-provider composite layer. Part of [writ](../../README.md).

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
  in session history and the TUI thinking block); messages with no provider stamp are never
  replayed.

## Images and model capabilities

- **Message encoding**: a message with `images` becomes an OpenAI content-part array
  (`{"type":"text"}`, then one `{"type":"image_url","image_url":{"url":"data:<mime>;base64,…"}}`
  per stored image); text-only messages keep the plain string form, and an assistant message with
  only tool calls omits `content`. `writ.openai.resolve_request_images(messages, model, allow)`
  asks `writ.core.Attachments` for the bytes (data URL) or produces the placeholder text.
- **Tool results with images**: chat-completions `role:"tool"` is text-only, so those images are
  sent as one follow-up `role:"user"` message (`Attached image(s) from tool result:` + image
  parts) after the run of tool messages, as pi does. Images that are omitted from a tool result
  are noted inside its text.
- **Text-only routes**: when the active model declared modalities without `"image"`, images are
  replaced by `[image omitted: model <id> does not accept images; attachment <digest>]`, so a
  session keeps working after `/model` switches to a text-only model.
- **Canonical model capabilities**: every provider catalog entry is normalized at the adapter
  boundary into `writ.core.ModelCapabilities` (`context_window`, `output_limit`,
  `input_modalities`, `reasoning`, `reasoning_efforts`). `writ.openai.normalize_api_capabilities`
  folds MIME modalities (`image/png` -> `image`), reads Vercel-style `context_window` /
  `modalities.input`, OpenCode/OpenRouter `limit.context` / `limit.output`, and OpenCode
  `capabilities.reasoning.supported` / `effort` values. `ModelChoice.capabilities` carries the
  canonical record, persists through the disk catalog, and `ModelSwitch.input_modalities()` /
  `resolve_model()` report resolved values from it. An empty modality list means the provider did
  not declare modalities: requests are attempted rather than refused.

## Model catalog caching and reference specs (models.dev)

- **Where caches live**: the provider's `/models` catalog lives in `ModelCatalogCache`
  (SQLite `model_cache` via `writ.store.SqliteMetadataStore`, JSON file fallback only when no
  metadata backend is provided). Reference capability specs from models.dev live in a separate
  `ModelMetadataCache` (SQLite `model_spec_cache`) so third-party data never overwrites the
  provider's own catalog entries. Neither touches the JSONL session log.
- **Cache-first reads**: `ModelSwitch.choices()` returns memory/disk cache immediately when any
  cached catalog exists (stale-while-revalidate, never blocking `/model` on TTL expiry); only a
  cold start with no cached catalog fetches synchronously. `ModelSwitch.refresh_choices()` is the
  explicit HTTP revalidation: it fetches `/models` and refreshes stale (>24h) models.dev specs.
  The TUI `/model` panel renders `choices()` first, then revalidates in the background via
  `refresh_choices()`, keeping the user's filter/cursor when the refreshed list arrives.
- **models.dev reference specs** (`catalog.blood`): parsed from `api.json` **provider-scoped**
  entries (`models_dev_provider_id` normalizes `vercel-ai-gateway` -> `vercel`), never cross-provider
  canonical guesses, into the same canonical `ModelCapabilities`. They are an adapter-internal
  reference fallback, not a separate authority: one unified resolver
  (`writ.openai.resolve_capabilities`) applies explicit config rules > provider `/models`
  declarations > models.dev reference > route fallback / family heuristic per field, and every
  `ModelSwitch` / selection / exact-model API consumes that single resolved record. `reasoning_efforts` are only taken from explicit `reasoning_options` of
  `type: "effort"` (`"none"` -> `"off"`); `toggle` / `budget_tokens`-only entries keep the family
  effort fallback, and `reasoning: false` models resolve to no selectable efforts (requests omit
  `reasoning_effort`). `ModelSwitch.resolve_model` / `context_window()` / `input_modalities()`
  read cached specs only and never block on models.dev network I/O.
