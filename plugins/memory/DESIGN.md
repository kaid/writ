# `writ.memory` 集成设计记录

Status: accepted direction; phased implementation.

## 1. 定位与边界

`writ.memory` 是独立的 curated memory 插件，不把精选记忆混进 `writ.recall`：

- **Recall（情景/证据层）**：原始 `EVENT_MESSAGE`、全文检索、按 `path + seq` 拉原文；是 canonical evidence 视图（底层 canonical truth 仍是会话 JSONL）。
- **Memory（精选层）**：存当前仍有效的偏好、约束、决策、事实、经验。每条精选记忆必须携带可由 `Recall` 回查的证据（`session_id + path + seq + quote`）。

持久存储以 SQLite 结构化表为唯一真相（操作日志、scope、状态、版本、报告队列、水位、租约），如需要 Obsidian 视图只导出只读 Markdown，不做双向 Markdown 合并。

## 2. 两条互不污染的运行通道

### 运行时读记忆

1. **自动小预算上下文（`TurnContext` seam）**：core 增加通用、不落盘的 `TurnContext` 接口。`DefaultLoop` 每个用户回合在 `opening` 准入后查询一次，缓存到本轮结束；每次模型请求从 `SessionStore.messages()` 复制一份，把上下文消息插在本轮用户输入之前传给 `Model.stream`。
   - 绝不调用 `SessionStore.append`、不发 `UserMessage`、不进 UI transcript、不进 compaction 投影/summarizer；
   - 插在用户输入前而非修改 system prompt，保证本回合后续工具 step 顺序固定、有利于 prompt prefix cache；兼容 provider 的 user/system 消息限制；
   - 只自动注入 `active`、非 `quarantined` 的高可信 preference/constraint（小预算，默认约 2.4 KiB）。
2. **按需检索（Code Mode 只读预加载）**：`memory.search(...)` 通过 host bridge 直连 `Memory` 服务，不进 `Tools.specs()`。核实原话仍用现有 `recall.context(...)`。
   - 静态使用说明可用薄 `Prompt` wrapper；不在 `Prompt.build` 里做动态 DB 查询。
   - 不使用 `InputPolicy`/`Inbox` 注入记忆（那些会写进 JSONL 造成自我污染），不通过本机 MCP 子进程做内部调用。

### 后台自动维护

- `observe`：按每个来源文件的水位 `last_seq` 增量读取新消息（首次运行只从最近尾部窗口建水位，避免初次默认重扫全部历史；可显式 backfill）。先做确定性过滤、密钥拦截、证据原文核验，再用独立的 `Model.complete`（fresh context、无工具、非当前会话循环）产出结构化候选 JSON。
- `consolidate`：合并去重、supersede、过期衰减、冲突隔离；非简单 ADD 的变更有独立 verifier 复核，严格 JSON 解析与证据核验。
- 每次维护在 SQLite 事务中同时提交条目变更、before/after 操作日志、报告更新和水位推进；进程崩溃不会出现“记忆改了但水位没进/水位进了但记忆没落库”。
- 硬预算（批次数、模型调用数、单次最大 mutation 数、wall time）和 SQLite 单飞租约防止无人值守失控。

## 3. 自动策略（不让模型自报 confidence 单独决定）

候选处理四分类：

1. **自动应用**：用户明确偏好/纠正（有原话 user 证据）、跨来源印证的经验、精确去重合并；同 scope 明确推翻则旧条 `superseded` 新条生效（不物理删证据）。
2. **收窄后自动应用**：scope 拿不准时默认限定当前项目；仅有限定词充分时才写全局 user scope。
3. **静默丢弃**：低价值、弱证据、一次性临时指令、重复噪声，不发报告。
4. **隔离并报告**：同 scope 的两条都像用户要求但边界冲突不清、模型推断的高影响全局规则、反复维护失败等少数高价值高风险项。状态置 `quarantined`，不进自动上下文，等待人决定。

原则：**不确定不必然报告**；低价值噪声直接丢弃，报告只留给“价值高且无法安全收窄/隔离”的少量异常。报告能因后续对话出现明确答案而自动消解。

## 4. 自动维护绝不改仓库机制

插件只写自己的私有 SQLite 数据。即使某条经验更适合 lint/skill/AGENTS.md，也只存为 `structural_proposal` 报告，由人或正常编码审批流程实现；不自动编辑 `AGENTS.md`、skill、代码或 lint。

## 5. 触发与权限边界

### 自动触发

- 人可发起：自然语言引导到显式命令、`/memory run` 或 CLI `writ memory run`。
- 每日自动：长驻 TUI 内定时任务按本地每日时段触发（跳过近 20h 已成功的 scheduled run，支持进程重启）；需要 Writ 关闭时也运行可由 OS `launchd`/systemd timer 调用无头 `writ memory run --trigger scheduled`。无头维护不挂 shell/edit/write 工具。

### 可信控制面 vs 模型面

- **模型面（Code Mode 预加载）只读**：`memory.search`（以及说明文本）。不让模型自行 `apply` 或批准报告，防止“自己提议、自己批准”。
- **人的可信通道**：TUI `/memory review` 面板（一键 accept/reject/edit/snooze）和 `/memory run`，以及 CLI `writ memory review|decide|rollback|status`。走前端显式分支，以 `actor = user` 调服务，不作为普通 prompt 发给模型。

报告是持久 SQLite 队列，非终端滚屏；成功维护默认不发日报，只在没有待决报告时不显示打扰提示。

## 6. 测试红线

- `TurnContext` 消息进入 `ModelRequest.messages` 但不进入 `SessionStore`、UI 或 compaction；
- 一轮工具循环只查一次记忆；
- 插件关闭时行为与现在一致；
- provider `ToolSpec` 中没有记忆 schema；
- quarantined/superseded 不自动注入；
- 维护 run 可整体 rollback，证据仍可查；
- 并发维护只有一个拿到租约。
