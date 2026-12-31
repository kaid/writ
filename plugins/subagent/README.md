# writ.subagent

One-shot focused subagent tool. Part of [writ](../../README.md).

## Subagent

`plugins/subagent` wraps `Tools` and adds `subagent {prompt, run_in_background?}`: one fresh
`Model.complete` call with a focused system prompt, no tools, and a 12,000-char prompt cap. Other
tool calls delegate to the inner layer. With a job registry and a job runner composed
(`writ.background`), `run_in_background: true` queues the delegation as a `subagent` job
(`process` durability) and returns `started background job subagent-<n>` at once; the host runner
runs the same foreground call and settles the job with the reply as its once-only `result`.
