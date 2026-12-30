# writ.tools

Built-in coding tools (`bash`, `read`, `edit`, `write`). Part of [writ](../../README.md).

## Built-in tools

`plugins/tools` implements the oppi/pi tool set over `writ.core.Tools`:

- `bash` — fresh shell in the working directory, default 300 s timeout (`timeout` seconds, capped
  at 24 h), combined stdout/stderr, head+tail clip at 12,000 chars, exit/timeout notes. Output is
  captured through a file, and timeouts abort only the foreground shell (not its process group),
  so background jobs started with `nohup CMD > log 2>&1 &` survive both normal return and
  timeout (OPPI-style). When output exceeds 12,000 chars the complete output is saved to
  `/tmp/writ-output/bash-<ns>.log` and the inline marker names the file plus `grep -n` /
  `sed -n 'START,ENDp'` hints. Common argument aliases are accepted (`cmd` for bash,
  `file_path`/`filePath`/`filename`/`file`/`absolute_path` for path, `old_string`/`new_string`/
  `old`/`new` for edit fields, `contents`/`text`/`data` for write content); missing required
  arguments report the parameter name and expected signature.
- `read` — UTF-8 text, 1-based `offset` and `limit` (default 2000 lines), clipped output (no image support; the prompt says text file).
- `edit` — exact `oldText` → `newText` replacements; each `oldText` must match exactly once;
  the result includes `- old` / `+ new` diff lines.
- `write` — create or overwrite a file.

Each tool carries a JSON Schema in `ToolSpec.parameters`, which the OpenCode provider forwards as
the OpenAI tool definition. Relative paths resolve against the working directory captured at
composition.
