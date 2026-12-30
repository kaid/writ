This is a Blood workspace (`workspace.blood` + `package.blood` per member).
Run `blood guide` for syntax/laws, `blood guide std` for typed stdlib signatures, and `blood guide list` for all topics.
Run `blood check` and `blood test` after edits (both auto-sync disk).

Members: `core` (writ.core), `plugins/opencode` (writ.opencode), `plugins/tools` (writ.tools),
`plugins/session` (writ.session), `plugins/background` (writ.background),
`plugins/subagent` (writ.subagent), `plugins/mcp` (writ.mcp), and `tui` (writ.tui). Everything replaceable is a Blood service with a default layer; plugins are
trusted Blood source projects with a `writ.plugin.json` manifest. See `README.md` for the seams,
manifest format, model provider env vars and run commands.
