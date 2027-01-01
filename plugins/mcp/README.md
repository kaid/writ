# writ.mcp

Stdio MCP client tools (`mcp__<server>__<tool>`). Part of [writ](../../README.md).

## MCP

`plugins/mcp` reads a stdio MCP config (`~/.writ/mcp.json` or `WRIT_MCP_CONFIG`, overridden by
`WRIT_MCP_CONFIG` env):

```json
{ "servers": [ { "name": "fs", "command": "npx", "args": ["-y", "@modelcontextprotocol/server-filesystem", "/tmp"] } ] }
```

Each server entry accepts `name`, `command`, `args`, and an optional `env` object whose
`KEY=value` entries are overlaid on the inherited environment (useful for `FIRECRAWL_API_KEY` etc.).

`tools/list` results are exposed as `mcp__<server>__<tool>` with their JSON Schema as tool
parameters; `tools/call` returns `structuredContent` JSON directly when a server provides it
(so text + structured copies are not concatenated into unparseable double JSON), otherwise its
text content blocks joined by newlines. `McpTools` keeps one persistent stdio connection per
configured server (initialize handshake once, incrementing JSON-RPC ids for `tools/list` and every
`tools/call`), caches the listed catalog so a 100+ tool server is not re-listed on every model step,
and closes all child processes on layer teardown. Per-read 3-second slices that time out are
retried until request deadlines (defaults: initialize 30s, `tools/list` 30s, `tools/call` 120s;
tunable via `McpConfig` `init_timeout_ms` / `list_timeout_ms` / `call_timeout_ms`). Failed initial
connects are retried after `retry_backoff_ms` (default 5s) instead of permanently marking the cache
ready, and broken connections are evicted from the pool after failed calls so later calls reconnect.
Config/spawn/handshake problems print one-line `writ.mcp: warning:` diagnostics to stderr. When `writ.codemode` is enabled, MCP tools are filtered out
of the provider-facing specs and stay reachable inside Code Mode (`tools.mcp__server__tool(...)`,
`searchTools`, `describeTool`, `describeNamespace`, `api`); `WRIT_CODEMODE_ALLOW` can restrict
which inner tools scripts may call.
