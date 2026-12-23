# 运行中消息「插队」（Steer）交互设计

## 1. 背景与目标

现有行为：agent 正在跑一轮时，输入并发送的消息会通过 `prompt + streamingBehavior=followUp`
排到 follow-up 队列，等当前轮彻底结束后才执行；输入框上方有「已排队 + Alt+Q 撤回重新编辑」提示。

缺少：在 agent 正在执行长任务/多次工具调用时，把一条新指令**插队**到当前轮的下一步——pi 的
`steer` 语义：等当前 assistant 这一小步的工具调用执行完、下一次 LLM 调用之前就插入，不必等整轮结束。

目标：
- 不破坏现有「回车/发送 = 排队」习惯，排队与撤回逻辑保留；
- 给运行中的用户一个明确的「插队」入口，一眼区分「插队」和「排队」；
- 插队消息同样支持 Alt+Q 撤回重新编辑（复用现有 clear_queue 机制，同时清 steering/followUp）；
- 空闲时不显示无意义的插队操作。

## 2. 交互与状态

| 状态 | 发送按钮 | 插队按钮 | Enter | Ctrl+Enter |
| --- | --- | --- | --- | --- |
| 空闲（未运行） | `Send / 发送` | 隐藏 | 正常开始本轮 | 同正常发送（pi 空闲时忽略 streamingBehavior） |
| 运行中（streaming） | `Queue / 排队` | 显示 `Steer / 插队`，位于 Stop 和 Queue 之间 | follow-up 排队（原行为） | steer 插队 |

- 点击「插队」：用当前输入框文字 + 附件构造同一条消息，发送
  `type=prompt, streamingBehavior=steer`；
- pi 返回 `disposition=queued`：聊天区提示「已插队：下一步模型调用前立即插入」，
  输入框上方提示条显示 `已插队：<首行> · Alt+Q 撤回重新编辑`（使用独立强调色 `t_steer`）；
- `queue_update` 包含 `steering` 和 `followUp` 两个数组，现有撤回判断同时检查两边；
- 消息真正开始执行（`message_start role=user`）或 agent 结束时清除提示条；
- 空闲时按 Ctrl+Enter 等同普通发送。

## 3. 视觉（沿用 Linear token）

- 插队按钮：`steer` 样式——Linear 单一强调色 `#5E6AD2` 描边/深色底
  （normal `#232744` / over `#2C3560` / pressed `#3A457A`，text `#DCE0FF`），圆角 8，高 38；
- 位置：composer 底部操作排 `[Stop] [Steer] [Queue/Send]`，Steer 仅运行中显示；
- 排队提示文字保持蓝色 `t_queued`；插队提示文字用淡紫 `t_steer`（`#C3CCFF`）；
- 窄屏/大缩放时沿用现有两排重排逻辑：计算可用宽度时把 Steer 按钮宽度算进去，放不下自动拆排。

## 4. 边界情况

- 输入为空（无文字无附件）：插队/排队点击不发送；
- pi 未运行：沿用现有“pi is not running; cannot send”；
- 扩展命令（如 /pick）：仍走 prompt 命令，由扩展当场处理（disposition=handled，不挂排队条）；
- 连续发送多条：沿用现有单条撤回快照语义（新发一条覆盖旧撤回机会）；
- 排队/插队同时存在：`clear_queue` 同时清空，撤回恢复原输入文字和附件；
- 中文输入法：沿用输入后 20ms 延迟发送，保证附件 + 文字不被拆开。

## 5. 验收

- running 时能看到并点击「插队」按钮；空闲时隐藏；
- 点击「插队」发送 `streamingBehavior=steer`，提示条与系统消息显示“已插队”；
- 普通发送仍为 `followUp` 排队；Alt+Q 可撤回插队消息并恢复文字/附件；
- 原有单元/UI 自动化通过。
