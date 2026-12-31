This is a Blood workspace (`workspace.blood` + `package.blood` per member).
Run `blood guide` for syntax/laws, `blood guide std` for typed stdlib signatures, and `blood guide list` for all topics.
Run `blood check` and `blood test` after edits (both auto-sync disk).

Members: `core` (writ.core), `plugins/store` (writ.store), `plugins/openai` (writ.openai),
`plugins/opencode` (writ.opencode), `plugins/attachment` (writ.attachment),
`plugins/tools` (writ.tools), `plugins/session` (writ.session),
`plugins/background` (writ.background), `plugins/subagent` (writ.subagent),
`plugins/mcp` (writ.mcp), and `tui` (writ.tui). Everything replaceable is a Blood service with a default layer; plugins are
trusted Blood source projects with a `writ.plugin.json` manifest. `README.md` is the overview;
details live next to the code: `core/README.md` (seams, manifest host, profile, compaction, run
commands), `plugins/*/README.md` (each plugin, incl. provider env vars) and `tui/README.md`
(interaction, keymap, rendering).
