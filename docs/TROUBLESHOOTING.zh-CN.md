# 排查与踩坑

启动日志、没有 OpenGL 的机器、排版坑、缺字，以及改代码前要看的那张清单。

构建与运行：[BUILDING.zh-CN.md](BUILDING.zh-CN.md)。架构：[INTERNALS.zh-CN.md](INTERNALS.zh-CN.md)。产品介绍：[README.zh-CN.md](../README.zh-CN.md)。English: [TROUBLESHOOTING.md](TROUBLESHOOTING.md).


## Contents

- [出问题先看日志（每次启动都会写）](#logs)
- [没有 OpenGL 的机器（没显卡驱动 / 远程桌面 / 虚拟机）](#no-opengl)
- [排版踩过的坑（都是真崩过 / 真错位过的）](#layout-traps)
- [缺字形 / 乱码怎么处理](#missing-glyphs)
- [踩过的坑（改代码前先看）](#gotchas)

<a id="logs"></a>

## 出问题先看日志（每次启动都会写）

双击打不开、一闪而退、换台机器不行……屏幕上什么都落不下，所以**每次启动都往文件里写一份日志**：

- 位置：优先 `pigui.exe` 旁边的 `pigui.log`；那个目录不可写就退到 `%LOCALAPPDATA%\piGui\pigui.log`，
  再退到 `%TEMP%\piGui\pigui.log`。「关于」页顶部也写着当前用的路径。
- 里面有什么：命令行参数、Windows 版本、CPU、DPI、资源目录、**实际加载的是哪份 AWTK**
  （`步骤：实际加载的 AWTK = ...\awtk.dll`，两边渲染器拿混时只有这行能看出来）、
  **走的哪个渲染后端**（`步骤：渲染后端 = gl3（GPU/OpenGL）`）、探到的 OpenGL 版本、字体从哪几个文件来、
  会话目录和会话数、pi 找没找到（没找到会写清楚为什么）、pi 启动命令、AWTK 自己打的日志
  （GL 初始化、字体加载等）——因为钩了 `log_set_hook`，AWTK 内部的也进来。
- 崩了会额外写：异常代码 + 中文解释、读/写/执行和目标地址、出事指令所在 `模块 + 偏移`，
  再把栈上扫到的返回地址逐条列成 `模块 + 偏移`（最多 20 条）。
  把整个日志发回来就能定位：`sh tools/resolve.sh pigui.log`。
  发布版编译时带 `-g`（CMakeLists 里），所以 `pigui.exe` 的偏移能直接落到 `文件:行`；
  没有行号信息的（比如 `awtk.dll`）退到最近的符号名。
- 开关：`PIGUI_NOLOG=1` 不写文件；`PIGUI_LOG=<路径>` 指定路径；
  `PIGUI_CRASH_TEST=1` 故意崩一次，用来看崩溃现场全不全（只有开发者会用）。
- 每行写完就 `FlushFileBuffers`，所以崩在下一步也留得住前一步。
- 代码在 `src/util.c`：`app_log_open` / `app_log_install` / `log_hook` / `log_exc_filter` / `log_stack_scan`。
  它们在 `tk_init()` **之前**就装好，所以别在里调用 AWTK 的时间/文件系统接口——
  实测 `time_now_ms()`（`stm_now_ms`）在 tk_init 前调会打空指针，现象就是双击闪退（`0xC0000409`）。
  日志时间戳是自己 `GetLocalTime()` 取的。

<a id="no-opengl"></a>

## 没有 OpenGL 的机器（没显卡驱动 / 远程桌面 / 虚拟机）

现象：双击一闪而退，屏幕上什么都没有。日志里长这样（真实案例）：

```
[STEP ] 步骤：开始初始化 AWTK
[STEP ] !!! 崩了：异常代码 0xC0000005（访问违规…）
[STEP ] !!! 操作=执行 目标地址=0x0
[STEP ] !!! 栈里第 1 个可能是返回地址：awtk.dll + 0x33EF88   ->  nanovg_plus_gl.c
```

原因：AWTK 的渲染器是 GPU 的（nanovg_plus + OpenGL3）。没显卡驱动时 Windows 会给
GDI Generic 的 OpenGL 1.1，上下文能建起来，但 GL3 那批函数（`glGenVertexArrays` 之类）
指针是 0 —— 一调用就是“执行地址 0”的访问违规。所以不是 pi 没装（根本还没走到 pi）。

现在：`tk_init` 之前先用裸 WGL 探一下 OpenGL，把版本 + 显卡串写进日志
（`步骤：这台机器的 OpenGL = 4.6（Intel(R) UHD Graphics / Intel…）`），
然后交给渲染后端：GL 后端自己再探一遍，不够就不用它，直接上软件后端（见 [渲染后端](INTERNALS.zh-CN.md#rendering-backends)）。
两个后端 dll 都不在才弹窗 + 日志退出，不再崩。
相关开关：`AWTK_GL_MIN=x.y` 改 GL 后端的要求（`=9.9` 逼自己走软渲染，`=0` 则拿到 GL 1.1 也硬试 GPU）；
`AWTK_BACKEND=gl3` 只允许 GPU 后端（探不过就报错退出，不会默默换 CPU）；
`PIGUI_NO_MSGBOX=1` 不弹窗。代码在 `src/util.c` 的 `os_gl_probe` / `os_message_box`，
以及 AWTK 子模块 `src/base/awtk_backend.c` 的 `awtk_backend_gl_probe`。

<a id="layout-traps"></a>

## 排版踩过的坑（都是真崩过 / 真错位过的）

- **点历史记录窗口就没了**（内存从 270MB 涨到几个 G 再崩）：AWTK `line_parser_next_impl`
  在「可用宽度比本行第一个字符还窄」时一次都不前进，`line_size` 恒为 0，
  外层 `line_parser_init` 的 `while (index < size)` 死循环，每轮还往行号数组 `realloc` 追加一个元素。
  行内排版把笔迹推到接近右边缘时正好踩到（剩余宽度只剩 1~2px）。
  上游修：解析器保证每行至少前进一个字符（AWTK `a217577`）；
  本地也兜底：`md_line_flush` 里分段可用宽度不够时按整段实测宽度给足。
- **字模映射对不齐**（例：`glyph=9 str=9 sum(str_count)=11 nr=6`）：回退链拼接各成员 `init_glyphs`
  的结果时 `Σ glyph.str_count` 和 `glyphs->str_length` 会不一致（HarfBuzz 整形、代理对、彩色 emoji 都会改）。现在先把 `len` 按 `glyphs_init` 自己的算法截到第一个 `\0`，再把 `str_count` / `v2l_maps` / `l2v_maps` 归一化；`PIGUI_GLYPH_CHECK=1` 会按行解析器的走法自检（缺字 / 越界会打日志）。
- **每个中文字之间白空一格**：label 的自适应宽度 = 文本宽 + 左右 margin（默认各 2）+ 1，
  拿它当“这段文字占多宽”就多 5px；中文一个字一个分段就看着一字一散。
  分段 advance 用 `w - margin_left - margin_right - 1`，放置时再补偿左边距（表格列宽同理）。
- **一行中文要几百个 label**（慢）：相邻且同一样式的分段现在合并成一个 label。
- 表格单元格**不做行内样式**：列对齐靠实测像素宽，换样式会让对齐估计不稳。

<a id="missing-glyphs"></a>

## 缺字形 / 乱码怎么处理

AWTK 一个 `font_t` 只用一张 face，缺字形直接画成空白（现象就是“有些字不见了”）。
`src/fonts.c` 的做法：

1. **自己解析字体**（只读文件）：`cmap` format 0/2/4/6/12 判断“这个字体有没有这个码点”，
   `hhea/hmtx + cmap` 取 advance 判断“是不是等宽”。
   注意 **`post.isFixedPitch` 不可靠**：宋体/黑体/MS Gothic 全是 0，只能用度量推
   （中日韩同宽 + 拉丁 `i`/`W` 同宽 → 等宽）。
2. **逐字回退**（见 [逐字回退](INTERNALS.zh-CN.md#glyph-fallback)）：一个 label 里混排中日韩/符号/emoji 都能各用各的 face，
   不需要再按整块切换样式。
3. **兜底剔除**：`fonts_sanitize()` 把**整条链都画不出来**的码点（以及非法 UTF-8）从**显示文本**
   里去掉（发给 pi 的原文不变），debug 日志会带上上下文：
   `隐藏了 N 个字符（非法 UTF8=24 首个缺字=U+05BF 位置=3）上下文=[...]`。
   历史会话里那串 `非法 UTF8=N` 是早期 argv 乱码写进会话文件留下的脏数据，不是新 bug。

排查工具：

```bash
PIGUI_PROBE="乱码文本" ./pigui.exe D:/Work/piGui_scratch   # 逐码点打印覆盖情况
# U+4E2D '中' ui=1 mono=0 sym=-1 monoCJK=1
# U+2713 '✓' ui=0 mono=0 sym=-1 monoCJK=0
```

候选字体清单：`src/fonts.c` 的 `s_ui_candidates[] / s_mono_candidates[] / s_monocjk_candidates[] /
s_sym_candidates[] / s_more_candidates[] / s_emoji_candidates[]`。

<a id="gotchas"></a>

## 踩过的坑（改代码前先看）

- **字号：单位是 100% 基准像素，坑在加载器口径。** XML 样式 / `style_get_int("font_size")` / `font_get_glyph()` 接的是同一个数，
  它表示「倍数 1.0 时的设备像素」—— 但**前提是** `src/main.c` 开了 `font_manager_set_standard_font_size(font_manager(), TRUE)`。
  不开的话加载器把这个数当 ascent+descent，雅黑小 24%、中文和等宽还互相错开。
  放大只准走 `system_info()->font_scale`（`scale_compute()` 里设），自己改字号、或者把 `font_px(基准)` 再套一层 `SC()` 都是双重放大。
- **侧栏时间全是“刚刚”：AWTK 的 `time_now_ms()` 不是墙钟**。它是 `stm_now()`（QPC，自开机的单调计数），
  拿去跟文件 mtime（自 1970 的毫秒）比永远是负的，`format_relative_time` 一夹零就全变“刚刚”。
  现在分开：`now_ms()` 只量“隔了多久”（工具耗时、重连退避），墙钟用 `now_epoch_ms()`
  （`GetSystemTimeAsFileTime` 换算）。
- **日期打成 `1657-11-20`：epoch 毫秒 → FILETIME 少加了 1601→1970**。
  FILETIME 从 1601 年起算，要 `(epoch_ms + 11644473600000) * 10000`，少了就刚好差 369 年；
  而且 `FileTimeToSystemTime` 前要先 `FileTimeToLocalFileTime`，不然是 UTC 日期（差一天）。
- **XML 里的 `place_holder=` 没人读**（这份 AWTK 里根本没这个属性），输入占位提示要用 `tips=`
  （`edit`/`mledit` 的 `WIDGET_PROP_TIPS`，对应 `edit_set_tips`/`mledit_set_tips`）。
- **bash 里 `PIGUI_LANG_PICK=ja start_app en` 这种写法才能传环境变量**：
  写在命令里的 `${2:-}` 展开后会被当成**命令名**（`PIGUI_LANG_PICK=ja: command not found`），
  因为变量前缀必须在解析时就能看到。要动态加 env 就在调用处写 `VAR=x func` 或用 `env "$VAR" cmd`。

- **点「打开」没反应：AWTK 自带的 `file_chooser` 缺资源**。
  `file_chooser_choose_folder()` 要 `folder_chooser` 这份 UI（AWTK 自带的 `res/.../ui/folder_chooser.bin`），
  本程序的 `res/` 里没打进去 → `window_open()` 打不开，**不报错也不弹框**，看上去就是“按了没反应”。
  现在不靠 AWTK 那套：`src/util.c` 里 `os_pick_folder()` 直接用系统对话框
  （`IFileOpenDialog` + `FOS_PICKFOLDERS`，COM 接口走 `lpVtbl`）。
  要点：`CLSID_FileOpenDialog`/`IID_IFileOpenDialog` 要链 `uuid`（CMake 里已加）；
  `GetDisplayName` 拿回来的缓冲用 `CoTaskMemFree` 放；
  这个框是**原生模态**，`Show()` 会停住 AWTK 主循环（所以测试里只能从外部用鼠标/键盘把它关掉，
  `PIGUI_PICK=1` 就是专门用来弹它配合截图的）。
- **给原生对话框输路径，`SendKeys` 无效、坐标对不上是 DPI 闹的**：用 `tools/typeit.exe`（`SendInput`），
  而且它自己必须是 DPI 感知进程（已调 `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`），
  否则 `SetCursorPos`/`ClientToScreen` 会被系统虚化。点不中先用 `--where` 看坐标、`--raise` 拉最前
  （只 `SetForegroundWindow` 会被前台锁定拦住，要点之前模拟一下 Alt）。
- **点「打开」选了一个“还不存在的名字”是不会返稿的**：`FOS_PICKFOLDERS` 只能选磁盘上已有的文件夹，
  名字打错了回车不会有任何反应（框不会关）。写测输时测试用的项目目录要先 `mkdir`。

- **文字“溢出”不是布局错，是没开省略号**：XML 控件上写 `with_ellipses="true"` **没人认**（那是样式里的名字），
  控件属性叫 `ellipses="true"`（`WIDGET_PROP_ELLIPSES`）。`widget_draw_icon_text`（按钮）和
  `label_paint_text` 都是拿 `widget_get_prop_bool(widget, WIDGET_PROP_ELLIPSES, FALSE)` 的。
  没开的话：文字照整条画，盖到旁边的按钮上（看上去就是“附件名从停止按钮后面接着出来”）。
  现在 `lb_session/lb_usage/lb_state/lb_attach/lb_mode` 与 `model`/`thinking` 按钮都加了 `ellipses="true"`。
- **Windows 剪贴板要让 SDL 编上 `UNICODE`**：SDL 2.0.x 的 `SDL_windowsclipboard.c` 里
  `TEXT_FORMAT` 是 `#ifdef UNICODE ? CF_UNICODETEXT : CF_TEXT`，没定义就走 ANSI 码页，
  粘中文进来就是一堆 U+FFFD（GBK 字节被当 UTF-8）。已在
  `third_party/awtk/cmake/third_party_libs.cmake` 给自带的 SDL2 加 `-DUNICODE -D_UNICODE`
  （官方 Windows 构建就是这么编的）。改了 SDL 的编译定义后记得重编 AWTK 并把新的
  `SDL2.dll` 拷到 `build_ft/`（`cmake --build build_ft` 的 POST_BUILD 拷，但没重新链接 exe 时不会跑）。
- **底下那排按钮（模型/思考/附件/清除/附件名）窄窗口 + 大缩放会钻到停止/发送底下**
  （1280 宽 + 1.4 倍就撞上，2.0 倍连模型+思考都塞不下一排）。`relayout_window()` 现在算得出
  须几排：模型/思考到自己那一排（再塞不下就一排变两排），附件那排和停止/发送同排，
  composer 按排数加高（输入框高度不变）；实在塞不下就按“附件名 → 清除按钮 → 附件按钮”顺序隐身
  （Ctrl+V 还能用）。看排数：`PIGUI_LAYOUT_DEBUG=1`。
- **MSYS/MinGW 下的 `argv` 里的中文不是 UTF-8**（启动时按 ANSI 码页解的），`MultiByteToWideChar(CP_UTF8, ...)`
  直接失败。pigui 自己用 `argv_utf8()`（`CommandLineToArgvW`），`tools/setclip.c` 也一样要重拿一遍
  —— 不然测试工具看着“成功”，实际上剪贴板里是垃圾，白排查半天 SDL。

- **别给自己写解析器**：以前自研的 `md_parse` 会把段内换行拼掉、表格当普通段落，列表和表格看着就是“内容全乱”。
  换 md4c 后要把旧的 `md_parse` 删干净 —— 它和 md4c 的 `md_parse(text, size, parser, ud)` **同名冲突**
  （链接期不报，编译期直接 conflicting types）。
- **表格里的空格补齐别按字符数**：见 [Markdown 渲染（md4c）](INTERNALS.zh-CN.md#markdown)，用实测像素宽。

- **运行时缩放绝对不能换主题**（`assets_managers_set_theme()` / `assets_manager_set_theme()` / `widget_set_theme()`）：
  它们都会 `assets_manager_clear_all_cache()`（连 style 缓存一起清），`assets_manager_set_theme` 还会
  `font_managers_unload_all()`。样式数据被释放、字体回退链被摘掉，而活着的控件 `widget->style_data`
  还指着旧对象 → **连续缩放二十来次必崩**（`0xC0000005`，栈在 `widget_get_style_int ← theme_str_value_from
  ← theme_str_int ← widget_update_style`，即某个控件的 `style` 名已经解析不到样式了）。
  `PIGUI_ZOOM=60 PIGUI_MEM=1` 能稳定复现；现在的 `style_scale` 方案连打 81 次、还开着 352 条历史，不崩、内存不涨。
- **`widget_set_style_int()` 走的是不可变样式表**：如果那个 style 名（我们的 `t_md`/`default`…）不在 AWTK 的
  可变样式表里，`style_set_int` 找不到对象就什么都不做（表现：改了没反应）。所以别改共享样式，
  用 `widget_set_style_int(w, ...)`（内部 `widget_ensure_style(w, FALSE)` 给控件建可变副本）或 `widget_set_style(w, s)`。
- **每个控件一份可变样式是有代价的**：`widget_load_style_data` 会把整份样式数组复制一份，所以
  `style_scale_remember` 只记 `font_size`/`line_gap` 两个真正要缩的数值，别把所有数值属性都搬上去。
- **运行时换主题别用 `widget_set_theme()`**：它会 `font_managers_unload_all()` + 清空资源缓存，
  正在使用的字体/样式指针变成野指针 —— 实测几次缩放来回切必崩（段错误在 `load asset default` 之后）。
  正确做法：先销毁绑定旧样式的控件（聊天行），再 `theme_set(theme_load_from_data(xml))`，
  最后 `widget_update_style_recursive(win)` 让现存控件重取字号。
- **普通 `view` 不会发 `EVT_CLICK`**（AWTK 里只有 `button`/`list_item` 这类控件会在按下+抬起时发 click）。
  侧栏行和聊天行都是代码创建的，以前用 `view_create` + `widget_on(EVT_CLICK)` 根本不会触发 →
  “点会话没反应”。现在用 `list_item_create`（它只在“按下且未拖动”时发 click，滚动拖拽不会误触）。
  给 label 做可点区域时用 `EVT_POINTER_DOWN`（如“回到底部”）。
- **DPI 感知必须在建窗口之前声明**：`os_set_dpi_aware()` 要在 `tk_init()` 前调；
  否则 Windows 会按 96dpi 渲染再拉伸（整屏发虚），`GetDpiForWindow` 也永远返回 96，跳屏不会重算字号。
- **`scroll_view` 的 `yoffset` 是正数向下**（取值 `0..virtual_h-h`）：
  以前按“负数向下”写（`sv->h - total`），内容被画到视口下面 → 只要需要滚动就整屏空白
  （打开长会话、鼠标滚轮滚动都表现为“没反应”）。正确写法：滚到底 `scroll_view_set_offset(sv, 0, total_h - h)`，
  判断在底部 `yoffset + h >= total_h - 24`。
- **AWTK 的 XML 里 `x="r-76"`、`y="b-56"` 这类带偏移的表达式不支持**：偏移会被丢掉（变成 `r`/`b`），
  结果按钮会叠在一起看不见。只支持 `c/m/r/b`、绝对值，以及宽高的 `-N`、`N%`。
  主窗口动态布局因此全部放在 `src/app.c` 的 `relayout_window()`；对话框尺寸固定，用绝对坐标。
- **`swprintf` 的 `%s` 在宽字符格式串里按窄字符串处理**（MinGW/MSVC 语义），传 `wchar_t*` 要用 `%ls`，
  否则路径会被截成一个字符。
- **环境变量块必须每条之后只留一个 `\0`**，最后再补一个空串构成双终止；多插一个 `\0`
  会让 node 在 `CSPRNG` 断言处崩溃（退出码 134）。
- **给子进程的环境要去掉继承来的 `PI_*`**，否则内层 pi 会以为自己在托管环境里。
- **不要把系统字体打包进仓库**（雅黑/Consolas 都有授权问题）。仓库只放 AWTK 官方字体当兜底，
  正式字体在启动时从 `C:/Windows/Fonts` 读并注册（见 [字体：运行时读系统字体](INTERNALS.zh-CN.md#system-fonts)）。
- **TTC 里每个 face 的表偏移是“相对整个文件开头”，不是相对那个 face 的开头**；
  把 face 目录拷到新 sfnt 时必须按文件开头取表、并把偏移改成相对新缓冲。
  同时 TTC 头字段顺序是 `tag, version, numFonts, offsets[]`（把 `version` 当成 `numFonts` 会读出 131072）。
  弄错的结枟是“所有字都不见了”（stb 拿到一个没有有效 cmap 的 face）而不是报错。
- **`post.isFixedPitch` 不能用来判断等宽**：宋体/黑体/MS Gothic 都是 0。
  用 `hhea/hmtx` 度量推：中日韩同宽且拉丁 `i`/`W` 同宽。
- **按字节截断字符串会把 UTF-8 半个字切下来**（表现：某些会话标题里出现乱码/方块）。
  截断后要用 `utf8_trim_partial()` 修边界；`sessions.c` 里按码点计数截标题。
- **UI 里尽量用 ASCII（`+ - [ ] * ·`）和中文词**：即使用雅黑，`●▸▾✓✗★↓` 之类符号也不全有，
  缺了就是空白（现在会被 `fonts_sanitize` 剔除，但看起来就是“字掉了”）。
