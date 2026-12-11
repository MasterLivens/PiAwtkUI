# Phase 9 — 实现映射（看过原型之后再照这个改 C 代码）

每条都带**现有代码锚点**（`src/app.c` 行号按 v0.0.5 之后、本次改动之前的状态）。
顺序是自下而上：先修状态语义（别的都依赖它），再做直接删除 + 撤销条，再做多选，最后补键盘和样式。
**每步都要能编译 + 跑现有测试**，不要一次全改。

## 9.0 先记住两个技术事实（已核对源码）
1. **状态三态的正确取法**：`worker_t.streaming` 才是"这一轮在跑"。
   - `app.c:1188 worker_busy_session()` = `worker_find() && pi_is_alive() && w->streaming` → 这就是"运行中"，现成的。
   - `pi_is_alive()` 只代表**进程在**（=已打开）。现在删除文案用的是它 → 假"还在跑"。
2. **AWTK 的 pointer 事件不带修饰键**：`main_loop_sdl.c:304/336/353` 只填坐标和按钮，
   `pointer_event_t` 虽有 `ctrl/shift` 字段但**SDL 主循环不填**（key 事件才有：`main_loop_sdl2_set_key_event_mod`）。
   → `Ctrl+点` / `Shift+点` 必须自己记修饰键：在窗口层已有 `app.c:3596 on_key_shortcut()`（`EVT_KEY_DOWN_BEFORE_CHILDREN`），
   每次 key 事件把 `s_mod_ctrl=evt->ctrl; s_mod_shift=evt->shift;` 存下来（SDL 每个 key 事件都带当时的修饰键掩码，
   按下 Ctrl 时掩码即含 Ctrl，抬起时即清），窗口失活时清零。`on_session_row_click` 读这两个全局。

## 9.1 状态三态（先做，其它都依赖）
| 要加/改 | 位置 | 改法 |
|---|---|---|
| 新 `session_state()` | `app.c` 靠近 `worker_busy_session()`（1188） | `typedef enum { SS_IDLE, SS_OPEN, SS_BUSY }`；`w=worker_find(path)`；`w==NULL`→SS_IDLE；`!pi_is_alive(w->pi)`→SS_IDLE；`w->streaming`→SS_BUSY；否则 SS_OPEN |
| 行内状态点 | 会话行绘制/布局处（`sel_mark()` 2435 附近的行文本拼装 + 行内 widget 布局） | 行首复选框槽 + 12px 点（`view.dot_busy/open/idle` 三样式，代码画圆最稳，别用字形）。`运行中` 短词常驻，其它词 hover 才出（`EVT_OVER/EVT_LEAVE` 改 label 文本） |
| `sel_running()` | `app.c:2426` | 改名 `sel_busy()`，内部从 `pi_is_alive` 改成 `worker_busy_session`；再加 `sel_open()`（有无进程）给「停止」按钮的禁用条件用 |
| 侧栏底部计数 | `update_side_foot()` | 文案「N 个在跑」用 `sel_busy` 同源（Phase 3 §4） |

**验证**：手工开一个会话不发消息 → 行点=蓝；发消息后立刻看 → 橙且呼吸；点「停止」→ 蓝。
`tools/test_side_times.sh` 不受影响（只看时间列）。

## 9.2 单条删除不弹确认 + 撤销条 F02
| 项 | 位置 | 改法 |
|---|---|---|
| 菜单项 `d1` 不再走确认 | `row_menu_act()` `app.c:2928` | `d1`：`session_state()!=SS_BUSY` → 直接 `do_delete()`；否则 `ask_delete()` |
| `do_delete()` 收尾 | `app.c:2694` | 删完不再只写会话流；改为调 `undo_bar_show(n)`；会话流仍写一行含回收路径（F02 §7） |
| 撤销条控件 | `main.xml` 或代码 `ui_ext` 动态造（参考现有选择条 `sel_bar_ensure()` 2517 的做法） | 名字 `undo_bar` / `lb_undo` / `btn_undo` / `undo_prog`；位置：输入框上方（`relayout_window()` 里加一条） |
| 计时 | 新 `undo_timer`（`timer_add`） | 10s；`EVT_OVER/EVT_LEAVE` 暂停恢复；输入框有焦点时暂停；**新删除重置**；`undo_clear()`（2306）时收起 |
| 放回 | `sessions_undelete()`（已有） | 放回的行加一次性高亮（`view.row_flash` 样式 + 一次性 timer）；失败 → F02 切危险态 + 会话流 `err` |
| 键盘 | `on_key_shortcut()` 3596 | 加 `TK_KEY_z`→撤销（已有 ctrl 分支里加 case）；`Del` 与 `Esc` 见 9.4 |

## 9.3 批量确认框 M02（第三个按钮「只停止」）
| 项 | 位置 | 改法 |
|---|---|---|
| XML | `res/assets/default/raw/ui/dlg_confirm.xml` | 加 `btn_stop`（默认 `visible="false"`）；`lb_msg` 换成 `mledit`（名单区要能滚）——注意现有 `dlg_fit()`/`dlg_pin()` 会把控件钉回窗口内，加控件后要确认 `dlg_fit()` 对新控件生效 |
| 组装文案 | `ask_delete()` `app.c:2631` | 名单每行 = `标题  + 状态词`；说明行按是否含 busy 选词；`btn_ok` 文案「挪到回收」；`btn_stop` 文案「只停止」；`running` 计数改用 `sel_busy()` |
| 新 handler | `on_del_ok()` 2613 旁边 | `on_del_stop()`：只对选中会话 `worker_close()`，**不清空选中**、不重扫、不弹 F02 |
| 取消 | `on_del_cancel()` | 保留选中（现在就是这个行为，确认不动） |

## 9.4 键盘
| 键 | 位置 | 改法 |
|---|---|---|
| `Del` | `on_key_shortcut()` 之外新增：`Del` 不是 ctrl 组合，要在窗口层 `EVT_KEY_DOWN_BEFORE_CHILDREN` 里放行（现有函数 `if(!evt->ctrl) return RET_OK;` 会挡掉）→ 把该函数开头改成先处理无修饰键的 `TK_KEY_DELETE`/`TK_KEY_Esc` | 有勾选→批量；否则焦点/当前会话 |
| `Esc` | 同上 | 顺序：关菜单 → 退多选 → 收 F02 |
| `↑↓` + `Space` | 侧栏 `scroll_view` 需要 `focusable="true"`（`main.xml`）+ 焦点行描边样式；`Space` 切勾选 | 焦点行存 `s_focus_path`（存路径，不存指针） |
| `Ctrl+A` | `on_key_shortcut()` | 全选当前可见（含已折叠项目里的）会话 |

## 9.5 复选框与 Ctrl/Shift 勾选
| 项 | 位置 | 改法 |
|---|---|---|
| 修饰键镜像 | 新增全局 `s_mod_ctrl/s_mod_shift`，在 `on_key_shortcut()`（3596）里每次赋值 | 见 §9.0 第 2 条 |
| 行点击 | `on_session_row_click()` `app.c:2442` | 命中行首 20px 槽 → 切勾选；`s_mod_ctrl` → 切勾选；`s_mod_shift` → 区间勾选（锚点 `s_sel_anchor` 存路径）；否则打开会话（现有行为） |
| 勾选标记 | `sel_mark()` 2435 | 从 `[x]/[ ]` 文本前缀换成复选框控件（或仍用文本但对齐槽位）；`s_sel` 仍存路径（不能存指针，重扫会失效） |
| 选择条 F01 | `sel_bar_ensure()/sel_bar_text()/sel_refresh()` 2517/2547/2554 | 文案改「已选 N 项」；「停止」按钮禁用条件 = `sel_open()==0` |

## 9.6 样式与 i18n
`res/assets/default/raw/styles/default.xml` 加：
`dialog.menu`（`#2A2A2A`）、`button.menuitem`（normal/over/pressed/disabled）、`view.msep`（`#3C3C3C`）、
`label.mkbd`（`#666666` 13px）、`label.mtitle`（`#9A9A9A`）、`view.dot_busy/open/idle`、`button.danger`（`#7E2F2B`/`#8E3A35`/`#F5DEDE`）、
`label.warn`（`#D9A05B`）、`view.row_flash`（`#2E3B45`）、`view.row_focus`（border `#6C8EA8`）。取值见 `phase6-visual.md`。

要加进 `tools/gen_i18n.py` 的 KEYS（8 列：zh/ja/ko/de/fr/es/ru/vi）：
```
Stop pi                          停止 pi
Stop pi (will interrupt this run) 停止 pi（会打断这一轮）
Stop this project's pi (%d)      停止这个项目里的 pi（%d）
Stop selection (%d)              停止所勾选（%d）
Stop only                        只停止
Running                          运行中
Opened                           已打开
Not open                         未打开
Moving %d sessions to trash?     把 %d 个会话挪到回收？
Delete “%s”?                     删除「%s」？
Move to trash                    挪到回收
%d of them are running; they will be stopped first.  其中 %d 个正在跑这一轮，会先停止它们。
Moved %d sessions to trash.      已挪进回收 %d 个会话
Deleted “%s”                     已删除「%s」
Deleted %d sessions              已删除 %d 个会话
· pi closed for it               · 已关闭它的 pi
Undo                             撤销
Undo last delete (%d)            撤销刚才的删除（%d）
Restored %d sessions.            已放回 %d 个会话
Could not restore the session file. 这个会话文件放不回去
Deleted %d session(s). They are in: …（现有两条含路径的合并/保留）
Multi-select…                    多选…
Keep selecting                     继续勾选
Selected %d                      已选 %d 项
Nothing selected                 没有勾选
This session's file is gone.     这个会话的文件已经不存在了
The session is not open.         会话没打开，没什么可停
Deleted %d session(s). Press Undo (Ctrl+Z) within %ds or they stay in the trash.  已删 %d 个会话，%d 秒内点撤销，否则就留在回收里
（以及 F01/F02/M01 各态剩余文案）
```
生成：`python tools/gen_i18n.py --apply` 然后 `python tools/gen_i18n.py --check`（会报漏词、格式符不匹配、读不回来）。

## 9.7 测试（改完必须过）
| 测试 | 动作 |
|---|---|
| `tools/test_del_session.sh` | **改**：断言从"弹确认"改成"直接消失 + 撤销条出现"；再加一条"撤销后文件回到原位"（比较 `PI_CODING_AGENT_SESSION_DIR` 里的文件数）；再加一条"运行中的会话删除会弹框"（用 fake pi 让它 streaming） |
| 新 `tools/test_stop_session.sh` | 停止后：进程没了、**文件还在**、侧栏点在 1 秒内变蓝 |
| 新 `tools/test_sel_keys.sh` | `typeit.exe` 加 `--ctrlclickwin x y` / `--shiftclickwin x y`（`SendInput` 带 `VK_CONTROL`/`VK_SHIFT`），断言计数精确、`Shift` 区间、`Esc` 退多选 |
| `tools/test_dlg_fit.sh` | **改**：`dlg_confirm` 现在有第三个按钮 `btn_stop` + `mledit` 名单，德语 + `PIGUI_SCALE=1.2` 下三者都必须在窗口内 |
| `tools/test_lang.sh` / `tools/shot_langs.sh` | 新词条 9 语言截图过一遍（vi/de/ru 最容易撑破） |
| 不动的测试 | `test_new_folder.sh`、`test_side_times.sh`（改了时间列/行内槽位后要重跑一次确认没回归） |

## 9.8 别动
- 打开文件夹（📂 `on_btn_folder`）、项目行 `+` 新建会话、`Ctrl+N` 快捷路径 —— 已验收，别顺手重构。
- 「点行打开会话时不打断正在跑的轮次」（`on_session_row_click` 的现有行为）—— Phase 3 §7 第 10 条。
- 回收语义（`PIGUI_PURGE=1` 才真删）与 `sessions_delete_file()/sessions_undelete()` 的改名不覆盖逻辑。
- `dlg_fit()/dlg_pin()` 那套钉位机制（德语撑破窗口就是它修的），新控件只加不改它。
