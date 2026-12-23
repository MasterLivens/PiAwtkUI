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

| 状态 | 发送按钮 | Enter | 排队提示条 | 快捷键 |
| --- | --- | --- | --- | --- |
| 空闲（未运行） | `Send / 发送` | 正常开始本轮 | 隐藏 | — |
| 运行中（streaming） | `Send / 发送`（行为为 followUp 排队） | follow-up 排队（原行为） | 显示首行 + 可点击 `↑` 图标 | `Alt+Q` 撤销排队并编辑；`Alt+I` 插队 |

- 运行中不再有独立的「排队 / 插队」按钮：底栏只保留 `[Stop] [Send]`，发送按钮文案不再切换。
- 排队提示条：字号 12→14，文本 `Queued: <首行> · Alt+Q withdraw · Alt+I steer`
  （中文 `已排队：<首行> · Alt+Q 撤销排队 · Alt+I 插队`），文字末尾紧跟一个 26×22 的 `↑` 可点击图标按钮（`btn_queue_steer`）。
- 点击图标或按 `Alt+I`：把当前排队消息改为插队——先 `clear_queue`，成功后把快照按
  `type=prompt, streamingBehavior=steer` 重发；提示条切到 `Steering（t_steer）` 状态并隐藏图标，
  `Alt+Q` 仍可撤回重新编辑（`clear_queue` 同时清 steering/followUp）。
- 普通回车/发送仍为 `followUp` 排队；`Alt+Q` 撤回后恢复原输入文字和附件。

## 3. 视觉（沿用 Linear token）

- 排队图标：`qsteer` 样式——Linear 单一强调色 `#5E6AD2` 描边/深色底
  （normal `#232744` / over `#2C3560` / pressed `#3A457A`，text `#C3CCFF`），圆角 4，26×22；
- 排队提示文字 `t_queued` 蓝色、字号 14；插队提示文字 `t_steer` 淡紫 `#C3CCFF`、字号 14，图标隐藏；
- 提示条宽度按文字实际宽度测量，图标紧跟文字；长文本时标签省略号截断并把图标固定在剩余区域内。

## 4. 边界情况

- 输入为空（无文字无附件）：排队不发送；
- pi 未运行：沿用现有“pi is not running; cannot send”；
- 扩展命令（如 /pick）：仍走 prompt 命令，由扩展当场处理（disposition=handled，不挂排队条）；
- 连续发送多条：沿用现有单条撤回快照语义（新发一条覆盖旧撤回机会）；
- 排队/插队同时存在：`clear_queue` 同时清空，撤回恢复原输入文字和附件；
- 中文输入法：沿用输入后 20ms 延迟发送，保证附件 + 文字不被拆开。

## 5. 验收

- running 时排队提示条显示首行 + `↑` 图标；空闲时隐藏；
- 点击图标或按 `Alt+I` 发送 `clear_queue` 后 `streamingBehavior=steer`，提示条切到“已插队”并隐藏图标；
- 普通发送仍为 `followUp` 排队；`Alt+Q` 可撤回插队消息并恢复文字/附件；
- 原有单元/UI 自动化通过。
