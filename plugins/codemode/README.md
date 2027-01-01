# writ.codemode

Code Mode (crimsonjs sandbox) + lazy tool/MCP catalog. Part of [writ](../../README.md).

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
- `recall.search({ query, limit?, scope?, session_id?, exclude_current?, include_tools=false? })` and
  `recall.context({ session_id?, path, seq, before?, after?, max_chars? })` — preloaded, read-only
  cross-session / pre-compaction history recall. Calls go straight to the core `Recall` service
  rather than `Tools.call`, so they never appear as provider `ToolSpec`s or spawn a local MCP
  process. `WRIT_RECALL=0` disables this bridge; a non-empty `WRIT_CODEMODE_ALLOW` must include
  `recall` for it to run.
- `memory.search({ query, scope?, cwd?, kind?, limit? })` — preloaded **read-only** curated-memory
  search backed directly by the `Memory` service (`writ.memory` plugin). Like `recall`, it is
  absent from provider `ToolSpec`s. Maintenance and report decisions are deliberately not
  model-callable; those go through human-facing TUI/CLI controls. Set a non-empty
  `WRIT_CODEMODE_ALLOW` entry `memory` when an allowlist is active. `scope: "project"` automatically receives the host `cwd` supplied in
  `CodeModeConfig.cwd`. The prompt and tool description instruct models to use recall when users
  refer to prior decisions/discussions or after compaction: try a few wording variants, use project
  scope first and `scope: "all"` as fallback, verify hits with `recall.context`, cite session/seq,
  and treat results as historical evidence rather than current truth.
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
