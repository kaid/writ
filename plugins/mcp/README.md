# writ.mcp

Stdio MCP client tools (`mcp__<server>__<tool>`). Part of [writ](../../README.md).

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
