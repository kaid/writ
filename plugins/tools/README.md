# writ.tools

Built-in coding tools (`bash`, `read`, `read_image`, `edit`, `write`). Part of [writ](../../README.md).

## Built-in tools

`plugins/tools` implements the oppi/pi tool set over `writ.core.Tools`:

- `bash` — fresh shell in the working directory, default 300 s timeout (`timeout` seconds, capped
  at 24 h), combined stdout/stderr, head+tail clip at 12,000 chars, exit/timeout notes. Output is
  captured through a file (`/tmp/writ-output/.writ-bash-<ns>.log`); above 4 MiB the tool reads a
  bounded head/tail preview instead of loading the file, and long output is copied to
  `/tmp/writ-output/bash-<ns>.log` with `grep -n` / `sed -n 'START,ENDp'` hints.
  **With `writ.core.Jobs` composed** (the `writ.background` plugin) every call is a job: the
  schema advertises `run_in_background: true` (returns the job id at once, no timeout), a
  foreground command that outlives its timeout is *promoted* to the background job instead of
  being killed (same id, `job_output` collects it), and the shell wrapper writes the exit code to
  `<capture>.exit` with an `EXIT` trap so a detached job settles after the tool returned. Without
  a job registry the tool is foreground-only and a timeout aborts the foreground shell (not its
  process group), so `nohup CMD > log 2>&1 &` jobs survive. Common argument aliases are accepted
  (`cmd` for bash, `file_path`/`filePath`/`filename`/`file`/`absolute_path` for path,
  `old_string`/`new_string`/`old`/`new` for edit fields, `contents`/`text`/`data` for write
  content); missing required arguments report the parameter name and expected signature.
- `read` — UTF-8 text, 1-based `offset` and `limit` (default 2000 lines), clipped output. Text
  only: when the bytes turn out to be an image, the error names the format and size and points at
  `read_image`.
- `read_image` — registered by the `ImageReadTools` wrapper above `BuiltinTools`, only in
  compositions that mount an attachment store (DSH-style split, so `BuiltinTools` needs neither
  the attachment nor the model seam). It reads a PNG/JPEG/GIF/WebP file, stores it through
  `writ.core.Attachments`, and returns a text envelope (`<path>…</path>`, `<type>image</type>`,
  media type, pixel size, byte count) plus the `ImageRef` on `ToolResult.images`. A route whose
  model declares text-only input is refused **before** anything is stored
  (`does not declare image input; switch to an image-capable model`), and the tool description
  tells the model not to install image libraries or build thumbnails itself.
- `edit` — exact `oldText` → `newText` replacements; each `oldText` must match exactly once;
  the result includes `- old` / `+ new` diff lines.
- `write` — create or overwrite a file.

Each tool carries a JSON Schema in `ToolSpec.parameters`, which the OpenCode provider forwards as
the OpenAI tool definition. Relative paths resolve against the working directory captured at
composition.
