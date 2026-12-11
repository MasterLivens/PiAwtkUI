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

## 9.3 停止确认框 M03 + 批量确认框 M02（第三个按钮「只停止」）
### M03（停止，新）**用户定：停运行中的会话要确认**
| 项 | 位置 | 改法 |
|---|---|---|
| 新 `ask_stop(char** paths, int32_t n)` | `ask_delete()` 旁边 | 复用 `dlg_confirm`：`btn_ok` 文案 `停止这一轮`、`btn_stop`（M02 那个）`visible=FALSE`；名单行 = 标题 + 状态词；说明行橙色；**不要**复用 `del_ctx_t`，新开 `stop_ctx_t`（或把 `del_ctx_t` 改名 `dlg_ctx_t` 加一个 `kind` 字段） |
| 新 `on_stop_ok()` | `on_del_ok()` 2613 旁边 | 只对选中项 `worker_close()`；**不删文件、不重扫目录、不清空勾选、不弹 F02**；改完 `a.sidebar_dirty=TRUE` 让点变灰 |
| 入口 | `row_menu_act()` 2928 | 新 action id：`st`（停这条）/ `stp`（停这个项目）；`session_state()==SS_BUSY` → `ask_stop`；`SS_OPEN` → 直接 `do_stop` |
| 入口 | 选择条（`sel_bar_ensure()` 2517） | 「停止」按钮 handler：含 busy → `ask_stop(s_sel…)`，否则直接停 |
| 入口 | M02 里「只停止」 | `on_del_stop()` 里直接停，**不得**再调 `ask_stop`（一次操作只确认一次） |
| `Enter` 映射 | `dlg_confirm` 的键盘处理 | 停止框：`Enter` = `btn_ok`；删除框：**`Enter` 不映射**（初始焦点 `btn_cancel`，要删就 `Tab`） |

### M02（删除批量）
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

**状态点配色待定（A/B/C）**：三套只改 `view.dot_busy/open/idle` 三个 `font_color`/底色，其余一律不变（详见 `phase6-visual.md` §6.8）。
开发时先按推荐的 **B**（绿 `#5FB27A` / 黄 `#D9A05B` / 灰空心 `#6E6E6E`），用户选了别的就只改这三行。

要加进 `tools/gen_i18n.py` 的 KEYS（8 列：zh/ja/ko/de/fr/es/ru/vi）：
```
Stop pi                          停止 pi
Stop pi (will interrupt this run) 停止 pi（会打断这一轮）
Stop this project's pi (%d)      停止这个项目里的 pi（%d）
Stop selection (%d)              停止所勾选（%d）
Stop only                        只停止
Stop “%s”'s pi?                  停止「%s」的 pi？
Stop pi for %d sessions?         停止 %d 个会话的 pi？
Stop this run                    停止这一轮
It is running this turn. Stopping will interrupt it; what was already generated stays, and the session file is untouched.  它正在跑这一轮。停止会打断它，已经生成的部分会留下，会话文件不动。
%d of them are running; stopping will interrupt them.  其中 %d 个正在跑这一轮，停止会打断它们。
After stopping you can keep sending messages, or delete it.  停止后还可以接着发消息，也可以直接删。
Stopped pi for %d session(s); session files are kept.  已停止 %d 个会话的 pi（会话文件保留）
Could not stop this pi process.  停不掉这个 pi 进程
The session is not open; nothing to stop.  会话没打开，没什么可停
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
| 新 `tools/test_stop_session.sh` | 停 `已打开` 的：不弹框、进程没了、**文件还在**、行点在 1 秒内变空心；停 `运行中` 的：**弹 M03**，Esc 取消后仍在跑，点「停止这一轮」后才停 |
| 新 `tools/test_sel_keys.sh` | `typeit.exe` 加 `--ctrlclickwin x y` / `--shiftclickwin x y`（`SendInput` 带 `VK_CONTROL`/`VK_SHIFT`），断言计数精确、`Shift` 区间、`Esc` 退多选 |
| `tools/test_dlg_fit.sh` | **改**：`dlg_confirm` 现在有第三个按钮 `btn_stop` + `mledit` 名单，德语 + `PIGUI_SCALE=1.2` 下三者都必须在窗口内 |
| `tools/test_lang.sh` / `tools/shot_langs.sh` | 新词条 9 语言截图过一遍（vi/de/ru 最容易撑破） |
| 不动的测试 | `test_new_folder.sh`、`test_side_times.sh`（改了时间列/行内槽位后要重跑一次确认没回归） |

## 9.8 别动
- 打开文件夹（📂 `on_btn_folder`）、项目行 `+` 新建会话、`Ctrl+N` 快捷路径 —— 已验收，别顺手重构。
- 「点行打开会话时不打断正在跑的轮次」（`on_session_row_click` 的现有行为）—— Phase 3 §7 第 10 条。
- 回收语义（`PIGUI_PURGE=1` 才真删）与 `sessions_delete_file()/sessions_undelete()` 的改名不覆盖逻辑。
- `dlg_fit()/dlg_pin()` 那套钉位机制（德语撑破窗口就是它修的），新控件只加不改它。

---

## 9.9 实现记录（代码已落地，未发版）

按这份映射落到 C 代码了，配色用定下的 B 方案。和映射不同的地方如实记下：

| 映射里写的 | 实际做成 |
|---|---|
| 三态 + 状态点 + 呼吸动画 | 三态、点（实心 ● / 空心 ○）、状态词都在；**呼吸动画没做** —— 当前链接的 `awtk.dll` 里取不到 `widget_animator_*`（`strings` 查为 0），自己接定时器不划算。颜色不是唯一通道（形状 + 词已在） |
| 复选框热区按坐标判定（x<30） | 改成真的 `cbx` 控件 + `EVT_CLICK`。按坐标判定实测不可靠（AWTK 给 label 的事件坐标不等于行的坐标），点标题会误判成勾选 |
| 新 `tools/test_stop_session.sh`、`tools/test_sel_keys.sh` | 合成一个 `tools/test_del_v2.sh`（5 用例全过），停止/撤销/状态都在里面；键盘用 `typeit --key ctrl+z/del/esc/space/up/down/ctrl+a`，没用 `--ctrlclickwin`（复选框控件化以后不需要） |
| M02 三个按钮、`mledit` 正文 | 做了；隐藏 `btn_stop` 时还要 `widget_set_sensitive(FALSE)` —— AWTK 的命中测试会算不可见控件，不标不敏感它会在原位偷吃点击（`test_dlg_fit.sh` 有这条断言） |

实现过程中查出三个真 bug（都不是设计稿的问题，但影响这套语义）：

1. **前台会话被读成「没打开」**：`session_state()` / `do_stop()` 只查后台 worker 数组，而当前打开的会话的 pi 是 `a.pi`（在 `fg_worker()` 槽里，但 `worker_find` 那条路在若干时点拿不到）→ 侧栏状态点不亮、右键菜单里没有「停止 pi」。修：`session_state()` 先查 `a.pi + a.session_path`（注意 `a.session_path` 是 `char*`，判 NULL 在前）。
2. **删一条反而多出重复行**（用户当场看出来「会话列表反而更长了」）：`catalog_scan()` 是往表里**追加**的，不先清表；而删除/停止/撤销都会重扫 → 同一个会话被塞两遍，`会话数=` 也虚涨（实测 3 条变 5 条）。修：`catalog_scan()` 入口先记下手动加的项目、`catalog_free/init` 清表，再扫、再把空的手动项目加回来。`catalog_rescan()` 的保留逻辑等价，不动。
3. **测试假通过**：`pos_visit` 的日志里少了 `可见=` → 「这颗按钮不该看得见」这类断言变成空断言。补回 `可见=%d`，`test_dlg_fit.sh` / `test_del_v2.sh` 里所有可见性断言改成只看**弹窗那一段**（主窗口底下自己也有颗 `btn_stop`，整份日志比会误判）。
4. **右键一按，行上的悬停高亮就没了**（用户：“鼠标右键按下之后，选中效果就消失了”）：`window_manager_default.c` 开窗那段发现新窗口里没光标，就给原来悬停的控件补发 `EVT_POINTER_LEAVE`；菜单弹在光标右下角，光标不算在菜单里，而光标不动又不会有 `EVT_POINTER_ENTER` —— 高亮要等下一次鼠标移动才回来。修：`hover_reapply()` 在菜单开、关时重跑 AWTK 自己那条“鼠标进窗口”的路（`input_device_status_on_pointer_enter`），之前先把 `ids->last_x/last_y` 挪开一格（那条路里“坐标没变就丢掉这次 MOVE”）。先试过自己给那行发 `EVT_POINTER_ENTER`：不够——AWTK 记的悬停链（`widget->target`）还是空的，下一次真移动不补发 LEAVE，变两行一起亮。新增 `tools/test_hover.sh`（`typeit --movewin` 只挪鼠标不按键，拿时间列的状态词当悬停的可见代理）；把 `hover_reapply()` 注掉跑一遇，2/3 两个用例就红，确认断言不是空的。

顺带：`test_new_folder.sh` 以前 `rm -rf "$PWD/.tmptest"`（把别的测试和开发小脚本一起删了）→ 收进 `.tmptest/nf`；`tools/crop.ps1` 就是被它一起删掉的（在 git 里，所以工作区少了也没人发现）——顺手换成 `DrawImage` 抠块（旧的 `Clone(rect, PixelFormat)` 对某些 PNG 会抛异常），参数名不变。

回归（全过）：`test_del_v2` 5/5、`test_del_session` 4/4、`test_dlg_fit` 3/3、`test_hover` 4/4、`test_side_times`、`test_lang`、`test_new_folder`、`gen_i18n.py --check` 无缺键。

---

## 9.10 顺带改的：字号单位换成磅（不在本设计包范围内，但影响上面所有字号数字）

awtk fork（`third_party/awtk`）里 `font_size` 的单位从像素改成**磅**：

- 新 API：`font_set_dpi()/font_get_dpi()`、`font_pointf_to_pixel()/font_point_to_pixel()/font_pixel_to_point()`、
  像素版 `font_get_glyph_px()/font_init_glyphs_px()/font_create_glyphs_px()/font_get_vmetrics_px()/font_match_px()`、
  `canvas_set_fontf()`、`widget_set_font_sizef()`、`style_get_float()`。
  **名字不带 pixel 的一律是磅**；`canvas->font_size` / `glyphs->font_size` / `lcd_set_font_size()` 是设备像素。
- 换算只在一处：`像素 = round(磅 × dpi ÷ 72)`，dpi 由应用 `font_set_dpi()` 递进来（AWTK 不碰任何系统 API）。
  不调 `font_set_dpi()` 的程序行为不变（`TK_FONT_DEFAULT_DPI = 72` ⇒ 1 磅 == 1 像素）。
- `TK_DEFAULT_FONT_SIZE` 18 → **16**（磅；96dpi 下约 21 像素 = 原 18 像素 + 20%）。
- piGui：`os_window_dpi()`（`util.c`，Windows 那段只关在这里）→ `scale_compute()` 里 `font_set_dpi(系统DPI × 用户倍数)`；
  `style_scale.c` 从此只管 `line_gap`；`default.xml` 里 54 处字号按 96dpi 换成磅（14→10 / 15→11 / 16→12 / 17→13 /
  18→14 / 20→15）；`RAIL_ICON_FONT 20→15`、`MENU_FS 17→13`、`MENU_FS_HINT 14→10`；
  代码里量文字宽度用 `font_px(pt)`（已含 DPI+倍数），**不能再乘 `SC()`**。
- 本文档里写死的字号数字（M01 的「项 13 磅 / 提示 10 磅」等）按磅读；96dpi 下视觉跟换单位之前一致。
- 回归：`tools/test_font_pt.sh`（磅→像素三档、用户倍数进 DPI、DPI 真从系统取）。
