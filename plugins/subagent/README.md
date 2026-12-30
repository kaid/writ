# writ.subagent

One-shot focused subagent tool. Part of [writ](../../README.md).

## Subagent

`plugins/subagent` wraps `Tools` and adds `subagent {prompt}`: one fresh `Model.complete` call
with a focused system prompt, no tools, and a 12,000-char prompt cap. Other tool calls delegate
to the inner layer.
