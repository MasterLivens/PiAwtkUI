# piGui

用 [AWTK](https://github.com/opensourcedtk/awtk) 写的 [pi](https://pi.dev) 编码代理桌面客户端。当前以 Windows + MinGW 为主，
通过 pi 的 JSONL RPC 模式（`--mode rpc`）与 pi 进程通信。

行为参考了 macOS/SwiftUI 的同类项目 `D:\Work\Pie`（PiCode）。

## 功能

- **会话侧栏**：按项目（cwd）分组扫描 `~/.pi/agent/sessions`，显示会话标题（首条用户消息）、相对时间，
  点击打开会话，点击项目名折叠/展开，顶部有过滤框。
- **会话区**：用户消息（右侧气泡）、助手消息（Markdown 分块 + 代码块等宽字体 + 保留缩进）、
  思考项（可点击展开）、工具调用（可点击展开看输入/结果、显示耗时与状态）、系统消息（压缩、错误等）。
- **输入区**：多行输入，Enter 发送 / Shift+Enter 换行，模型与思考等级按钮（弹出带过滤的选择器），停止 / 发送。
- **扩展 UI**（`extension_ui_request`）：`confirm` / `input` / `editor` / `select` 弹窗并回 `extension_ui_response`；
  `notify`（进会话区）、`setStatus`（按 `statusKey` 合并显示在侧栏底部）、`setTitle`、`setWidget`、`set_editor_text`。
- **窗口**：可自由缩放、支持 Windows 标准最大化/还原；启动后默认最大化（`--no-max` 关闭）。
  所有布局在 `relayout_window()` 里按当前窗口尺寸重算。

## 构建

依赖：CMake + Ninja + w64devkit（gcc），以及已经编译好的 AWTK（MinGW）。

```sh
# AWTK（只需一次）
cd /d/Work/AWTK/awtk-master && scons mingw   # 产物在 build_mingw/

# piGui
cd /d/Work/piGui
cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

构建会把 `awtk.dll`、`SDL2.dll` 复制到 `build/`，资源直接从 `res/` 读取（AWTK 的 `WITH_FS_RES` 方式）。

## 运行

```sh
cd build && ./pigui.exe                      # 打开上次的项目
./pigui.exe D:/Work/piGui --send "只回复：好"  # 指定项目并自动发一条
./pigui.exe <某个会话.jsonl>                  # 直接打开会话
```

| 环境变量 | 作用 |
| --- | --- |
| `PIGUI_PROJECT` | 启动时打开的项目目录 |
| `PIGUI_SEND` | 状态就绪后自动发送的一条提示词 |
| `PIGUI_PI_CMD` | 覆盖 pi 启动命令（默认找 `~/.pi/agent/bin/pi-launcher.js`，再退回 `node`/`pi`） |
| `PIGUI_DEBUG=1` | 打开 debug 日志（含每条 RPC 记录类型、扩展方法名） |
| `PIGUI_DEMO=1` | 填充演示会话（需要 CMake 选项 `-DPIGUI_DEMO=ON`） |
| `PIGUI_NO_MAX=1` | 启动不最大化（等价于 `--no-max`） |

日志级别默认 INFO；`log_debug` 只在 `PIGUI_DEBUG=1` 时输出。
pi 子进程 stderr 重定向到 `%LOCALAPPDATA%/piGui/pi-stderr.log`。

## 手工验收注意

**不要把 piGui 的项目目录设成你当前 pi 会话所在的目录**（比如就在 `D:/Work/piGui` 里跑本仓库的会话时）。
pi 按 cwd 分会话，piGui 启动的 pi 会接管的当前会话，两边互相干扰。
验收请用别的项目目录，例如 `./pigui.exe D:/Work/piGui_scratch --send "..."`。

## 字体：运行时读系统字体（仓库里不分发任何商业字体）

仓库 `res/assets/default/raw/fonts/` 只放 **AWTK 官方自带**的 `default.ttf` / `default_full.ttf`
（AWTK 是 Apache-2.0），作为最后的兜底。**不打包微软雅黑/Consolas 等系统字体**（有版权问题）。

真正用的字体在**程序启动时**从系统字体目录读出来、注册进 AWTK（`src/fonts.c`，`app_open()` 里
`fonts_install(res_root)`，实测约 0.2s）：

| AWTK 里的字体名 | 来源（按优先级找） | 本机结果 |
|---|---|---|
| `default`（正文） | `msyh.ttc` → Noto Sans SC → 宋体/黑体… → 内置兜底 | `C:/Windows/Fonts/msyh.ttc`（微软雅黑） |
| `mono`（代码） | Cascadia → `consola.ttf` → 内置兜底 | `C:/Windows/Fonts/consola.ttf` |
| `monocjk`（代码里的中日韩） | 等宽 + 含中日韩（按 hmtx 度量判定） | `C:/Windows/Fonts/simsun.ttc` |
| `syms`（正文缺符号时） | `segsym.ttf` / `SegoeIcons.ttf` / `segmdl2.ttf` … | 本机不需要 |

关键技巧：**把运行时字体注册成和样式里一样的名字**（`default`/`mono`）。`font_manager_get_font()`
先在已注册数组里按名字匹配，匹配到就不会去加载资源文件 —— 所以样式 XML 一行都不用改，
且注册失败时自动退回内置 AWTK 字体。

日志长这样：

```
piGui: 注册字体 default <- C:/Windows/Fonts/msyh.ttc（19583608 字节）
piGui: 正文用系统字体 default=C:/Windows/Fonts/msyh.ttc
piGui: 注册字体 mono <- C:/Windows/Fonts/consola.ttf（453088 字节）
piGui: 等宽中文字体 monocjk=C:/Windows/Fonts/simsun.ttc
piGui: 字体就绪（用时 176ms）正文=default 等宽=mono 等宽CJK=monocjk 符号=-
```

TTC 坑：AWTK 的 stb **不认 TTC（字体集合）**，`src/fonts.c` 的 `sfnt_extract()` 会在内存里把
TTC 里某个 face 重排成独立 sfnt（重建表目录、偏移改成相对新缓冲；校验和字段清 0，stb 不校验）。

## 字号缩放（AWTK 没有 point/DPI）

- **AWTK 的 `font_size` 只有像素**（nanovg 按 px 加载 TTF），没有 point/pt，也没有内建 DPI 缩放。
- 本项目自己做了**比例缩放**（`src/app.c`）：
  - 启动时把 `res/assets/default/raw/styles/default.xml` 里的 `font_size / line_gap / spacer / margin* / bar_size / *_offset`
    按比例重写，生成一份主题 `res/assets/pis<N>/raw/styles/default.xml`（例：1.25 → `pis125`），然后 `assets_managers_set_theme("pis125")`。
  - 代码里的度量（侧栏行高、输入区高度、按钮尺寸、聊天内边距 `chat.c` 的 `PAD/GAP/INNER_PAD`）同比例放大（宏 `SC(v)`）。
- 比例不是写死的像素，而是 **屏幕 DPI × 用户倍数**：
  - 进程开头调 `os_set_dpi_aware()`（`SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`，失败降级），
    必须在 `tk_init` 之前 —— 否则 Windows 会把窗口拉伸虚掉，也拿不到真实 DPI。
  - 启动时 `scale_compute()`：`s_scale = clamp(os_window_dpi_scale() × s_user_zoom, 0.5, 4)`；
    `os_window_dpi_scale()` 用 `GetDpiForWindow(hwnd)/96`（窗口所在屏的 DPI，不是系统 DPI）。
  - `dpi_timer`（800ms）轮询窗口 DPI：**拖到另一块不同缩放的屏上 / 改系统缩放 → 自动重算比例 + 重绘 + 重新最大化**。
  - 用户倍数持久化：`PIGUI_SCALE=1.4` → `%LOCALAPPDATA%\piGui\scale.txt` → 默认 **1.35**。
- 快捷键：`Ctrl+=` 放大、`Ctrl+-` 缩小、`Ctrl+0` 重置为 1.0；**即时生效**（`scale_apply()`：
  `make_scaled_style_xml()` 按比例重写样式 → `theme_set(theme_load_from_data(...))` →
  `widget_update_style_recursive(win)` → `chat_rebuild` + `refresh_sidebar_now` + `relayout_window`，并按比例保住阅读位置。
  用户倍数范围 0.6–2.0，最终比例封顶 2.5（再大窗口就摆不下了）。

## 打开历史会话

- 侧栏点会话行 → `open_session()`：若目标会话属于别的项目，先用该 cwd 重启 pi，再发 `switch_session`。
- **关键：切换会话后必须 `get_messages` 重新拉历史**（否则界面看起来“点了没反应”）；
  启动 pi 后也会拉一次 `get_messages`，恢复上次会话的内容。
- `chat_rebuild()` 之后会滚到最新一条，避免残留的旧 `yoffset` 把列表顶进空白区域。
- **历史消息分页**：`get_messages` 的全部消息会留在 `a.msgs_json`，先只渲染最近 **120** 条（`MAX_LOAD_ITEMS`）；
  顶部有一条“上面还有 N 条更早的消息”提示，**向上滚到头会自动加载下一页**（`load_earlier()`），
  加载后按新增高度补偿 `yoffset`，阅读位置不跳。
- 侧栏会把**当前会话行自动滚进可视区**（`refresh_sidebar_now()` 里比较 `yoffset`），长列表里不会看不到高亮项。
- 开发钩子：`PIGUI_CLICK=1` 会在 2.5s 后自动打开侧栏第 N 个会话（验证这条链路）；
  `PIGUI_TOP=1` 会在 5s 后把聊天区滚到顶（验证自动加载更早消息）。

## 缺字形 / 乱码怎么处理

AWTK 的 stb 加载器**一个控件只用一种字体**，缺字形直接画成空白（现象就是“有些字不见了”）。
`src/fonts.c` 的做法：

1. **自己解析字体**（只读文件，不改 AWTK）：`cmap` format 0/2/4/6/12 判断“这个字体有没有这个码点”，
   `hhea/hmtx + cmap` 取 advance 判断“是不是等宽”。
   注意 **`post.isFixedPitch` 不可靠**：宋体/黑体/MS Gothic 全是 0，只能用度量推
   （中日韩同宽 + 拉丁 `i`/`W` 同宽 → 等宽）。
2. **按内容挑字体**（不是整块换字体）：代码块纯 ASCII → `t_code`（Consolas）；代码块含中日韩 →
   `t_code_cjk`（`monocjk`）；短标签里出现正文字体没有的符号 → `t_sym`（`syms`）。
3. **兜底剔除**：`fonts_sanitize()` 把所有字体都画不出来的码点从**显示文本**里去掉（发给 pi 的原文不变），
   debug 日志会带上上下文：`隐藏了 N 个字符（非法 UTF8=24 首个缺字=U+05BF 位置=3）上下文=[...]`。

排查工具：

```bash
PIGUI_PROBE="乱码文本" ./pigui.exe D:/Work/piGui_scratch   # 逐码点打印覆盖情况
# U+4E2D '中' ui=1 mono=0 sym=-1 monoCJK=1
# U+2713 '✓' ui=0 mono=0 sym=-1 monoCJK=0
```

候选字体清单：`src/fonts.c` 的 `s_ui_candidates[] / s_mono_candidates[] / s_monocjk_candidates[] / s_sym_candidates[]`。

还没做（按优先级）：
1. **单行内按字形分段混排（真正的 font fallback）**：现在按“整块”选字体，一个 label 里
   中日韩和 ASCII 混排时只能用同一张 face。要做就得实现一个合成 `font_t`（`get_advance`/
   `get_text_size`/`paint_text` 里逐码点查回退链并分段画）。
2. **彩色 emoji**：AWTK 做不到。`glyph_format_t` 有 `GLYPH_FMT_RGBA`、`vgcanvas` 里也有
   `case GLYPH_FMT_RGBA:` 分支（下游能画彩色字模），但**没有任何 loader 产出 RGBA 字模**：
   stb 是 outline→alpha；`font_loader_ft.c` 用 `FT_LOAD_RENDER`（没有 `FT_LOAD_COLOR`），
   而且 `3rd/freetype_single_header` 是 **FreeType 2.4.11（2013）**，`FT_LOAD_COLOR`(2.5) /
   `FT_Get_Color_Glyph_Palette`(2.10) 都没有。要做必须换现代 FreeType + 给 loader 打补丁。
3. 顺便：AWTK 支持 `FONT_LOADER='freetype'`（`-DWITH_FT_FONT`，有 TrueType hinting、原生吃 TTC）和
   `TEXT_SHAPING='harfbuzz'`，但都是**编译期**选项；当前 `build_mingw` 是 stb（`nm` 里只有
   `font_stb_create`）。切过去要重编 AWTK 并重新校准行高。

## 输入框附件（图片 / 文件）

- pi 的 `prompt`（以及 `steer`/`follow_up`）支持 `images: [{type:"image", data:<base64>, mimeType:"image/png"}]`，见 `docs/rpc-commands.md`。
- 输入区有 **附件** 按钮（`file_chooser_choose_file_for_open`）；也可以**把文件拖进窗口**（SDL 的 `EVT_DROP_FILE`）。
- 处理规则：图片（png/jpg/gif/webp/bmp）→ 读文件 + base64 → 放进 `images`；
  其它文件 → 把绝对路径追加到消息文本里（“附件文件（请用工具读取）：”），让 pi 用工具去读。
- 限制：最多 8 个附件；图片 ≤ 5MB；同一个文件不会重复加。发送后附件自动清空。
- 还没做：剪贴板粘贴图片、图片缩略图预览、非图片文件的行内内联。
- 开发钩子：`PIGUI_ATTACH=D:/x/a.png ./pigui.exe <项目> --send "这是什么？"`。

## 测试辅助（tools/）

- `tools/fakepi.js`：假 pi（走同样的 RPC 协议），用来触发扩展弹窗与状态。
  `PIGUI_PI_CMD="node tools/fakepi.js select" ./pigui.exe` → `confirm|input|editor|select|notify`
- `tools/shot.ps1` / `tools/crop.ps1`：截图、裁剪，用来肉眼核对布局。
- `tools/winact.ps1`：对窗口下命令（`-Action restore|max|resize`），验证缩放与最大化。
- `tools/keys.ps1`：往窗口里发快捷键，例：`-Keys "^=" -Repeat 2`（即 Ctrl+= 两次，验证即时字号缩放）。
- `tools/ptest.c`：单独验证 `CreateProcessW` + 匿名管道启动子进程（排查启动失败时用）。

## 踩过的坑（改代码前先看）

- **改 XML 里的数字时注意扫描边界**：`font_size="18"` 这种，属性名在 `=` 左边 —— 以前从 `=` 往左退时
  先把 `=` 当成了名字的一部分（`is_name_ch('=')` 为假，一步都没退），于是一个属性都没匹配上，
  **字号缩放从来没生效过**（生成的 `pis<N>` 主题和原文件一模一样），只有代码里的 `SC()` 度量在变 →
  表现就是“控件变大了，字没变大”。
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
  正式字体在启动时从 `C:/Windows/Fonts` 读并注册（见“字体”一节）。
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
