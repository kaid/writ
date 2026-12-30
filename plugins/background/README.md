# writ.background

Detached background jobs (`bg_start`/`bg_status`/`bg_kill`) + JobBoard.
Part of [writ](../../README.md).

## Background jobs

`plugins/background` wraps `writ.core.Tools` and appends:

- `bg_start {command}` — spawn a detached shell process (own session) writing output to
  `<jobs_dir>/<id>.log`, returning the job id, pid and log path.
- `bg_status {id?}` — one job's running/exited state and log tail (4000 chars), or a list of all
  jobs.
- `bg_kill {id}` — send `SIGTERM` to the job pid.

Jobs live in memory for the current process; log files outlive it. `WRIT_JOBS_DIR` overrides the
default `~/.writ/jobs`; `WRIT_MCP_CONFIG` overrides the MCP config path. A background poller task
polls `JobBoard.poll()` every 500 ms and posts `background job <id> finished` into the transcript
automatically, even while a model turn is running. `/jobs` opens the panel (Enter kills a job);
while open, the panel refreshes its job list every ~2 s from the same poller.
