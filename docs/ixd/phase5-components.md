# Phase 5 — 组件库（本次新增/改造）

## 5.0 设计令牌（名称；取值见 Phase 6）
```
颜色  --color-bg-window --color-bg-rail --color-bg-sidebar --color-bg-content
      --color-bg-elevated(菜单/对话框) --color-surface-hover --color-surface-pressed
      --color-border-hairline --color-border-strong --color-divider
      --color-text-primary --color-text-secondary --color-text-disabled --color-text-on-primary
      --color-state-busy --color-state-open --color-state-idle
      --color-warning-fg --color-danger-bg --color-danger-bg-hover --color-danger-border --color-danger-fg
      --color-danger-solid --color-danger-solid-hover --color-danger-solid-fg
      --color-accent-focus --color-accent-focus-soft --color-overlay
尺寸  --size-row-h --size-time-col --size-bar-h --size-menu-min-w --size-dot --size-checkbox
      --size-icon-menu --size-btn-h --size-btn-gap
间距  --space-1(4) --space-2(8) --space-3(12) --space-4(16) --space-6(24)
圆角  --radius-control(6) --radius-raised(8) --radius-dialog(10)
动效  --motion-duration-fast(120ms) --motion-duration-base(200ms) --motion-duration-slow(420ms)
      --motion-easing-standard --motion-easing-decelerate
```

## 5.1 状态点 StatusDot（新增）
| 属性 | 值 |
|---|---|
| 尺寸 | `--size-dot`(12px，随字号倍数放大) |
| 变体 | `busy`(实心 + 呼吸) / `open`(实心) / `idle`(**空心圈**)；三色取值见 `phase6-visual.md` §6.8（A/B/C 可切） |
| 无障碍 | 点旁必须带短词（`运行中/已打开/未打开`），**不靠颜色单独承载信息** |
| 动效 | busy：透明度 0.6↔1，1.2s 循环；变体切换 200ms 过渡 |

## 5.2 复选框 RowCheckbox（新增）
| 属性 | 值 |
|---|---|
| 尺寸 | 16px 方框，点击热区 ≥28×28 |
| 出现 | 行 hover / 焦点行淡入；已有任何勾选时全部行常驻 |
| 状态 | unchecked · checked · mixed(区间选择预览时不用) · disabled |
| 反馈 | 勾选 120ms 内出现对勾；行背景同时变 `--color-surface-hover` |

## 5.3 会话行 SessionRow（改造）
状态：`normal / hover / current(当前打开) / checked / busy / disabled(文件不存在) / removing`
布局：`[checkbox 20][dot 12][标题 flex][time --size-time-col]`，行高 `--size-row-h`
键盘：焦点行 `--color-accent-focus` 1px 内描边。

## 5.4 上下文菜单 ContextMenu（改造）
| 子件 | 规范 |
|---|---|
| 容器 | `--color-bg-elevated` + `--color-border-strong` 1px + `--radius-dialog`，投影：无（深色下用边框 + 提升层级） |
| 标题区 | 目标对象名（会话标题/项目名），`--color-text-secondary`，可截断 |
| 菜单项 | 高 `--size-btn-h`，三列：图标 `--size-icon-menu`(16) + 文案 + 快捷键标签 |
| 分隔线 | 1px `--color-divider`，上下各 `--space-1` |
| 危险项 | 文案 `--color-danger-fg`，hover 背景 `--color-danger-bg` |
| 禁用项 | `--color-text-disabled`，无 hover，tips 说明原因 |
| 快捷键标签 | `--color-text-disabled`，右对齐，长语言时可隐藏 |

## 5.5 按钮 Button（补齐语义）
| 变体 | 用途 | 视觉 |
|---|---|---|
| `primary` | 非破坏性主操作（现有 send） | 浅色实心 |
| `danger-solid` | 确认破坏性操作（M02 的「挪到回收」） | `--color-danger-solid` 实心 |
| `danger-outline` | 发起破坏性操作但不立即执行（F01 的「删除」）；**也用于 M03 的「停止这一轮」**（会打断工作但不破坏数据） | 红描边 + 红字 |
| `secondary` | 可选路径（「只停止」「撤销」） | 现有 default |
| `ghost` | 取消类（「取消」「取消选择」「⌫」） | 无边框透明 |
所有按钮：hover/pressed/focused/disabled 四态必备；最小点击区 28×28；同排按钮间距 `--size-btn-gap`(10)。

## 5.6 状态 chip StatusChip（新增，用于 M02 名单）
`--color-bg-elevated` 底 + 12px 文字 + 对应状态点色的小圆；不可点击。

## 5.7 选择条 SelectionBar（改造）
高 `--size-bar-h`(34)，横向：计数 → 删除(danger-outline) → 停止(secondary) → 取消选择(ghost)。
计数用 tabular-nums。

## 5.8 撤销条 UndoBar（新增）
浮在会话流底部（不推动内容）；左图标 + 文案，右「撤销」secondary + 「⌫」ghost；底部 2px 倒计时进度线。
错误态：图标与文案转 `--color-danger-fg`，去掉撤销按钮。

## 5.9 确认对话框 Dialog（改造 `dlg_confirm`）
标题(1 行) → 名单区(flex，行 = dot + 标题 + chip) → 说明(1 行) → 按钮排(右对齐，最多 3 个)。
初始焦点在**安全按钮**（取消）。所有按钮由 `dlg_fit` 按窗口实际尺寸排位（不得溢出）。
两个变体：**M02**（三按钮，`Enter` 不映射危险动作）/ **M03**（两按钮，`Enter` = 停止）。
