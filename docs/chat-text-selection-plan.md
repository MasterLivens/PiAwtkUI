# 施工单：聊天区与代码块文字拖选复制（含代码块一键复制）

> **目标**：
> 1. 让用户能像浏览器/终端/VS Code 一样，在 `piGui` 聊天区（正文、行内代码、表格、代码块、思考过程、`IT_TOOL` 工具行与展开框）里用**鼠标左键拖选任意文字**并按 **`Ctrl+C`（或右键「复制」）** 复制到系统剪贴板，同时给代码块右上角加上**一键「复制」按钮**。
> 2. 让展开后的**「思考过程（`IT_THINKING`）」**也走 Markdown 与语法高亮渲染（保留暗灰主次层次，不再把 `` `GetRect` ``、`*owning*`、```` ``` ```` 原样显示成纯文本）。
>
> **前置现状**：
> - `src/chat.c` 中正文/表格普通格用的是 AWTK `label`（AWTK `label` 原生不支持鼠标选字），代码块/`IT_TOOL`/富文本表格格用的是自绘 `code_view`（`EVT_PAINT` + `hl_doc_t`）。
> - `src/clip.c` 目前只有读剪贴板（`clip_paste`），还没有写纯文本到剪贴板的封装。
> - `sv_chat` 是 `scroll_view`，滚轮与右侧 `bar_chat` 滚动条已完整接好。

---

## 一、分阶段实施路线（建议按阶段 1 → 2 → 3 顺序做，每阶段可独立验证）

### 阶段 1：剪贴板写入封装 + 代码块右上角「复制」按钮 + 右键菜单复制（最快见效）

1. **新增剪贴板写文本接口** — `src/clip.h` / `src/clip.c`
   ```c
   /** 将 UTF-8 文本写入系统剪贴板（Windows 走 CF_UNICODETEXT，避免中文乱码）。 */
   bool_t clip_set_text_utf8(const char* utf8);
   ```
   - Windows 实现要点：
     - `MultiByteToWideChar(CP_UTF8, 0, utf8, -1, ...)` 转成 UTF-16（含结尾 `\0`）；
     - `OpenClipboard(NULL)` → `EmptyClipboard()` → `GlobalAlloc(GMEM_MOVEABLE, wlen * sizeof(wchar_t))` → `GlobalLock` → `memcpy` → `GlobalUnlock` → `SetClipboardData(CF_UNICODETEXT, hMem)` → `CloseClipboard()`；
     - 注意：`SetClipboardData` 成功后句柄归系统所有，**不要** `GlobalFree`；失败时必须 `GlobalFree(hMem)` 并 `CloseClipboard()`。
   - 非 Windows 回退：调用 AWTK `clip_board_set_text(utf8) == RET_OK`。

2. **代码块右上角「复制」按钮** — `src/chat.c` (`md_emit_code`) + `res/assets/default/raw/styles/default.xml`
   - 在 `well` 右上角（紧挨 `code_lang` 标签左边）放一颗小型按钮（样式可复用暗色无框小按钮，文案 `TR("Copy")`）；
   - 点击回调从 `code_paint_ctx_t->doc->text` 取出整块代码原文调 `clip_set_text_utf8()`，按钮文案短暂变为 `TR("Copied")` 1.2 秒（用 `widget_add_timer`，注意控件销毁时 AWTK 自动注销挂在该控件上的定时器，不会 UAF）。
   - `tools/gen_i18n.py` + `res/i18n/*.txt` 同步补齐 `Copy` / `Copied` / `Copy selection` / `Copy message` 等新 key（并跑 `python tools/gen_i18n.py --check`）。

3. **聊天消息右键菜单** — `src/chat.c` / `src/app.c`
   - 在消息行或 `sv_chat` 上接 `EVT_CONTEXT_MENU`：
     - 若当前有文字选区：第一项显示 `Copy`（`Ctrl+C`）；
     - 始终提供 `Copy message`（复制整条消息原文 `sb_str(&it->text)`）。

---

### 阶段 2：代码块 / 工具框（`code_view`）内鼠标拖选 + 蓝底高亮 + `Ctrl+C`

因为 `code_view` 本身就是我们自绘的（[src/chat.c](file:///d:/Work/piGui/src/chat.c) 的 `on_code_paint` + `code_measure_doc`），已经掌握了每一行的精确软折行坐标，这里最容易做到 **100% 像素级精确选字**！

1. **缓存视觉行布局（`code_vis_line_t`）**
   - 在 `code_paint_ctx_t` 中缓存 `code_measure_doc` 切好的视觉行数组（而不是只在 `on_code_paint` 里临时切）：
     ```c
     typedef struct _code_vis_line_t {
       uint32_t doc_line; /* 对应 doc->lines[] 下标 */
       uint32_t byte_off; /* 该视觉行在 doc->text 中的起始字节偏移 */
       uint32_t byte_len; /* 该视觉行的字节长度 */
       int32_t y;         /* 相对 code_view 顶部的 y 坐标 */
     } code_vis_line_t;
     ```
   - `on_code_paint` 直接遍历 `vis_lines[]` 绘制，既保证测量与绘制 100% 同源，又让鼠标命中测试变 O(log N)。

2. **命中测试（坐标 `(mx, my)` → `doc->text` 字节偏移）**
   - `row = tk_clamp(my / pc->line_h, 0, n_vis_lines - 1)`；
   - 在该视觉行的文本内，用与 `code_draw_span` 相同的二分测量定位最接近 `mx` 的 UTF-8 字符边界（半字宽四舍五入，不拆 UTF-8 / UTF-16 代理对）。
   - 返回精确的 `uint32_t byte_off`（落于 `0 .. strlen(doc->text)`）。

3. **选区状态与绘制**
   - 在 `chat_view_t`（或模块级单一活动选区结构）里维护**全聊天区唯一一份活动选区**（避免同时出现两个高亮选区）：
     ```c
     typedef struct _chat_sel_t {
       widget_t* active_cv; /* 当前被选中的 code_view（阶段 3 可扩展为跨控件） */
       bool_t dragging;
       int32_t down_x, down_y; /* 判断是否为 >=4px 拖选，避免吞掉 IT_TOOL 单击 */
       uint32_t anchor;     /* 按下时的字节偏移 */
       uint32_t focus;      /* 当前拖动到的字节偏移 */
     } chat_sel_t;
     ```
   - 在 `on_code_paint` 中，**画文字之前**先画选区背景：
     - 取 `sel_a = tk_min(anchor, focus)`、`sel_b = tk_max(anchor, focus)`；
     - 对每条与 `[sel_a, sel_b)` 有交集的视觉行，算出交集起止像素 `x0`、`x1`，调用：
       ```c
       canvas_set_fill_color(c, color_init(0x26, 0x4F, 0x78, 0xCC)); /* VS Code 深蓝选区底色 */
       canvas_fill_rect(c, x0, ln->y, x1 - x0, pc->line_h);
       ```
     - 再按原逻辑画高亮文字（字色完全清晰不发灰）。

4. **双击选词 / 三击选整行**
   - 记录上次点击时间（`< 350ms`）与位置（`< 6px`）计数 `click_cnt`：
     - `click_cnt == 2`：向左右扩展到标识符/词边界（字母数字下划线连选，或单个标点/空白块）；
     - `click_cnt == 3`：选中整条逻辑行（`doc->lines[doc_line]`）。

---

### 阶段 3：正文 `label` 与跨段落 / 跨代码块连续拖选

要让用户也能拖选正文（`t_md`、`t_user`、`t_head`、`t_dim`、普通表格格）甚至从正文一路拖选到代码块里：

1. **禁用 `sv_chat` 的鼠标左键内容拖拽滚屏** — `src/app.c`
   - 桌面端已有滚轮（`on_scroll_view_wheel`）和右侧滚动条（`bar_chat`），左键拖拽应完全让给文字选择：
     ```c
     scroll_view_set_xslidable(a.sv_chat, FALSE);
     scroll_view_set_yslidable(a.sv_chat, FALSE);
     ```
2. **统一在 `sv_chat` 层处理拖选（或统一把文本块抽象成可测字符偏移的片段）**
   - 按屏幕顺序收集 `sv_chat` 下所有文本叶子控件（`label` + `code_view`），转换为 `sv_chat` 内容坐标系下的绝对矩形 `(abs_x, abs_y, w, h)`；
   - `label` 的字符命中测试：
     - 读 `label` 的 `text`（UTF-16）、`astyle` 字体/字号/行距，用 AWTK 现成的 `font_init_glyphs` + `line_parser` 按 `lb->w` 算出每一行起始字符下标与 `y`，再用二分测量定位精确字符索引；
     - 同一套逻辑同时给出选中区间的矩形 `(x0, y0, x1 - x0, line_h)`。
   - **选区高亮绘制**：
     - 给 `sv_chat` 挂 `EVT_AFTER_PAINT`，在选区命中的每个 `label` 上叠加半透明蓝底 `color_init(0x3B, 0x82, 0xF6, 0x55)`（约 33% 透明度，不遮挡文字）；`code_view` 自身仍在文字底层画不透明深蓝底色。
   - **提取选中文本**：
     - 按视觉顺序遍历起点控件到终点控件之间的所有文本片段，截出各自选中子串，不同段落/行之间自动补 `\n`，汇总成一个 `sb_t` 交给 `clip_set_text_utf8()`。

---

### 阶段 4：`Ctrl+C` 快捷键路由 + 生命周期与边界防护

1. **`Ctrl+C` 路由** — `src/app.c`（窗口级 `EVT_KEY_DOWN`）
   - 先检查当前焦点控件是否是输入框（`a.input` 或 `filter`）：
     - 若焦点在输入框且输入框内有选中文字 → **不要拦截**，让 `mledit`/`edit` 自己处理 `Ctrl+C`；
     - 否则若聊天区有选区（`chat_has_selection(&(a.chat))`）→ 调用 `chat_copy_selection(&(a.chat))` 复制并返回 `RET_STOP`。
   - 聊天区拖选时不需要抢走输入框的焦点（或允许按 `Ctrl+C` 后继续打字），体验最顺手；按 `Esc` 或单击聊天区空白处清空选区。
2. **与 `IT_TOOL` / `IT_THINKING` 点击展开的协调**
   - `EVT_POINTER_DOWN` 记录 `(down_x, down_y)`；
   - 只有拖动距离 `|dx| + |dy| >= 4` 时才进入选区拖动状态；
   - `EVT_POINTER_UP` 时若未进入拖动状态，放行点击事件给 `on_row_click`（展开/收起工具框或思考过程），同时清空旧选区。
3. **防止悬垂指针（非常关键）**
   - 在 `chat_destroy_rows()`、`chat_rebuild()`、`chat_set_width()`、`scale_apply_now()` 以及切换会话（`open_session`）时，**必须立即调用 `chat_clear_selection()`** 将 `active_cv` / 选区控件指针全部置 `NULL`。
   - `on_code_destroy()` 中也检查 `if (s_sel.active_cv == WIDGET(e->target)) chat_clear_selection();`。
4. **拖到可视区边缘自动滚动（加分项）**
   - 拖选时若鼠标移到 `sv_chat` 顶部/底部外，可起一个 30ms 定时器小步调整 `scroll_view_set_offset`，同时更新选区终点。

### 阶段 5：展开后的「思考过程（`IT_THINKING`）」接入 Markdown 与代码高亮渲染

当前 [src/chat.c](file:///d:/Work/piGui/src/chat.c) 中 `IT_THINKING` 展开后直接用单色 `add_label(well, "t_dim", sb_str(&it->text))`，导致里面的 `` `行内代码` ``、`*斜体*`、```` ```代码块``` ```` 全部原样输出无配色。

- **实现要点**：
  1. 给 `chat_render_markdown(...)` 增加一个可选参数 `bool_t dim_base`（或直接在 `md_state_t` 里设 `st.quote = 1` / 新增 `bool_t dim_mode`，让默认正文样式用 `t_dim`、`t_dim_bold`、`t_dim_em`、`t_dim_code`、`t_dim_link`、`t_dim_strike`，这些暗灰系行内样式在 `default.xml` 里**已经全部配好**！注意不要画出 `quote_bar` 竖条）。
  2. 在 `row_render()` 的 `IT_THINKING` 展开分支中：
     - 当 `it->status != ST_RUNNING`（已生成完）且 `#ifdef WITH_MD4C` 时，调用 `chat_render_markdown(well, sb_str(&it->text), INNER_PAD, well_w, well_w - 2 * INNER_PAD, NULL, TRUE)`；
     - 当 `it->status == ST_RUNNING`（正在流式思考中）时保持单色 `add_label(well, "t_dim", ...)`，保证流式性能；
     - 按返回值 `y_end` 调整 `well` 高度为 `y_end + INNER_PAD`。
  3. 渲染出的 `label` 与 `code_view` 自动纳入阶段 2/3 的聊天区选字复制范围，用户也能直接在「思考过程」里拖选文字和复制代码块。

---

## 二、涉及文件清单

- `src/clip.h`、`src/clip.c`：新增 `clip_set_text_utf8()`。
- `src/chat.h`、`src/chat.c`：
  - 新增 `chat_has_selection()`、`chat_copy_selection()`、`chat_clear_selection()`；
  - `code_paint_ctx_t` 缓存视觉行 + 命中测试 + 选区蓝底绘制 + 右上角「复制」按钮；
  - `sv_chat` 统一鼠标拖选与 `label` 命中/选区绘制。
- `src/app.c`：
  - `sv_chat` 关闭 `yslidable`/`xslidable`；
  - 窗口级 `EVT_KEY_DOWN` 接入 `Ctrl+C`（不抢输入框选区）与 `Esc` 清选区；
  - 消息右键菜单接入「复制 / 复制整条消息」。
- `res/assets/default/raw/styles/default.xml` & `tools/gen_i18n.py` & `res/i18n/*.txt`：复制按钮样式 + i18n 新词条。

---

## 三、验收清单

1. **代码块一键复制**：点代码块右上角「复制」，剪贴板内容与代码原文一字不差（含中文与换行），按钮显示「已复制」后自动还原。
2. **单块拖选 + `Ctrl+C`**：在 `c` / `json` / 超长折行代码块、以及 `IT_TOOL` 展开框内拖选局部文字（含中文与 emoji），蓝底高亮精确贴合字符边界，按 `Ctrl+C` 粘贴到记事本无乱码、无截断。
3. **正文与跨段拖选**：在普通 Markdown 正文、列表、表格单元格以及跨正文→代码块之间拖选并 `Ctrl+C`，文本完整且段落间换行正常。
4. **不破坏现有交互**：
   - 单击 `IT_TOOL` / `IT_THINKING` 行仍可正常展开/收起；
   - 滚轮与右侧滚动条 `bar_chat` 滚动完全正常；
   - 输入框 `a.input` 选中文字后按 `Ctrl+C` 仍复制输入框内容；
   - 拖选过程中按 `Ctrl+=/-` 缩放或切换会话不崩溃、无残留选区。
5. **思考过程 Markdown 高亮**：展开已完成的「思考过程」，内部 `` `行内代码` ``、`*斜体*`、`**粗体**`、```` ```代码块``` ```` 均正常着色（整体保持暗灰系主次感，不与正式回答抢视觉），且支持拖选复制；流式思考中保持流畅不卡顿。
6. **i18n 检查**：`python tools/gen_i18n.py --check` 通过。
