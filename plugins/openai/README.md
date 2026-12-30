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
