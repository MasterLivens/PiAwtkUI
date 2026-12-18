# Phase 6 — 视觉规格（取值 + 与 AWTK 样式映射）

现有深色主题为唯一主题（本应用无浅色模式）。**不引入新的品牌色**，只补语义色。
取值与 `res/assets/default/raw/styles/default.xml` 对齐，新增项给出建议值与要落到哪条样式。

## 6.1 颜色
| 令牌 | 取值 | 用在哪 | AWTK 样式映射 |
|---|---|---|---|
| `--color-bg-window` | `#181818` | 窗口底 | `window.default` |
| `--color-bg-rail` | `#2A2A2A` | 左竖栏 | `view.rail` |
| `--color-bg-sidebar` | `#212121` | 侧栏 | `view.sidebar` |
| `--color-bg-content` | `#181818` | 会话流 | `view.content` |
| `--color-bg-elevated` | `#242424` | 对话框 | `dialog.default` |
| `--color-bg-menu` | `#2A2A2A` | 右键菜单（比对话框略亮，浮起感） | 新 `dialog.menu` |
| `--color-surface-hover` | `#333333` | 行/项 hover | `button.side.over` |
| `--color-surface-pressed` | `#3C3C3C` | pressed | `button.side.pressed` |
| `--color-border-hairline` | `#3C3C3C` | 分隔线、对话框边 | `view.hairline` / `dialog.default` |
| `--color-border-strong` | `#4A4A4A` | 控件描边 | `button.default` |
| `--color-text-primary` | `#D8D8D8` | 正文 | `label.default` |
| `--color-text-secondary` | `#9A9A9A` | 说明、时间、菜单标题 | `label.foot` 提亮一档 |
| `--color-text-disabled` | `#666666` | 禁用 | `button.disable` |
| `--color-text-on-primary` | `#141414` | 浅色主按钮上 | `style.send` |
| `--color-state-busy` | `#5FB27A`（方案 B，待定）/ 现状 `#D08A3E` | **新增** 状态点·运行中 | 新 `view.dot_busy` |
| `--color-state-open` | `#D9A05B`（方案 B，待定）/ 现状 `#5A93C8` | **新增** 状态点·已打开 | 新 `view.dot_open` |
| `--color-state-idle` | `#6E6E6E`（空心圈） | 状态点·未打开 | 新 `view.dot_idle` |
| `--color-warning-fg` | `#D9A05B` | 「会先停止」说明行 | 新 `label.warn` |
| `--color-danger-bg` | `#3A2626` | 危险按钮底 / 危险项 hover | `button.stop.normal` |
| `--color-danger-bg-hover` | `#452B2B` | hover | `button.stop.over` |
| `--color-danger-border` | `#6A4141` | 危险描边 | `button.stop` |
| `--color-danger-fg` | `#E8B4B4` | 危险文字 | `button.stop` |
| `--color-danger-solid` | `#7E2F2B` | **新增** 确认破坏性主按钮 | 新 `button.danger` |
| `--color-danger-solid-hover` | `#8E3A35` | hover | 新 `button.danger.over` |
| `--color-danger-solid-fg` | `#F5DEDE` | 主按钮文字 | 新 `button.danger` |
| `--color-accent-focus` | `#6C8EA8` | **新增** 键盘焦点描边、撤销回位高亮 | `edit.focused` border |
| `--color-accent-focus-soft` | `#2E3B45` | 撤销回位的一次性底色 | 新 `view.row_flash` |

规则：**红只用于破坏性**；橙/黄只用于"进程活着但闲着"；绿只用于"这一轮在跑"。同一屏红色不超过 1 个主按钮 + 1 个菜单项。

## 6.8 状态点配色：三方案（回答"用红绿灯不是更好？"）
原型右上角可现场切（`?dots=A|B|C`），截图：`shots/proto_dots_A.png` / `_B.png` / `_C.png`。

| 方案 | 运行中 | 已打开 | 未打开 | 评价 |
|---|---|---|---|---|
| A 现状 | 橙 `#D08A3E` | 蓝 `#5A93C8` | 灰空心 `#6E6E6E` | 不碰红绿，和删除不抢色；但"已打开"的蓝容易被读成选中/链接 |
| **B 指示灯（推荐）** | **绿 `#5FB27A`**（呼吸） | **黄 `#D9A05B`** | **灰空心** | 设各指示灯语义：绿=在跑、黄=开着待命、灰=没进程。一眼回答"它在跑吗"，**不占用红色** |
| C 真红绿灯 | 绿 `#4FBB6A` | 黄 `#E0A93B` | 红 `#C0493F` | 不建议：红=没进程会被读成"故障/出错"；与删除项、`挪到回收` 主按钮抢色；红黄绿还暗示严重度排序，而这三个状态不是排序 |

**为什么不用红：**本屏里红色已经是"破坏性"专用（删除菜单项、`挪到回收`、危险记录条）。状态点再引入红，同一屏里红就有两个意思。
**色相不能当唯一信息：**绿/黄（以及绿/红）对红绿色觉弱者（约 8% 男性）分不开。所以三态必须同时带形状与运动差异：
`运行中` = 实心 + 呼吸；`已打开` = 实心不呼吸；`未打开` = **空心圈**；再 + 短词（`运行中` 常驻）。
不管选 A/B/C，只换 `--color-state-*` 三个变量，其余不变。

## 6.2 字体
字号单位是**磅（point）**：像素 = 磅 × DPI ÷ 72（DPI = 系统真 DPI × 用户倍数，由应用递给
`font_set_dpi()`，见 [字号单位](../INTERNALS.zh-CN.md#font-scale)；现行实现已改为 100% 基准像素）。96dpi 下磅比像素少四分之一。

| 用途 | 字号（磅） | 说明 |
|---|---|---|
| 对话框标题 | 15 `t_head`（≈20 像素） | 已有 |
| 会话行标题 / 菜单项 | 13（≈17 像素） | 已有 `button.side` / 新 `button.menuitem` |
| 时间、说明、快捷键 | 10（≈13 像素） | `foot` / `mhead` / `mkbd` |
| 状态词（运行中…） | 12（≈16 像素） | 新 `label.status` |
| 计数（已选 N 项） | 11-12 | 等宽数字（`tabular-nums`，AWTK 里用等宽字体或固定宽度列） |

中文正文最小 10 磅（≈14 像素）、英文 10 磅（≈13 像素）；行高 1.5（多行名单区 `mledit` 的行距，
行距仍是像素，由 `src/style_scale.c` 按比例覆盖）。

## 6.3 图标
| 图标 | 尺寸 | 来源 |
|---|---|---|
| 菜单项前缀（🗑 ⏹ ↩ ☑ 🔄 📂） | 16 | 现有彩色 emoji 通道（Twemoji） |
| 状态点 | 12 | 代码绘制圆（不用字形，避免语言/字体差异） |
| 复选框 | 16 方框 + 对勾 | 代码绘制（`check_button` 或自绘） |
状态一律「点 + 短词」双通道，**颜色不是唯一信息**。

## 6.4 间距与栅格（4px 基准）
`4 / 8 / 12 / 16 / 24 / 32`
- 行内：`[复选框槽 20][8][状态点 12][8][标题][12][时间列]`
- 菜单项：左右内边距 12，图标与文案 10，文案与快捷键 16
- 对话框：内边距 24，名单与说明 12，说明与按钮排 16，按钮间距 10
- 选择条/撤销条高 34；菜单项高 32；按钮高 38（现有）

## 6.5 圆角 / 高度层级
`control 6 · raised 8 · dialog 10`
深色下不做投影，靠 **底色 + 1px 边框**分层：`窗口 #181818 < 对话框 #242424 ≈ 菜单 #2A2A2A`（菜单比对话框亮一档，因为它浮在最上层且停留短）。

## 6.6 暗色 / 无障碍
- 只有深色主题；文字对底对比度 ≥ 4.5:1（`#9A9A9A` on `#212121` = 5.9 ✓，`#666` 仅用于禁用）。
- 高对比模式下状态点改为「实心/空心 + 短词」仍可读（不依赖色相）。
- 减弱动效（系统设置）：所有过渡 → 0ms；呼吸动画停止。

## 6.7 动效取值
| 令牌 | 取值 |
|---|---|
| `--motion-duration-fast` | 120ms（hover、勾选、菜单出现） |
| `--motion-duration-base` | 200ms（行删除塌缩、条出现/收起、状态色切换） |
| `--motion-duration-slow` | 420ms（撤销回位的高亮脉冲） |
| `--motion-easing-standard` | `cubic-bezier(.4,0,.2,1)` |
| `--motion-easing-decelerate` | `cubic-bezier(0,0,.2,1)` |
| 忙碌呼吸 | 1200ms 循环，透明度 .6↔1 |
> AWTK 侧没有 CSS 动画：这些值实现时用 `timer` + 手动插值（行塌缩/淡出）或退化为即时切换（若插值成本过高，优先保留 120/200ms 的**存在**而不是曲线）。

## 6.9 右键菜单这一层换了出处（design-md · Linear.app）
用户反馈「现在的右键菜单像对话框」。重做时没有自己调色，而是用 `design-md` skill 里现成的
**Linear.app** 设计系统取令牌（本项目是深色开发者工具 UI，Linear 是 134 套里最贴的一套）。

**只有菜单这一层**换成 Linear 的梯子，界面其余部分保持原有 AWTK 调色，不动。
所以 6.5 里那句「菜单 `#2A2A2A`」已过期：菜单面现在是 `#18191A`，靠发丝边 `#23252A` + 阴影分层，
不再靠"比对话框亮一档"。

| Linear 令牌 | 值 | 落在哪 |
|---|---|---|
| `surface-1 / menu 面` | `#18191A` | `popup` 风格 `menu` |
| `border-hairline` | `#23252A` | 菜单边框、`msep` |
| `surface-hover` | `#34343A` | `menuitem_hl` 的 4px 圆角高亮块（项字号 13 磅，跟界面正文同档，不用 Linear 的 13/14px） |
| `text-primary` | `#F7F8F8` | 菜单项文字 |
| `text-secondary` | `#8A8F98`（10 磅） | 顶部标题行 `mhead` |
| `text-tertiary` | `#62666D` | 禁用项 `menuitem_dis`（`mkbd` 用 secondary 色、10 磅等宽） |
| radius-4 / radius-8 | 4 / 8 | 高亮块 / 菜单容器 |
| destructive text | `#E8B4B4`（自取十六进制） | 危险项 `menuitem_d` |

从 Linear 借到的、**比颜色更重要**的三条规则：
1. 菜单项不用图标（图标只给分类/状态用）→ 少一列，长语言不撑破；
2. 快捷键提示右对齐、12px、tertiary 色，和文案同一条基线；
3. 顶部那行是当前对象的名字（会话标题），不写「会话」这种对话框式标题。

对照截图：`.tmptest/dlgfit/de_menu.png`（德语，故意用最长语言看溢出）。
