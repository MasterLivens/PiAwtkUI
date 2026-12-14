# `piGui` 代码审核报告

> **审核范围**：当前工作区未提交改动（`git diff` / 未跟踪文件）+ 全量 `src/*.{c,h}`（约 14.5k 行 C）、`CMakeLists.txt`、`res/assets/default/raw/{ui/main.xml,styles/default.xml}` 及 `tools/`。  
> **Git 基线**：`master @ 0fbe6ca`（含 20 个已修改文件 + 5 个未跟踪文件）。

---

## 一、总览与高优先级结论

本次审核共发现 **35+ 个已核实的实质性缺陷**，按影响面集中在 4 个高风险区域：

1. **未提交改动（`git diff`）中的回归与遗漏**：多选删除后未隐藏多选工具条、`on_project_row_new` 漏改 UAF、缩放后 `follow` 状态被覆盖、`s_lbJump` 重复绑了 3 个处理器、`PIGUI_DELTEST` 编译进正式版等。
2. **内存安全与崩溃风险（Critical）**：`clip.c` 剪贴板位图 4 倍堆溢出、`fonts.c` `str_count == 0` 修复未写回导致死循环 OOM、`chat.c` UTF-8 续字节漏掩码 `& 0x3F` 与截断越界读、`sessions.c` 标题截断跳过 `\0` 越界读、`pi.c` 子进程关闭竞态导致 UAF/崩溃。
3. **命令注入与安全边界**：`pi.c` 的 `cmd.exe /c` 拼接未做元字符转义且引号规则损坏；`app.c`/`util.c` 直接将磁盘加载的翻译文本 `TR(...)` 当作 `snprintf` 格式化串。
4. **明确坏掉的功能逻辑（已验证必现）**：`str_ends_with()` 把后缀倒序比较（导致命令行打开 `.jsonl` 永远失败）、`os_maximize_window()` 拿进程 PID 和 `1` 比较（永远失败）、`pi_send_simple()` 永远返回 `FALSE`、`LANG_VIETNAMESE` 常量写成古吉拉特语 `0x47`、`move_named()` 重名回退丢掉目标目录。

---

## 二、未提交改动专项审核（`git diff`）

> 本次未提交改动主要做了：滚动条移出 `scroll_view` 并接线、多选条按钮自适应对齐、行回调改用 `spath`/`pdir` 防 UAF、缩放耗时埋点等。整体思路清晰、注释详实，但存在以下 **7 个具体问题**：

### 1. [Critical / UAF 遗漏] `on_project_row_new` 仍解引用已释放的 `project_t* ctx`
- **位置**：[app.c](file:///d:/Work/piGui/src/app.c#L2394-L2401)
- **问题**：本次改动把 `on_project_row_click`、`on_row_enter`、`on_row_leave`、`on_cbox_click`、`on_session_row_click`、`on_session_context`、`on_project_context` 全改成了 `ev_project(e)` / `ev_session(e)` 以避免 `catalog_scan()` 释放旧结构体后的悬垂指针，但**漏掉了 `on_project_row_new()`**（行上的 `+` 按钮回调），仍直接 `project_t* p = (project_t*)ctx;` 并访问 `p->dir`。
- **修复**：改为 `project_t* p = ev_project(e);`（`row_prop_path` 会沿 `parent` 向上找到 `prow` 的 `pdir` 属性）。

### 2. [High / UI 回归] `do_delete()` 删除后多选条不隐藏、列表不下移、标题不还原
- **位置**：[app.c](file:///d:/Work/piGui/src/app.c#L3409-L3415)，另见 [app.c](file:///d:/Work/piGui/src/app.c#L3052-L3056)（`undo_last_delete`）、[app.c](file:///d:/Work/piGui/src/app.c#L3264-L3270)（`do_stop`）
- **问题**：
  - `do_delete()` 把原来的 `sel_refresh()` 换成了 `refresh_sidebar_now()`。虽然解决了重建行的问题，但 `sel_refresh()` 里负责的 **隐藏 `s_wSelBar`、`relayout_window()` 回收 34px 高度、恢复顶部 `Sessions (%d selected)` 标题覆写** 全都丢了。在多选模式下点击删除后，多选条会残留在界面上且标题卡在 `Sessions (N selected)`。
  - `do_stop()` 在 `keep_sel == TRUE` 时也只调了 `refresh_sidebar_now()`，未更新 `s_btnSelStop` 的禁用状态。
  - `undo_last_delete()` 同样跳过 `sel_prune()` / `sel_bar_text()`。
- **修复**：这三处都在 `refresh_sidebar_now()` 之前（或之后）同时调用 `sel_refresh()`（或抽出 `sel_ui_sync()` 负责同步工具条显隐/计数/按钮状态/布局）。

### 3. [Medium / 逻辑 Bug] `scale_apply_now()` 恢复 `follow` 状态的代码被立即覆盖
- **位置**：[app.c](file:///d:/Work/piGui/src/app.c#L5768-L5776)
- **问题**：
  ```c
  if (sv != NULL && old_total > 0 && a.chat.total_h > 0) {
    int32_t off = (int32_t)(((int64_t)old_off * a.chat.total_h) / old_total);
    scroll_view_set_offset(sv, 0, off);
  }
  a.chat.follow = old_follow;
  chat_follow_note(); /* 内部立即执行 a.chat.follow = chat_at_bottom(&(a.chat)); */
  ```
  `a.chat.follow = old_follow;` 紧接着就被 `chat_follow_note()` 覆盖了。而且若缩放前用户在底部（`old_follow == TRUE`），按比例换算 `old_off * new_total / old_total` 在 `sv->h` 随后变化或取整误差下往往不等于 `new_total - sv->h`，反而会意外断开跟底。
- **修复**：若 `old_follow` 为 `TRUE`，直接 `chat_scroll_to_bottom(&(a.chat))` 并保持 `a.chat.follow = TRUE`；否则才按比例恢复 `off` 并 `update_jump_hint()`。

### 4. [Medium / 重复绑定与过时查找] `s_lbJump` 绑定了 3 次事件处理器
- **位置**：[app.c](file:///d:/Work/piGui/src/app.c#L4878-L4898)、[app.c](file:///d:/Work/piGui/src/app.c#L6246-L6253)、[app.c](file:///d:/Work/piGui/src/app.c#L6393)
- **问题**：新增了 `on_jump_to_bottom()` 并在 `cache_layout_widgets()` 中同时挂到 `EVT_POINTER_DOWN` 和 `EVT_CLICK`，但原有的 `on_jump_click()` 仍在 `app_open()` 第 6393 行挂在 `EVT_POINTER_DOWN` 上，功能完全重复。另外第 6386 行调试日志仍用 `widget_lookup(a.sv_chat, "scroll_bar", FALSE)`，滚动条移出后永远打印 `(无)`，应改用 `sv_bar_of(a.sv_chat)`。
- **修复**：合并 `on_jump_click` 与 `on_jump_to_bottom`，只在 `app_open()` 绑定一次。

### 5. [Medium / 内存泄漏] 本次新增代码中多处泄漏 `env_get()` 返回值
- **位置**：
  - [app.c](file:///d:/Work/piGui/src/app.c#L6373)：`if (env_get("PIGUI_BARDRAG") != NULL)` 未 `TKMEM_FREE`。
  - [app.c](file:///d:/Work/piGui/src/app.c#L4995-L5005)（`bar_drag_test_timer`）：当 `bar == NULL || vh <= 0` 时未释放 `v`。
  - [app.c](file:///d:/Work/piGui/src/app.c#L5997-L6002)（`sel_test_timer`）：当 `sv == NULL` 且 `needle != NULL` 时直接 `return` 泄漏 `needle`。

### 6. [Medium / 安全与发布风险] `PIGUI_DELTEST` 无确认直接删会话，且测试钩子编入正式版
- **位置**：[app.c](file:///d:/Work/piGui/src/app.c#L5950-L5974)、[app.c](file:///d:/Work/piGui/src/app.c#L6448-L6468)
- **问题**：`PIGUI_DELTEST=<子串>` 会在启动 6 秒后跳过确认框直接把匹配路径的会话全部移走；且整批 `PIGUI_*TEST` 定时器都没有 `#ifdef PIGUI_ENABLE_TEST_HOOKS` 隔离，直接随发布版二进制分发。
- **建议**：所有自动点击/自动删除类测试钩子用编译宏隔离，正式发布构建关闭。

### 7. [Low / 其他现有 bug] `picker_rebuild()` 每次过滤都泄漏 `pick_ctx_t` 直至耗尽上限
- **位置**：[app.c](file:///d:/Work/piGui/src/app.c#L692-L714)
- **问题**：`picker_rebuild()` 重建按钮前调用了 `chat_destroy_rows(s_pick_sv)` 但**未调用 `pick_ctxs_free()`**。用户在选择框输入过滤词时，每敲一个字就追加一批 `pick_ctx_t`，一旦达到 `MAX_PICK_CTX`，`pick_ctx_new()` 返回 `NULL`，所有条目点击静默失效。

---

## 三、全量代码库审核（按严重级别）

### Critical（必须优先修复）

#### C1. `bitmap_from_hbitmap()` 4 倍堆缓冲区溢出 + 未初始化 `BITMAPINFO`
- **位置**：[clip.c](file:///d:/Work/piGui/src/clip.c#L328-L350)
- **根因**：
  1. `bi.bmiHeader.biBitCount = 32`（每像素 4 字节），`GetDIBits` 会写入 `bm.bmWidth * 4 * bm.bmHeight` 字节；但第 328 行写成 `stride = (size_t)((bm.bmWidth + 3) / 4) * 4;`（按 1 字节/像素算），只分配了约 1/4 大小，调用 `GetDIBits` 必然发生 **3 倍长度的堆溢出**。
  2. `BITMAPINFO bi` 未零初始化，栈上垃圾值留在 `biSizeImage`/`biClrUsed` 等字段中。
  3. 第 332 行把 `buf` 头部清零后从未将 `bi.bmiHeader` 拷入 `buf`，导致后续 `bitmap_from_dib(buf, ...)` 因 `biSize == 0` 必然失败。
- **修复**：校验宽高上限（如 `<= 16384`），`stride = (size_t)bm.bmWidth * 4`，`memset(&bi, 0, sizeof(bi))`，检查 `dc != NULL`，并在调用 `bitmap_from_dib` 前 `memcpy(buf, &bi.bmiHeader, sizeof(BITMAPINFOHEADER))`。

#### C2. `fb_init_glyphs()` 修正 `str_count == 0` 未写回 `g->str_count`，可致死循环 OOM 崩溃
- **位置**：[fonts.c](file:///d:/Work/piGui/src/fonts.c#L1437-L1446)
- **根因**：第 1441 行 `if (sc == 0 && g->next_glyph == NULL) sc = 1;` 只改了局部变量 `sc`，当 `sp + sc <= glyphs->str_length` 时没有写回 `g->str_count`，`g->str_count` 仍为 `0`。如注释所述，这会让 AWTK 行解析器死循环无限 realloc 直至 OOM 崩溃。
- **修复**：在第 1441 行同时写回 `g->str_count = (uint16_t)sc;`。

#### C3. `mdu8_cp()` 漏写 `& 0x3F` 导致所有非 ASCII 码点解码错误 + 截断 UTF-8 堆越界读
- **位置**：[chat.c](file:///d:/Work/piGui/src/chat.c#L339-L349)、[chat.c](file:///d:/Work/piGui/src/chat.c#L515-L530)
- **根因**：
  1. `mdu8_cp` 所有续字节都没做 `& 0x3F`（例如 `'中'` `U+4E2D` 会被解成 `0x6EAD`，`'😀'` `U+1F600` 解成 `0x9F680`），导致 `md_wide()` 判宽错乱、Markdown 富文本段落的中日韩/emoji 断行全部失准。
  2. 遇到串尾截断字节 `>= 0x80` 时 `mdu8_cp` 回退返回 `c`（`>= 0x80`），`mdu8_len(c)` 返回 `2`，导致 `j = i + 2 > n`，第 529 行 `memcpy(tmp, txt + i, j - i)` 越界读堆内存。
- **修复**：续字节加 `& 0x3F` 并校验 `(s[i + k] & 0xC0) == 0x80`；让解码函数直接输出消耗字节数（非法/截断返回 1），保证 `j <= n`。

#### C4. 截断 UTF-8 跳过 `\0` 终止符导致堆越界读（3 处）
- **位置**：
  - [sessions.c](file:///d:/Work/piGui/src/sessions.c#L225-L236)（`parse_session_head`）
  - [chat.c](file:///d:/Work/piGui/src/chat.c#L142-L151)（`append_capped`）
  - [chat.c](file:///d:/Work/piGui/src/chat.c#L748-L753)（`md_cut_cell`）
- **根因**：三处都仅凭首字节判断 UTF-8 长度（2/3/4）就直接 `i += len` / `p += step`，未检查中间是否已遇到 `\0`。若字符串末尾是截断的多字节序列，指针会直接越过 `\0` 继续扫描和拷贝堆外内存。
- **修复**：先检查剩余字节数（或逐字节确认续字节非 `\0` 且满足 `(b & 0xC0) == 0x80`），否则按 1 字节步进。

#### C5. `pi.c` 子进程启动存在命令注入与 `cmd.exe /c` 引号截断 Bug
- **位置**：[pi.c](file:///d:/Work/piGui/src/pi.c#L78-L79)、[pi.c](file:///d:/Work/piGui/src/pi.c#L112-L113)、[pi.c](file:///d:/Work/piGui/src/pi.c#L144-L145)
- **根因**：`build_command_line()` 把 `pi_cmd` 和包含会话路径的 `extra_args`（如 `--session "<path>"`）直接拼进 `"%s" /c "%s" --mode rpc%s%s`。一方面未对 `cmd.exe` 元字符（`& | ^ % ! > < "`）做转义，存在命令注入；另一方面 `cmd.exe /c` 在首尾都是 `"` 时会剥掉最外层一对引号，导致带引号路径的参数直接启动失败。
- **修复**：尽量绕过 `cmd.exe` 直接启动目标可执行文件；必须走 `cmd.exe` 时改用 `/s /c ""...""` 包裹外层，并对参数做严格的 Windows 命令行及 `cmd` 元字符转义。

#### C6. `pi_stop()` / `pi_destroy()` 存在 Use-After-Free 与已销毁 `CRITICAL_SECTION` 崩溃
- **位置**：[pi.c](file:///d:/Work/piGui/src/pi.c#L247-L305)、[pi.c](file:///d:/Work/piGui/src/pi.c#L559-L599)
- **根因**：`pi_stop()` 终止 `pi` 后仅等待 `reader_thread` 最多 2000ms，超时后照样关闭句柄，`pi_destroy()` 随即销毁 `cs_queue`/`cs_write` 并释放 `pi`。若 `pi` 派生了继承 `h_stdout_write` 的孙子进程（如工具执行或经由 `cmd.exe`），`ReadFile` 会阻塞超过 2 秒，线程仍在运行并访问已释放的 `pi` 与临界区。
- **修复**：使用 Windows Job Object（`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`）连同孙子进程一并清理；停止时先 `CancelIoEx(pi->h_stdout_read, NULL)` 再无超时等待 `reader_thread` 退出后才释放 `pi`。

---

### High（高优先级缺陷）

| 编号 | 位置 | 缺陷描述与影响 | 修复建议 |
|---|---|---|---|
| **H1** | [util.c](file:///d:/Work/piGui/src/util.c#L1415-L1431) | `str_ends_with()` 把 `text[tl - sl]`（正序）与 `suffix[sl - 1]`（倒序）比较，导致 `str_ends_with(x, ".jsonl")` 永远返回 `FALSE`，命令行直接打开 `.jsonl` 会话完全失效。 | 改为 `ascii_ieq(text + (tl - sl), suffix)`。 |
| **H2** | [util.c](file:///d:/Work/piGui/src/util.c#L1073-L1094) | `os_maximize_window()` 传 `(LPARAM)1`，而回调 `pigui_enum_window` 用 `pid != (DWORD)(size_t)lparam` 匹配 PID，永远找不到 PID=1 的窗口，最大化永远失败。 | 通过结构体指针传递 `{ pid, maximize, found }`。 |
| **H3** | [pi.c](file:///d:/Work/piGui/src/pi.c#L454-L516) | `pi_send_simple()` 调 `pi_send(pi, cmd, NULL) != NULL`，而 `id_prefix == NULL` 时 `pi_send()` 即使写成功也返回 `NULL`，导致 `pi_send_simple()` 永远返回 `FALSE`。 | 抽出返回 `bool_t` 的 `pi_send_impl(..., char** out_id)`。 |
| **H4** | [sessions.c](file:///d:/Work/piGui/src/sessions.c#L521-L538) | `move_named()` 重名生成 `~N` 后缀时丢掉了 `dstDir`，文件会被移到当前工作目录而不是回收站/目标目录。 | 用 `path_join(dstDir, alt)` 拼回目标目录。 |
| **H5** | [coloremoji.c](file:///d:/Work/piGui/src/coloremoji.c#L354-L401) + [fonts.c](file:///d:/Work/piGui/src/fonts.c#L1317-L1375) | `ce_fill_glyph` 借用缓存指针 `it->rgba`；当缓存达到 `CE_CACHE_MAX(700)` 触发 LRU 淘汰并 `TKMEM_FREE(slot->rgba)` 时，仍在 `fb_init_glyphs` 中或 AWTK 渲染中的旧 glyph 指向已释放内存（UAF）。 | 为 emoji glyph 分配独立拷贝并配 `destroy_glyph`，或延迟释放淘汰项。 |
| **H6** | [coloremoji.c](file:///d:/Work/piGui/src/coloremoji.c#L25) / [L397](file:///d:/Work/piGui/src/coloremoji.c#L397) + [fonts.c](file:///d:/Work/piGui/src/fonts.c#L1214) | `CE_MAX_SIDE` 为 400，但 `g->pitch` 是 `uint8_t`；宽度 `>= 256` 时发生截断回绕（如 257→1），分配缓冲区过小导致渲染越界读。 | 将 `CE_MAX_SIDE` 上限改为 `255`。 |
| **H7** | [coloremoji.c](file:///d:/Work/piGui/src/coloremoji.c#L178-L186) | FreeType `bm->pitch < 0` 时 `bm->buffer` 已指向最低地址，`src += (rows - 1) * pitch` 向前越界读堆内存。 | `pitch < 0` 时从 `bm->buffer` 按 `-pitch` 逐行倒序拷贝。 |
| **H8** | [clip.c](file:///d:/Work/piGui/src/clip.c#L218-L274) + [L291-L313](file:///d:/Work/piGui/src/clip.c#L291-L313) | `bitmap_from_dib` 四处问题：① `BITMAPINFOHEADER + BI_BITFIELDS` 像素偏移漏加 12 字节；② `CF_DIBV5`/`V4` 掩码位置应从偏移 40 读而非 `mem + hdr`；③ 16bpp 绿掩码错写成 `0x003Eu`（应为 `0x03E0u`）；④ 调色板未校验 `idx < clr_used`；⑤ 第 291 行 `bitmap_unlock_buffer(b)` 之后第 295-313 行仍读写 `dst`。 | 修正偏移/掩码/边界校验，并将 `bitmap_unlock_buffer(b)` 移到 32bpp 修正循环之后。 |
| **H9** | [pi.c](file:///d:/Work/piGui/src/pi.c#L469) / [L503](file:///d:/Work/piGui/src/pi.c#L503) | `cJSON_PrintUnformatted()` 用 `malloc` 分配，却用 `TKMEM_FREE`（经由 `awtk.dll`）释放，跨分配器/跨 DLL 堆不匹配风险。 | 改用 `cJSON_free(text)`。 |
| **H10** | [util.c](file:///d:/Work/piGui/src/util.c#L79-L86)、[pi.c](file:///d:/Work/piGui/src/pi.c#L232) / [L262](file:///d:/Work/piGui/src/pi.c#L262)、[model.c](file:///d:/Work/piGui/src/model.c#L41)、[sessions.c](file:///d:/Work/piGui/src/sessions.c#L136) / [L159](file:///d:/Work/piGui/src/sessions.c#L159)、[clip.c](file:///d:/Work/piGui/src/clip.c#L383-L395) | 多处直接用 `p = TKMEM_REALLOC(p, ...)` 未判空且未防 `size_t` 乘法/加法溢出，OOM 时泄漏旧指针并立即空指针解引用；`reader_thread` 单行无上限。 | 先赋临时指针再判空，增加溢出检查与单行长度上限。 |
| **H11** | [pi.c](file:///d:/Work/piGui/src/pi.c#L174) / [L490](file:///d:/Work/piGui/src/pi.c#L490) / [L538](file:///d:/Work/piGui/src/pi.c#L538) / [L562](file:///d:/Work/piGui/src/pi.c#L562) | 数据竞争与过早派发退出事件：`queue_push` 在锁外读 `q_count`；`pi_stop` 在 `cs_write` 锁外关 `h_stdin_write`；`volatile bool_t alive` 非原子；`pi_pump` 单次达 `max` 条时队列尚有残留就提前发 `__process_exit`。 | 统一加锁/改用原子操作，仅在 `!alive && queue_empty` 时派发退出。 |
| **H12** | [util.c](file:///d:/Work/piGui/src/util.c#L194) / [L219](file:///d:/Work/piGui/src/util.c#L219) / [L251](file:///d:/Work/piGui/src/util.c#L251) / [L485](file:///d:/Work/piGui/src/util.c#L485) / [L1312](file:///d:/Work/piGui/src/util.c#L1312)、[sessions.c](file:///d:/Work/piGui/src/sessions.c#L166)、[clip.c](file:///d:/Work/piGui/src/clip.c#L81-L89) | Windows 上对 UTF-8 路径使用 ANSI 版 `fopen`/`stat`/`GetModuleFileNameA`/`getenv`，遇到中文用户名或非 ASCII 路径时资源目录查找、会话解析、日志和剪贴板贴图均会失败。 | 统一通过 `win_utf8_to_utf16` + `_wfopen` / `_wstat64` / `GetModuleFileNameW` / `env_get()` 处理。 |
| **H13** | [util.c](file:///d:/Work/piGui/src/util.c#L925-L934)、[app.c](file:///d:/Work/piGui/src/app.c#L1754) / [L2683](file:///d:/Work/piGui/src/app.c#L2683) 等 | 将磁盘加载的 `res/i18n/*.txt` 翻译串直接作为 `tk_snprintf`/`sb_appendf` 格式化串（含无参调用如 `TR("Just now")`、`TR("running")`），翻译文件一旦误含 `%` 会崩溃或读栈内存。 | 无参调用改 `tk_snprintf(out, sz, "%s", TR(...))`；带参翻译在加载时校验格式占位符与英文原串一致。 |
| **H14** | [fonts.c](file:///d:/Work/piGui/src/fonts.c#L79) / [L278-L285](file:///d:/Work/piGui/src/fonts.c#L278-L285) / [L444-L499](file:///d:/Work/piGui/src/fonts.c#L444-L499) / [L956-L990](file:///d:/Work/piGui/src/fonts.c#L956-L990) | TTF/TTC 解析中 `cov_gid`、`cov_has0` 缺少 `fc->end` 边界检查，`cov_find_table`/`sfnt_extract` 未防 `uint32_t` 偏移/总长溢出，畸形字体文件可导致越界读或堆溢出。 | 补全 `fc->end` 边界检查，使用 `uint64_t` 累加长度并校验 `off <= size && len <= size - off`。 |
| **H15** | [chat.c](file:///d:/Work/piGui/src/chat.c#L229) / [L548-L558](file:///d:/Work/piGui/src/chat.c#L548-L558) | `MD_MAX_PIECE` 固定 64，宽屏下中文富文本行（每字 1 piece）极易超过 64 字，超出部分静默丢字。 | 满 64 时主动折行或合并同样式相邻 piece / 动态扩容。 |

---

### Medium（中优先级缺陷）

1. **资源与句柄泄漏**：
   - [pi.c](file:///d:/Work/piGui/src/pi.c#L66) / [L75-L80](file:///d:/Work/piGui/src/pi.c#L75-L80) / [L340-L445](file:///d:/Work/piGui/src/pi.c#L340-L445)：`build_command_line` 泄漏 `profile` 和 `custom`；`pi_start` 泄漏 `log_path`，错误分支泄漏 `describe` 和管道句柄，`CreateThread` 返回值未检查。
   - [util.c](file:///d:/Work/piGui/src/util.c#L340-L345)（`app_state_dir` 每次调用泄漏 `base`）、[sessions.c](file:///d:/Work/piGui/src/sessions.c#L93-L98)（`catalog_free` 未释放 `c->root`）、[i18n.c](file:///d:/Work/piGui/src/i18n.c#L319)（泄漏 `env`）、[style_scale.c](file:///d:/Work/piGui/src/style_scale.c#L122)（泄漏 `env_get`）、[coloremoji.c](file:///d:/Work/piGui/src/coloremoji.c#L305) / [L505-L539](file:///d:/Work/piGui/src/coloremoji.c#L505-L539)、[chat.c](file:///d:/Work/piGui/src/chat.c#L107) / [L269](file:///d:/Work/piGui/src/chat.c#L269) / [L274](file:///d:/Work/piGui/src/chat.c#L274)、[fonts.c](file:///d:/Work/piGui/src/fonts.c#L150) / [L1635](file:///d:/Work/piGui/src/fonts.c#L1635) / [L1871](file:///d:/Work/piGui/src/fonts.c#L1871) / [L2148](file:///d:/Work/piGui/src/fonts.c#L2148)（系统性泄漏 `env_get()` 返回串）。
2. **`pi_send()` 未处理管道部分写（Partial Write）**：[pi.c](file:///d:/Work/piGui/src/pi.c#L497) 单次 `WriteFile` 未循环写完 `len + 1` 字节，发送带 base64 图片的大消息可能截断 JSONL 帧。
3. **`i18n.c` 越南语语言 ID 写错 + 加载失败清空现有翻译**：
   - [i18n.c](file:///d:/Work/piGui/src/i18n.c#L309)：`0x47` 是 `LANG_GUJARATI`，越南语 `LANG_VIETNAMESE` 应为 **`0x2a`**。
   - [i18n.c](file:///d:/Work/piGui/src/i18n.c#L133-L165)：`load_table()` 先清空 `s_entries` 再加载，加载失败后当前语言翻译表变空。
4. **`util.c` 多处 Win32 底层缺陷**：
   - [util.c](file:///d:/Work/piGui/src/util.c#L586-L659)（`os_gl_probe`）：在销毁 GL 上下文之后读取 `glGetString()` 指针（可能 UAF），且泄漏 `opengl32.dll`/`gdi32.dll` 句柄。
   - [util.c](file:///d:/Work/piGui/src/util.c#L378-L382)（`log_write_raw`）：同步 `WriteFile` 同时传 `NULL, NULL`（违反 Win32 API 约定）。
   - [util.c](file:///d:/Work/piGui/src/util.c#L737-L772) / [L856-L888](file:///d:/Work/piGui/src/util.c#L856-L888)：崩溃/信号处理器内拿锁、调 `printf`/`fflush` 和 `LoadLibraryA("psapi.dll")`，极易在崩溃瞬间死锁。
   - [util.c](file:///d:/Work/piGui/src/util.c#L1284-L1291)（`base64_encode` 有符号 `int32_t` 溢出）、[util.c](file:///d:/Work/piGui/src/util.c#L1306-L1329)（`file_read_all` 未写末尾 `\0`）。
5. **渲染与排版细节缺陷**：
   - [coloremoji.c](file:///d:/Work/piGui/src/coloremoji.c#L422-L425)：`ce_get_vmetrics` 把 26.6 定点数 `height` 与像素值 `ascent - descent` 直接相减，导致 `line_gap` 虚高。
   - [chat.c](file:///d:/Work/piGui/src/chat.c#L749-L752)：`md_cut_cell` 把剩余整串传给 `utf8_disp_width(p)`，导致表格单元格截断宽度减半。
   - [chat.c](file:///d:/Work/piGui/src/chat.c#L402-L411) / [L952-L981](file:///d:/Work/piGui/src/chat.c#L952-L981)：`md_measure` 复用隐藏 label 未更新 `base` 样式且结束时未销毁（每条 assistant 消息泄漏最多 6 个隐藏子控件）。
   - [chat.c](file:///d:/Work/piGui/src/chat.c#L1138-L1147) & [fonts.c](file:///d:/Work/piGui/src/fonts.c#L1261-L1270)：判空前解引用指针；`chat_layout` 第 1146 行回退宽度被第 1147 行立即覆盖。
   - [sessions.c](file:///d:/Work/piGui/src/sessions.c#L486)：跨盘移动回退 `CopyFileW(..., FALSE)` 会静默覆盖目标文件。

---

### Low（低优先级与工程可维护性）

1. **单文件过大（架构债）**：[app.c](file:///d:/Work/piGui/src/app.c) 已达 **6,681 行**，混杂了主流程、多 worker 管理、侧栏与多选/撤销、对话框、缩放、右键菜单以及大量 `PIGUI_*` 测试定时器。建议按职责拆分模块（如 `sidebar.c`、`dialogs.c`、`workers.c`、`test_hooks.c`）。
2. **`CMakeLists.txt` 默认选项与实际依赖不一致**：[CMakeLists.txt](file:///d:/Work/piGui/CMakeLists.txt#L25-L26) 默认 `AWTK_FONT_LOADER="stb"`、`AWTK_TEXT_SHAPING="no_text_shaping"`，但后面强依赖 FreeType，不手动传参配置易与 `awtk.dll` 产生 ABI 错位。
3. **细节瑕疵**：
   - [util.c](file:///d:/Work/piGui/src/util.c#L1115)：`CoInitializeEx` 返回 `S_FALSE` 时未配对 `CoUninitialize`；[L1170](file:///d:/Work/piGui/src/util.c#L1170) / [L1196](file:///d:/Work/piGui/src/util.c#L1196) 函数指针漏 `WINAPI`；[L801](file:///d:/Work/piGui/src/util.c#L801) `0xC0000096` 是特权指令不是整数溢出（`0xC0000095`）。
   - [clip.c](file:///d:/Work/piGui/src/clip.c#L422-L432)（`GlobalLock` 返回 `NULL` 仍 `GlobalUnlock`）、[L499-L519](file:///d:/Work/piGui/src/clip.c#L499-L519)（`clip_pick` 边界 1 wchar 越界、`out == NULL` 泄漏、根目录双反斜杠）。
   - [i18n.c](file:///d:/Work/piGui/src/i18n.c#L184-L204)（`i18n_lang_label` 与 `i18n_current_label` 共用静态缓冲自覆盖）。
   - [sessions.c](file:///d:/Work/piGui/src/sessions.c#L574)（`proj` 回退 `"?"` 是 Windows 非法路径字符）。
   - [chat.c](file:///d:/Work/piGui/src/chat.c#L115-L117)（`layout_debug_dump` 把 `wchar_t*` 当 `const char*` 打印）。
   - [fonts.c](file:///d:/Work/piGui/src/fonts.c#L131)（检查 `>= 12` 却读到偏移 16）、[L1337](file:///d:/Work/piGui/src/fonts.c#L1337)（`total == 0` 漏 `glyphs_deinit`）、[L2236-L2243](file:///d:/Work/piGui/src/fonts.c#L2236-L2243)（`start` 恒 0）。

---

## 四、建议修复顺序

1. **提交当前工作区前先修**：`on_project_row_new` UAF、`do_delete`/`do_stop`/`undo_last_delete` 补回 `sel_refresh` 同步、`scale_apply_now` 的 `follow` 恢复逻辑、`s_lbJump` 去重、`env_get` 泄漏。
2. **立即修的崩溃/溢出项**：`clip.c:bitmap_from_hbitmap`（4x 堆溢出）、`fonts.c:fb_init_glyphs`（`g->str_count` 写回）、`chat.c:mdu8_cp`（`& 0x3F` 与越界读）、3 处 UTF-8 截断越界读、`pi.c` 停止竞态与命令注入。
3. **顺手修的必现功能 Bug**：`str_ends_with`、`os_maximize_window`、`pi_send_simple`、`move_named`、`LANG_VIETNAMESE (0x2a)`、`cJSON_free`、`picker_rebuild`。
