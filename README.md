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

## 字体（默认用系统「微软雅黑」）

- AWTK 用 **stb_truetype** 光栅化字体（`FONT_LOADER = stb`）：**只有灰度 AA，没有 ClearType/hinting**，
  所以小字号必然发虚；解决办法是**用大字号的系统字体**。
- 默认字体 = Windows 系统 UI 字体「微软雅黑」。系统的 `msyh.ttc` 是 **字体集合**，stb_truetype 不认，
  所以用 `tools/ttc2ttf.py` 抽出第 0 个 face 存成单个 TTF：
  `python tools/ttc2ttf.py C:/Windows/Fonts/msyh.ttc res/assets/default/raw/fonts/default.ttf 0`
- 等宽字体 = 系统 Consolas（`fonts/mono.ttf`，同样直接取自 `C:/Windows/Fonts/consolli.ttf`）。
- 想换成等线/黑体/华文字体：换掉 `fonts/default.ttf` 即可（必须是单个 ttf；`simsun.ttc` 这种集合要先抽）。
- AWTK 的 `font_size` 只有像素（没有 point），`system_info_set_font_scale()` 会算出小数尺寸反而更虚，
  所以本项目用**整数主题缩放**：`styles/default.xml` 里的字号/间距按比例重写生成 `pis<N>` 主题。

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

## 乱码 / 缺字形（自动注册系统字体）

AWTK 的 stb 字体加载器**一个控件只用一种字体**，缺字形就画成空白/方框（表现就是“有些字不见了”）。
`src/fonts.c` 自己解决：

1. **覆盖检测**：自己解析 TTF/TTC/OTF 的 `cmap`（format 0/2/4/6/12）+ `post.isFixedPitch`，
   能精确回答“这个码点这个字体有没有字形”（`font_cov_has`）。
2. **缺就注册**：用探针文本（中文 + 标点 + 制表符 + 箭头 + 数学符号）测内置 `default.ttf` 的覆盖，
   不全就扫 `C:/Windows/Fonts`（外加 `%LOCALAPPDATA%/Microsoft/Windows/Fonts`）里已知的候选字体，
   取覆盖最广的，用 `font_stb_create(name, bytes, size)` + `font_manager_add_font(font_manager(), f)`
   **手动注册进 font_manager**（`font_stb_match` 不按字号匹配，所以一个名字全字号通用）：
   - `sys` = 覆盖最全的正文/CJK 字体（本机选中 `NotoSansSC-VF.ttf`，155/155）
   - `monocjk` = **既等宽又含中日韩**的字体，给代码块用（本机选中 `msjh.ttc`）
   - `syms` = 小的符号字体（正文字体缺符号时才注册，>8MB 的不要）
3. **让样式指过去**：运行时生成的主题（`pis<N>`）里把 `font_name="default"` → `sys`、
   `font_name="monofallback"` → `monocjk`（`retarget_font_names`）。
4. **按内容选字体**：`chat.c` 里代码块若含 mono 画不出的字符就用 `t_code_cjk`（等宽中文），
   短标签里出现正文字体缺的符号就用 `t_sym`（`syms`）。
5. **兜底**：`fonts_sanitize()` 把三个字体都画不出来的码点剔掉（只影响显示，不改发给 pi 的文本），
   并打日志 `隐藏了 N 个缺字形字符（首个 U+XXXX）`。

排查工具：`PIGUI_PROBE="乱码文本" ./pigui.exe <项目>` 会逐字打印覆盖情况：

```
U+4E2D '中' ui=1 mono=0 sym=-1 monoCJK=1
U+2713 '✓' ui=1 mono=0 sym=-1 monoCJK=1
U+1F600 '😀' ui=0 mono=0 sym=-1 monoCJK=1
```

日志里看结果：`内置字体缺字形 1/155，已注册系统字体 sys=...`、`已注册等宽中文字体 monocjk=...`、
`字体扫描/注册完成，用时 504ms`。想加候选字体：`src/fonts.c` 的 `s_candidates[]`。
还没做：一个 label 内部按字形分段混排（emoji 目前只能整块换字体或剔除）。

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
- **默认字体（`res/assets/default/raw/fonts/default.ttf`）缺 `●▸▾✓✗★↓` 这类符号**，
  UI 里用 ASCII（`+ - [ ] * ·`）和中文词代替。
