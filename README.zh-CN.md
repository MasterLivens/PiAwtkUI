<p align="center">
  <img src="docs/logo.png" alt="piGui Logo" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>简体中文</strong> · <a href="README.md">English</a>
</p>

用 [AWTK](https://github.com/MasterLivens/awtk)（zlgopen/awtk 的 fork，就是 `third_party/awtk` 子模块锁的那份）写的 [pi](https://pi.dev) 编码代理桌面客户端。支持 Windows（MinGW）、Linux 与 macOS，通过 pi 的 JSONL RPC 模式（`--mode rpc`）与 pi 进程通信。

![piGui 界面截图](docs/screenshot.jpg)

| Linux（CI 虚机启动截图） | macOS（CI 真机启动截图） |
|---|---|
| ![Linux](docs/screenshot-linux.png) | ![macOS](docs/screenshot-macos.png) |

> **说明**：本项目从头到尾全部由 `qwen3.8-flash-next-iq3_s` 完成
> （交互与视觉设计、代码实现、崩溃排查、多语言、测试脚本、文档都是它做的）。

行为参考了 macOS/SwiftUI 的同类项目 `D:\Work\Pie`（PiCode）。

## 功能

- **会话侧栏**：按项目（cwd）分组扫描 `~/.pi/agent/sessions`，显示会话标题（首条用户消息）、相对时间，
  点击打开会话，点击项目名折叠/展开（▸/▾），**项目行右边的「+」= 在这个文件夹下新建一个会话**，
  顶部有过滤框。
- **会话管理**：每行一个状态点（绿=运行中 / 黄=已打开 / 灰空心=未打开）、右键菜单（`打开` / `停止 pi` /
  `删除（挪到回收）` / 多选 / `撤销刚才的删除`）、`Ctrl`/`Shift`/`Ctrl+A`/`Del` 多选，
  删除是挪进回收目录 + 10 秒撤销条（见「删会话 / 停进程」）。
- **左栏四个图标按钮**（全用通用图标，不写字，所以不跟着语言变，也不占宽度）：
  **📂** 选一个新文件夹，在那个文件夹里起 pi 并开新会话（跟 Ctrl+O 同一个）；**🔄** 重扫会话；
  **🌐** 界面语言；**ℹ️** 关于。图标由 `src/app.c` 的 `s_rail_icons` 统一设（`main.xml` 里也写了一份）。
  要在已经打开的项目里新建会话 → 侧栏项目行的「+」，或 Ctrl+N。
  以前这里还有「新建」「打开」两个文字按钮（干的是同一件事，容易让人误会），后来删成一个，
  再后来连字也换成图标：换成看不懂的语言时照样认得出入口，左栏也不用为拉丁字母拉长。
- **会话区**：用户消息（右侧气泡）、助手消息（Markdown 分块 + 代码块等宽字体 + 保留缩进）、
  思考项（可点击展开）、工具调用（可点击展开看输入/结果、显示耗时与状态）、系统消息（压缩、错误等）。
  里面的文字能选：拖选、双击选词、三击整行、`Ctrl+C`、右键复制，代码块右上角还有个「复制」按钮（见“聊天区选字复制”）。
- **输入区**：多行输入，Enter 发送 / Shift+Enter 换行，模型与思考等级按钮（弹出带过滤的选择器），停止 / 发送。
- **附件**：文件框多选、拖文件进窗口、**Ctrl+V 粘贴**（复制的文件直接拿路径；截图这种只在内存里的图片
  自动存成临时 PNG）。附件只把路径交给 pi，pi 自己用工具读（见“输入框附件”）。
- **不打断**：只有“停止”会中断正在跑的那一轮。点其他会话只换界面（原来那个转后台继续跑，
  侧栏标“（运行中）”，跑完弹提示）；在跑的时候再提交会自动排队（`follow_up`），本轮跑完接着跑。
- **扩展 UI**（`extension_ui_request`）：`confirm` / `input` / `editor` / `select` 弹窗并回 `extension_ui_response`；
  `notify`（进会话区）、`setStatus`（按 `statusKey` 合并显示在侧栏底部）、`setTitle`、`setWidget`、`set_editor_text`。
- **界面语言**：简体中文 / English / 日本語 / 한국어 / Deutsch / Français / Español / Русский。
左栏那个 **🌐 图标按钮**（不写字）弹列表选，选完立即重画并记住（`%LOCALAPPDATA%\piGui\lang.txt`）；
  没手动选过就按系统界面语言。列表里每一项都是该语言自己的写法（简体中文 / 한국어 …），
  标题还带当前语言代码（`Oberflächensprache (de)`），换错了也能换回来。
  文案的 key 就是英文（见“界面语言（i18n）”）。
- **窗口**：可自由缩放、支持 Windows 标准最大化/还原；启动后默认最大化（`--no-max` 关闭）。
  所有布局在 `relayout_window()` 里按当前窗口尺寸重算。

## 构建

依赖：CMake + Ninja + w64devkit（gcc）。AWTK 现在是**项目子模块** `third_party/awtk`。
彩色 emoji 还需要一份**新版 FreeType**（AWTK 自带的单头版是 2.4.11，没有 COLR/CPAL 接口）。

```sh
git submodule update --init --depth 1        # 拉子模块：AWTK + md4c
# 子模块锁定在 bbdf16c，已经包含我们的改动（CMake 字体/排版开关 + 外部 FreeType + RGBA 字模绘制），
# 不需要再打补丁。改动已推到 MasterLivens/awtk 的 master。

# md4c（Markdown 解析）子模块钉在 v0.6.0：
#   git submodule add https://github.com/mity/md4c third_party/md4c
#   git -C third_party/md4c checkout v0.6.0

# 新版 FreeType：只要轮廓光栅 + COLRv0/CPAL，外部依赖全关，编成静态库
git clone --depth 1 --branch VER-2-13-3 https://github.com/freetype/freetype.git third_party/freetype
cmake -S third_party/freetype -B third_party/freetype/build -G Ninja \
  -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_BUILD_TYPE=Release \
  -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON \
  -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON -DSKIP_TESTS=ON -DSKIP_INSTALL=ON
cmake --build third_party/freetype/build -j8          # → libfreetype.a

# 编 AWTK：用 FreeType + HarfBuzz（推荐；字体质量、TTC、shaping 都比 stb 好）
# 用 third_party/ft-shim 把 AWTK 自带的 2.4.11 换成上面那份（不改 AWTK 源码）
# AWTK_BACKEND_PLUGINS=ON：内核 awtk.dll 不带渲染器，另外编两个后端 dll（awtk_be_gl3 / awtk_be_soft）
cmake -S third_party/awtk -B third_party/awtk/build_be -G Ninja \
  -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_CXX_COMPILER=D:/w64devkit/bin/g++.exe \
  -DCMAKE_BUILD_TYPE=Release \
  -DAWTK_BACKEND_PLUGINS=ON -DAWTK_BACKEND_LIST="gl3;soft" \
  -DAWTK_VGCANVAS=NANOVG_PLUS -DAWTK_OPENGL_ANTIALIAS=SW \
  -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz \
  -DAWTK_FREETYPE_SHIM=$PWD/third_party/ft-shim \
  -DAWTK_FREETYPE_INC=$PWD/third_party/freetype/include \
  -DAWTK_FREETYPE_LIB=$PWD/third_party/freetype/build/libfreetype.a \
  -DAWTK_BUILD_DEMOS=OFF -DAWTK_BUILD_TESTS=OFF -DAWTK_BUILD_TOOLS=OFF -DDIRECTX=OFF
cmake --build third_party/awtk/build_be -j8

# piGui
cmake -S . -B build_ft -G Ninja -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_BUILD_TYPE=Release \
  -DAWTK_DIR=$PWD/third_party/awtk -DAWTK_BUILD=$PWD/third_party/awtk/build_be \
  -DAWTK_BACKEND_PLUGINS=ON -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz \
  -DFREETYPE_DIR=$PWD/third_party/freetype
cmake --build build_ft
```

要点：

- `AWTK_BACKEND_PLUGINS` / `AWTK_FONT_LOADER` / `AWTK_TEXT_SHAPING` 在编 AWTK 和编 piGui 时**必须一致**
  （piGui 会 include AWTK 的 `cmake/awtk_compile_defs.cmake`，定义不一致结构体布局/可用接口就对不上）。
  不对一致会在启动时被后端 ABI 指纹拦住，而不是运行到一半乱画。
- `-DDIRECTX=OFF`：新版自带的 SDL2 在 Ninja+MinGW 下会误判需要 DXSDK，关掉即可。
- `third_party/ft-shim/freetype_single_header/freetype.h` 是转接头：AWTK 源码里那句
  `#include "freetype_single_header/freetype.h"` 不动，靠 include 顺序指到新版 FreeType。
  不设这三个 shim 变量就用 AWTK 自带的 2.4.11（能跑，但彩色 emoji 用不了）。
- 也可以用老的 stb 版（`-DAWTK_FONT_LOADER=stb`，默认值），但逐字回退链用的是**新版 `font_t.init_glyphs`
  接口**（旧版叫 `create_glyphs`），所以必须用 `third_party/awtk` 这份 AWTK。
- 构建会把 `awtk.dll`、两个渲染后端 dll、`SDL2.dll` 复制到输出目录，资源直接从 `res/` 读取（AWTK 的 `WITH_FS_RES` 方式）。

## 打包 portable 版

- 版本号只有一处：`CMakeLists.txt` 里的 `PIGUI_VERSION`。关于页、exe 属性、包名、git tag 全用它。
- 打包：`powershell -File tools/pack.ps1`（版本从 CMakeLists 读，也可 `-Version 0.0.2`）
  → `dist\piGui-<版本>-win-x64\` 加同名 zip（约 6MB）。脚本会顺手核对 exe 里的文件版本跟包名对不对得上。
- 包里的 Binary：`pigui.exe`（md4c 静态在里面）、`awtk.dll`（AWTK 内核 + FreeType + HarfBuzz + cJSON 全静态）、
  `awtk_be_gl3.dll`（GPU 渲染后端）、`awtk_be_soft.dll`（软件渲染后端）、`SDL2.dll`；
  加 `res\assets\default\raw\{ui,styles,fonts}`、`README.md`、`THIRD-PARTY.md`。
  少了哪个后端 dll 就少一条渲染路（`tools/pack.ps1` 会提）。
  `objdump -p` 核对过：除了这三个 dll 只剩系统 dll（没有 libgcc / winpthread 之类要塞）。
- 便携：资源找的是“exe 旁边的 `res`”（`setup_res_root()` 依次试 cwd/res → exe 旁 res → exe 上一级 res → …），
  整个目录拨到哪都能跑（实测从别的 cwd 跑包里那份没问题）。不带微软字体（运行时读系统的），也不带 pi。
- exe 属性里的版本号来自 `version.rc.in`（windres 编进 exe）。**别在里面写中文**，windres 的代码页会翻车；
  同理 `tools/*.ps1` 里有中文就得存成 **带 BOM 的 UTF-8**，否则 PowerShell 5.1 当 GBK 读，直接解析错误。
- 发版四步：改 `PIGUI_VERSION` → 重新 configure + build（RC 里的版本必须重新 configure 才会进 exe）
  → `tools/pack.ps1` → `git tag -a v<版本> -m "..." && git push origin v<版本>`，
  再把 `dist\piGui-<版本>-win-x64.zip` 传到那个 tag 的 Release 上（zip 不进 git，`dist/` 已 gitignore）。

## 字体 / 彩色 emoji

- 字体**运行时从系统读**（`C:/Windows/Fonts` 与 `%LOCALAPPDATA%/Microsoft/Windows/Fonts`），不打包微软字体。
  正文链 `default`、代码链 `mono` 各挂多张 face，按 `cmap` 覆盖**逐码点**挑 face（`src/fonts.c`）。
- 彩色 emoji：`res/assets/default/raw/fonts/twemoji.ttf`（Twemoji Mozilla，**COLRv0 + CPAL**，约 1.4MB）。
  `src/coloremoji.c` 用 FreeType 枚举图层 → 逐层 8bit 光栅 → 按 CPAL 颜色 over 合成 → 预乘 RGBA 字模
  （`GLYPH_FMT_RGBA`）；AWTK 那半边两条渲染路都画：GPU 在 `vgcanvas_nanovg_plus.inc` 里按贴图绘制，
  软件渲染在 `src/lcd/lcd_mem.inc` 的 `lcd_mem_draw_glyph_rgba` 里逐像素混合（都在子模块里）。按 (码点, 字号) 缓存。
  它只接 emoji 码点，不会抢走 `✓ ★ ─ ①` 这类普通符号（黑白走微软雅黑/系统字体）。
- Twemoji 图形版权 **CC-BY 4.0**（X Inc.），字体文件见 https://github.com/mozilla/twemoji-colr 。
- 系统 `C:/Windows/Fonts/seguiemj.ttf` 的 COLRv1 是 Win11 26300 的早期草案，公开解析器读不出（CPAL/paint 偏移全是乱值），
  新版 FreeType 也没有最终 COLRv1 paint 接口——所以不用它做彩色，只当黑白 emoji 兜底。
- 相关环境变量：`PIGUI_NO_COLOR_EMOJI=1` 关掉彩色；`PIGUI_CE_DUMP=<目录>` 把合成出的位图存成 BMP 查问题；
  `PIGUI_FONT_DEBUG=1` 打每码点覆盖与链里整形出的字模。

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
| `PIGUI_LOG=<路径>` | 启动日志写到指定文件（见下一节） |
| `PIGUI_NOLOG=1` | 不写启动日志文件（默认没有控制台窗口，所以日志就真的只剩没地方去的那份了） |
| `PIGUI_SOFT=1` | 明明有 OpenGL 也强制走软件渲染后端（等价于 `AWTK_BACKEND=soft`） |
| `AWTK_BACKEND=gl3\|soft\|完整 dll 路径` | 选哪个渲染后端（见下面“渲染后端拆成 dll”）；OpenGL 很菜但想硬试 GPU 就 `gl3` + `AWTK_GL_MIN=0` |
| `AWTK_BACKEND_DIR=<目录>` | 渲染后端 dll 不在 exe 旁边时指位 |
| `AWTK_GL_MIN=x.y` | GPU 后端要求的最低 OpenGL（默认 3.0；`=9.9` 用来逼自己走软渲染） |
| `PIGUI_NO_MSGBOX=1` | 不弹错误弹窗（双击启动时用来提示的那种） |
| `PIGUI_DEMO=1` | 填充演示会话（需要 CMake 选项 `-DPIGUI_DEMO=ON`） |
| `PIGUI_NO_MAX=1` | 启动不最大化（等价于 `--no-max`） |
| `PIGUI_CONSOLE=1` | 别把运行时那个控制台窗口藏掉（只有用 `-DPIGUI_CONSOLE=ON` 编的版本才有控制台） |

**没有控制台窗口**：exe 链接成 GUI 子系统（`CMakeLists.txt` 里的 `option(PIGUI_CONSOLE OFF)`），
双击或从资源管理器打开都不会先闪一个黑框；日志一律走文件。想在终端里边跑边看日志就
`cmake -DPIGUI_CONSOLE=ON ...` 重编（那种版本里运行时还会 `FreeConsole` 一下，靠 `PIGUI_CONSOLE=1` 取消）。

日志级别默认 INFO；`log_debug` 只在 `PIGUI_DEBUG=1` 时输出。
pi 子进程 stderr 重定向到 `%LOCALAPPDATA%/piGui/pi-stderr.log`。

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
然后交给渲染后端：GL 后端自己再探一遍，不够就不用它，直接上软件后端（见下一节）。
两个后端 dll 都不在才弹窗 + 日志退出，不再崩。
相关开关：`AWTK_GL_MIN=x.y` 改 GL 后端的要求（`=9.9` 逼自己走软渲染，`=0` 则拿到 GL 1.1 也硬试 GPU）；
`AWTK_BACKEND=gl3` 只允许 GPU 后端（探不过就报错退出，不会默默换 CPU）；
`PIGUI_NO_MSGBOX=1` 不弹窗。代码在 `src/util.c` 的 `os_gl_probe` / `os_message_box`，
以及 AWTK 子模块 `src/base/awtk_backend.c` 的 `awtk_backend_gl_probe`。

## 渲染后端拆成 dll：只有一个 exe，运行时挑后端

产品形状：`pigui.exe` + **一份** `awtk.dll`（不含任何光栅化代码）+ 两个渲染后端 dll。

| 文件 | 里面是什么 | 何时用 |
|---|---|---|
| `pigui.exe` | 应用本体 + md4c（静态） | 唯一入口（没有第二个 exe） |
| `awtk.dll` | AWTK 内核：tkc / widgets / lcd 基类 / native_window / 字体（FreeType + HarfBuzz）/ cJSON / vgcanvas 接口层 | 永远加载 |
| `awtk_be_gl3.dll` | nanovg_plus + glad/OpenGL + `lcd_nanovg.c` | 有 OpenGL（默认） |
| `awtk_be_soft.dll` | nanovg + AGGE + `lcd_sdl2.c` + 内存帧缓存 | 没 OpenGL：没驱动 / 远程桌面 / 虚拟机 |
| `SDL2.dll` | 窗口 + 输入 | 永远加载 |

`awtk_be_*.dll` 反过来链 `awtk.dll`：字体状态、分配器、控件状态只有一份。
换后端只是换加载哪个 dll —— 只发 `awtk_be_soft.dll` 的机器上，鼠标键盘、字体加载、Markdown、
控件逻辑和 GPU 版一字不差。

实现在 AWTK 子模块里（`src/base/awtk_backend.h` / `.c`、`src/backend/awtk_backend_be_gl3.c` /
`src/backend/awtk_backend_be_soft.c`）：

- **在建原生窗口之前**加载后端：要不要给 SDL 提 OpenGL 属性、要不要加 `SDL_WINDOW_OPENGL` 标志，
  得先知道走哪条路。默认顺序 `gl3` → `soft`；`AWTK_BACKEND=gl3|soft|完整 dll 路径` 强制指定，
  `AWTK_BACKEND_DIR=目录` 指 dll 位置（默认在 exe 旁边）。
- 每条候选先 `LoadLibraryExW`（带 `LOAD_WITH_ALTERED_SEARCH_PATH`，让它优先抓同目录的 `awtk.dll`），
  取 `awtk_backend_entry`，先验 `abi` 魔数和 `awtk_backend_abi_fingerprint()`，再 `probe()`：
  GPU 后端自己用裸 WGL 探 OpenGL 版本（`AWTK_GL_MIN=x.y` 改门槛，默认 3.0），软渲染永远可用。
  建上下文、开窗口都排在 `probe()` 之后 —— 不会出现"为试探把窗口都开出来"。
- 指纹里带跨界结构体的尺寸（`awtk_backend_t` / `lcd_t` / `native_window_t` / `canvas_t` / `glyph_t` /
  `glyphs_t` / `font_t` / `font_vmetrics_t`）加几个会改结构体或字体尺寸约定的宏
  （`WITH_GPU`、`WITH_VGCANVAS`、`WITH_BITMAP_BGRA`、`WITH_FS_RES`、`WITH_FAST_LCD_PORTRAIT`、
  `WITH_LCD_CLEAR_ALPHA`）。两边宏对不上会在启动时写明白错在哪，而不是运行时乱画或崩。
  （字体引擎 / shaping 那套宏不影响跨界结构体，但它们是编在**核心**里的，两边不一样也没办法用 ——
  所以还是要一致。）
- `WITH_GPU` 这个宏会影响 `font.c` 里字模尺寸要不要乘 `device_pixel_ratio`，所以插件模式下
  `types_def.h` 不再让 `WITH_NANOVG_GPU` 自动定义它 —— 内核和后端必须对同一套字模尺寸约定达成一致。
  GPU 后端自己的渲染器代码用 `WITH_NANOVG_PLUS_GPU`（`vgcanvas_nanovg_plus.inc` 里该判的两处都放宽成
  `#if defined(WITH_GPU) || defined(WITH_NANOVG_PLUS_GPU)`）。
- LCD 实例、GL 上下文、SDL renderer 都住在后端 dll 里，所以后端模块加载后不再 `FreeLibrary`（进程活多久它活多久）。
- 画在帧缓存上的 vgcanvas（`vgcanvas_create`，内存 LCD 要用）在插件模式下由后端提供：
  软渲染那份给，GPU 那份返回 NULL 并打一行警告（`lcd_mem` 只出现在软渲染那条路）。

piGui 侧（`src/main.c`）只做三件事：把探到的 OpenGL 版本写进日志、把 `PIGUI_SOFT=1` 翻译成
`AWTK_BACKEND=soft`、调 `awtk_backend_load()` 并把结果写日志（`步骤：渲染后端 = gl3（GPU/OpenGL）`）。
两个后端 dll 都找不到就弹窗 + 日志说清缺文件，退出码 1，不会崩在 AWTK 里。

编 AWTK（插件模式，一次产出 `awtk.dll` + 两个后端）：

```sh
cmake -S third_party/awtk -B third_party/awtk/build_be -G Ninja \
  -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_CXX_COMPILER=D:/w64devkit/bin/g++.exe \
  -DCMAKE_BUILD_TYPE=Release \
  -DAWTK_BACKEND_PLUGINS=ON -DAWTK_BACKEND_LIST="gl3;soft" \
  -DAWTK_VGCANVAS=NANOVG_PLUS -DAWTK_OPENGL_ANTIALIAS=SW \
  -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz \
  -DAWTK_FREETYPE_SHIM=$PWD/third_party/ft-shim -DAWTK_FREETYPE_INC=$PWD/third_party/freetype/include \
  -DAWTK_FREETYPE_LIB=$PWD/third_party/freetype/build/libfreetype.a \
  -DAWTK_BUILD_DEMOS=OFF -DAWTK_BUILD_TESTS=OFF -DAWTK_BUILD_TOOLS=OFF -DDIRECTX=OFF
cmake --build third_party/awtk/build_be -j8
```

piGui 默认就用 `third_party/awtk/build_be`（`-DAWTK_BUILD=...` 可换）。
⚠ piGui 的 `CMakeLists.txt` 里同样开着 `AWTK_BACKEND_PLUGINS=ON`，两边宏必须一致，
否则同一份头文件在 exe 和 dll 里得出的结构体布局、内联函数行为不一样。
构建把 `awtk.dll` + 两个后端 dll + `SDL2.dll` 一起复制（`pigui_runtime` 自定义目标：
只重编后端 dll 时也拷，别指望 exe 的 POST_BUILD）。

两条路的差别（实测同一负载：打开 178 条历史 + 滚轮 25 次 + 缩放 25 次，跑 35 秒取数）：
GPU 16.3 CPU 秒 / 工作集 170MB；软渲染 11.1 CPU 秒 / 工作集 178MB。都保持可响应，
CPU 时间主要花在排版不在光栅化。字体、Markdown、彩色主题、缩放完全一样。

彩色 emoji **两条路都有**：GPU 走 `vgcanvas_nanovg_plus.inc` 里那条 `GLYPH_FMT_RGBA` 贴图；
软渲染这条路的**文字根本不经过 vgcanvas** —— 内存 LCD 自己把字模贴进帧缓存
（`src/lcd/lcd_mem.inc` 的 `lcd_mem_draw_glyph8` / `lcd_mem_draw_glyph4`），彩色字模走到那儿
原来直接 `RET_FAIL`，现象是"emoji 什么都不显示"而不是黑白剪影。现在补了
`lcd_mem_draw_glyph_rgba`：预乘 RGBA → 还原成直通 alpha → 走各像素格式自己的 `blend_pixel`。
`ce_supported()` 不再按编译宏返回 `FALSE`（`src/coloremoji.c`）。

- **踩过的弯路（改错了地方）**：一开始按常理去改软渲染那份 vgcanvas（`vgcanvas_nanovg.inc` 的
  `fill_text_by_glyphs` 和 `vgcanvas_nanovg_soft_text.inc`），加了日志探针后发现
  **这两条路一次都没被调用**，改动已撤回。这套配置下内存 LCD 完全不调 `vgcanvas_fill_text*`，
  文字走 `base->draw_glyph = lcd_mem_draw_glyph`，vgcanvas 只画图形和图片。
  想改文字渲染就只应该改 `lcd_mem.inc`；另一种 LCD 实现 `lcd_vgcanvas.inc` 才会调
  `vgcanvas_fill_text` —— 真哪天换成它，彩色字模就得在那边再补一份。
- **坑**：`color_to_pixel(c)` 这类宏展开成 `{r,g,b}` 初始化列表，只能写在声明的初始化里；
  `px = color_to_pixel(c);` 或当函数实参都编不过（`lcd_mem.inc` 每个像素格式都要编一遍，
  报错点还跳到 `src/base/pixel.h`）。
- **坑（历史）**：MinGW 生成的 `.def` 里 `LIBRARY` 行决定导入库里记的 dll 名。以前搞过两个 exe +
  两份 AWTK（`pigui-soft.exe` + `awtk_soft.dll`），`.def` 写死 `LIBRARY awtk` 导致
  `pigui-soft.exe` 其实加载的是 GPU 那份，日志却写着"走软件渲染"，在没有 OpenGL 的机器上照崩不误。
  现在 `CMakeLists.txt` 会按输出名改写 `LIBRARY` 行；后端 dll 的导入名也跟着走。
  为防再犯，启动时都会写一行 `步骤：实际加载的 AWTK = <完整路径>`。
- **以前是两套 exe / 两份 AWTK**（`pigui.exe + pigui-soft.exe`、`awtk.dll + awtk_soft.dll`）：
  字体链、控件、日志、崩溃处理各自一份，改一处要记得改两份，包也大一份。现在这些都只剩一份。
- AWTK 那边为这套结构加的东西（已提交进子模块）：`cmake/awtk_options.cmake`（`AWTK_BACKEND_PLUGINS` /
  `AWTK_BACKEND_LIST`）、`cmake/awtk_compile_defs.cmake`（插件模式下内核不带渲染宏）、
  `cmake/src_libs.cmake` 和 `cmake/third_party_libs.cmake`（两种渲染器各编一份静态库，分别喂给两个后端 dll）、
  `src/vgcanvas/vgcanvas_nanovg_gl_stub.c`（`awtk.def` 是从头文件扫的，里面列了 `vgcanvas_create_gl2/gl3`，
  内核不编 GL 就得给两个返回 NULL 的占位实现，不然链接不过）。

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
| `piMonoCjk`（代码里的中日韩） | 等宽 + 含中日韩（按 hmtx 度量判定） | `C:/Windows/Fonts/simsun.ttc` |
| `piSym`（正文缺符号时） | `segsym.ttf` / `SegoeIcons.ttf` / `segmdl2.ttf` / `micross.ttf` … | `C:/Windows/Fonts/micross.ttf` |
| `piExtra*`（补缺字形） | 谁能让整条链多画几个字就收谁 | `C:/Windows/Fonts/NotoSansSC-VF.ttf` |
| `piEmoji`（emoji） | `seguiemj.ttf` / Noto Color Emoji … | `C:/Windows/Fonts/seguiemj.ttf` |

这些成员不是各自注册成独立字体名，而是挂在 `default` / `mono` 两个**回退链**下面（见下一节）。

关键技巧：**把运行时字体注册成和样式里一样的名字**（`default`/`mono`）。`font_manager_get_font()`
先在已注册数组里按名字匹配，匹配到就不会去加载资源文件 —— 所以样式 XML 一行都不用改，
且注册失败时自动退回内置 AWTK 字体。

日志长这样：

```
piGui: 注册字体 default <- C:/Windows/Fonts/msyh.ttc（19583608 字节）
piGui: 注册字体 mono <- C:/Windows/Fonts/consola.ttf（453088 字节）
piGui: 等宽中文字体 monocjk=C:/Windows/Fonts/simsun.ttc
piGui: 补入回退字体 C:/Windows/Fonts/NotoSansSC-VF.ttf（能补 11 个字符）
piGui: 补上 emoji 字体 C:/Windows/Fonts/seguiemj.ttf（能补 19 个）
piGui: 字体就绪（用时 336ms）正文=…msyh.ttc 等宽=…consola.ttf 等宽CJK=…simsun.ttc 符号=…micross.ttf emoji=piEmoji 回退=开
```

TTC 坑：AWTK 的 stb **不认 TTC（字体集合）**，`src/fonts.c` 的 `sfnt_extract()` 会在内存里把
TTC 里某个 face 重排成独立 sfnt（重建表目录、偏移改成相对新缓冲；校验和字段清 0）。
（TTC 里每个 face 的表偏移是**相对整个文件开头**，不是相对该 face 开头。）

## 逐字回退（font fallback）

`src/fonts.c` 自己实现了一个“链字体”对象（`fb_font_t`），注册成 `default` / `mono`：

- 每个链字体挂多张 face（正文链：雅黑 → 符号 → 等宽中文 → 等宽 → 补缺 → emoji）。
- 实现新 AWTK 的 `font_t.init_glyphs`：先把字符串按“哪个成员能画”切段，**整段**交给那个成员做
  整形+光栅（HarfBuzz 照常生效，emoji 的代理对也能正确出一个字模），再把各段结果拼回去：
  坐标累加、`l2v_maps/v2l_maps` 重算、`next_glyph`（一字多形）指针重定向、位图各自拷一份统一释放。
- 谁覆盖谁不覆盖，用**自己解析的 cmap**（`cmap` format 0/2/4/6/12）判断，避免命中 `.notdef` 的方框。
- 于是 `中✓★─①😀` 这种一行混排，每个字符各取所需：`中`→雅黑、`✓`→Noto、`─`→Consolas、`😀`→Segoe UI Emoji。
- 验证（`PIGUI_FONT_DEBUG=1` 启动时打印；它会跑一遍混排样本，把链上每张 face 都读进来，所以平时默认不跑）：

```
piGui: 链 default 整形出 11 个字模： U+4E2D 12x12 adv=14 有位图 U+2713 11x13 adv=10 有位图 … U+D83D 21x21 adv=26 有位图
```

- 关掉回退做 A/B 对比：`PIGUI_NO_FALLBACK=1`。

## 字体内存（face 用到才读，别一张存两遍）

一张 face 要能整形/光栅，FreeType 得拿到**整张 sfnt**（cmap/hmtx/glyf/loca/GSUB…），
按字形惰性能省的只有位图缓存（几 MB），表本身必须常驻。所以：

- **覆盖表压缩**：回退链靠自解析的 cmap 判断覆盖，以前 `font_cov_t` 把整个字体文件留在内存里
  （cmap 指针指在里面）→ 等于每张字体存两遍（FreeType 一份 + 覆盖表一份，共 68MB）。
  现在把 cmap 收成一张 `[lo,hi]` 区间表（**68MB → 10KB**）后当场放掉文件字节（`font_cov_shrink`）。
  收不出可靠区间的（只有 format 2、或区间太多）退回“当作都能画”，宁可多画别把字删掉。
- **face 懒加载**：链成员只记 `path`+覆盖表（`s_faces` 登记表），第一次真碰到那个码点才读文件
  （日志 `用到才读字体 …`）。两条链共用同一路径只读一份。启动只读正文字体和等宽字体。
- 实测（`PIGUI_MEM=1` 按阶段打工作集/私有页）：

| 阶段 | 改前 | 改后 |
|---|---|---|
| 启动 | 258MB / 211MB | **142MB / 95MB** |
| 打开 177 条历史（粗体、代码中文、符号、emoji 都按需读到） | 268MB / 214MB | **~180MB / 130MB** |

  还能再省的几个口子：只为补 3 个字却读 18MB 的可变字体（按补字数/文件大小筛掉）、
  TTC 抽 face 时原件和抽出件同时在内存（约 40MB 峰值）、FreeType 每 face 的字形缓存上限。

## 字号单位：100% 基准像素；放大只走一个口子（`system_info()->font_scale`）

- 样式 XML 里的 `font_size`、`widget_set_style_int`、代码里的 `MENU_FS` / `RAIL_ICON_FONT` 一律是 **100%（96 DPI）下的像素**：写 14 就是 100% 屏、倍数 1.0 时字身 EM = 14 设备像素。整个代码库不再有「磅」，也没有 `font_set_dpi()`。
- AWTK 字体加载器有个口径要处理：它把 `font_size` 当 **ascent+descent 的像素高**（stb_truetype 的约定，fork 里 `font_ft_get_char_size()` 给 freetype 也按这个折算）。雅黑 `(asc-desc)/em ≈ 1.32`，直接拿 18 当字号只出 13.6 像素，而且不同字体各自错开（`consola` 比例 1.0、`msyh` 0.758，同字号下等宽比中文大）。所以 `tk_init` 后立刻 `font_manager_set_standard_font_size(font_manager(), TRUE)`（`src/main.c`）：`canvas_set_font()` 会按字体度量折算一次，**渲染出来的字身 EM == font_size × font_scale**，对每个字体都成立。`PIGUI_STD_FONT_SIZE=0` 可以关掉做对照/排查。
- 放大只改**一个数**：`scale_compute()`（`src/app.c`）调 `system_info_set_font_scale(system_info(), s_scale)`，`s_scale = (DPI ÷ 96) × 用户倍数 × 系统“文本大小”倍数`。同一个 `s_scale` 同时驱动布局 `SC(v)` 和行距（`src/style_scale.c`），所以字、框、内边距、行距永远同比例。跳屏、按 `Ctrl+=`、在系统辅助功能里调大文本，都只改这个值，XML 一个字不用动。
- Windows「让文本更大」滑杆（`HKCU\Software\Microsoft\Accessibility\TextScaleFactor`，`src/util.c` 的 `os_text_scale()`）跟显示 DPI 是两条独立的轴，要相乘。`PIGUI_TEXT_SCALE=1.25` 强制指定，`PIGUI_NO_TEXT_SCALE=1` 不跟。
- AWTK 那边为了让这条路成立打的补丁（都在 submodule 里，不动 ABI）：`system_info_set_font_scale()` 上限 `2 → 6.0`（200% 系统缩放 × 200% 用户倍数 = 4.0，原来会被判 BAD_PARAMS）；`canvas_set_font()` 把 `基准 × font_scale` **四舍五入**并钳到 `1..0xFFFF`（原来是截断：`14 × 1.2 = 16.8` 变 16，倍数大了还会溢出 `font_size_t`）；`text_edit` 把 `font_scale` 也记进「字体变没变」的判断，按 `Ctrl+=` 时输入框才会重排行高。
- `src/style_scale.c` 不管字号，只缩放 **`line_gap`（行距，`font_scale` 不管它）**，那套「原始值记在控件身上（widget prop）、可变样式按状态写当前态 + `normal`、`EVT_WIDGET_UPDATE_STYLE` 时补一遍」的做法照旧。`PIGUI_SCALE_DEBUG=1` 打的是「样式像素 × font_scale → 实际像素」。
- 照旧的部分：`os_set_dpi_aware()` 必须在 `tk_init` 之前（否则窗口被 Windows 拉伸虚掉、拿不到真 DPI）；对话框**几何尺寸**（x/y/w/h）仍按比例放大（`w="-48"`、`h="-104"`、`x="m"` 这种写法对尺寸是线性的）；代码里的度量（侧栏行高、输入区高度、按钮尺寸、聊天 `PAD/GAP/INNER_PAD`）照旧走 `SC(v)`；动态建的行开窗后 150ms 仍补扫一次（`scale_fixup_timer`），现在只补行距。
- 代码里拿字号算几何用 `font_px(基准像素)`（就是 `SC(基准像素)`），**不能再乘一次 `SC()`**。`TK_DEFAULT_FONT_SIZE` 用 AWTK 原生的 `18`（像素，同一口径）。
- DPI 只在 `os_window_dpi()` / `os_window_dpi_scale()`（`src/util.c`）里向系统要：`GetDpiForWindow`，降级 `GetDeviceCaps(LOGPIXELSX)`，再兜底 96。Windows 那段关在 `util.c` 里，AWTK 保持平台无关。
- 测试旋钮：`PIGUI_FONT_DPI=144` 等于「假装这台屏 144 DPI」（直接把 `s_scale` 定成 1.5，回归才可复现）；`PIGUI_SCALE=1.4` → `%LOCALAPPDATA%\piGui\scale.txt` 照旧。
- 测试：`bash tools/test_font_scale.sh` 断言 `font_scale` 跟 DPI 走（1.00 / 1.50 / 2.00）、用户倍数算进去（96 DPI × 1.5 = 1.50）、DPI 真从系统取（喂回同一个 DPI 像素数一致）；再从**实测排版**（`PIGUI_DEMO=1 PIGUI_LAYOUT_DEBUG=1`）量：行宽按 115 → 164 → 216 像素等比长，运行时 `PIGUI_ZOOM_AT=150` 后同一条也得重新量大。
- 快捷键没变：`Ctrl+=` 放大、`Ctrl+-` 缩小、`Ctrl+0` 重置（用户倍数 0.6–2.0）；`dpi_timer`（800ms）负责跳屏/改缩放后重算。聊天行的重建重活仍延到「手停下来 150ms 后」由 `pump_timer` 做一次，重排后按比例恢复阅读位置。
- 这些改动在 submodule 里，所以 `awtk.dll` 要重编（`cmake --build third_party/awtk/build_be`）并 bump 父仓库的 submodule 指针。

## 界面语言（i18n）：代码里的英文就是 key

- **key = 英文原文**：代码里写 `TR("Open")`，`res/assets/default/raw/ui/*.xml` 里 `text="Open"`，
  其它语言在 `res/i18n/<代码>.txt` 里查（`Open=打开`）。
  缺一条翻译就显示英文原文，不会出空白、不会出乱码 —— 加文案不会先把其它语言弄坏。
- **只维护一处**：`tools/gen_i18n.py` 里的 `KEYS` 表（每行：英文 key, zh, ja, ko, de, fr, es, ru）。
  - `python tools/gen_i18n.py` 生成 7 份 `res/i18n/*.txt`（en 不生成：key 就是英文）。
  - `python tools/gen_i18n.py --check` 查代码 + XML 里用到的 key 是不是都在表里（漏了就会漏英文），
    顺便报“表里有但界面里没用到”的冱项；还会比对每行的 `%d/%s/%.0f` 格式符一致不一致（不一致必崩）。
  - `--apply` 是一次性迁移用的（把代码里的中文原文换成英文 key），现在用不到了。
- **整条左栏都是图标，不写字**：`src/app.c` 的 `s_rail_icons`（📂 🔄 🌐 ℹ️），`main.xml` 里同步写了一份，
  图标不进翻译表、也不跟着语言换。万一换成了看不懂的语言，四个入口还是认得出来；
  列表项用各语言自称 + 语言代码（`简体中文 (zh)`、`Deutsch (de)` …），标题带当前语言代码
  （`Oberflächensprache (de)`），换错了也能换回来。
- **运行时**：`src/i18n.c` 启动时读那一份 txt（一行一条，`#` 是注释，`\n` = 换行），
  按 key 排序后 `bsearch`。窗口/弹窗刚建好时 `i18n_apply_tree()` 扫一遍控件树，
  把 `text` 与 `tips`（占位提示）从英文换成当前语言；换语言后 `i18n_refresh_ui()`
  把 main.xml 里那些固定文案按名字重设，再跑一遗 `update_header/update_side_foot/refresh_sidebar_now/...`。
  **已经渲染出来的会话内容不重译**（那是用户/模型的文本，不是界面文案）。
- **语言选择顺序**：`PIGUI_LANG=<代码>` > `%LOCALAPPDATA%\piGui\lang.txt` > 系统界面语言
  （`GetUserDefaultUILanguage`）。文件不存在就不换（日志会打 `缺语言文件`）。
- **布局跟着语言走**：左栏既然全是图标就定宽 `RAIL_W = 56`，任何语言都一样（以前按 `i18n_wide_words()`
  给拉丁/西里尔字母放宽到 92，换成图标之后不需要了，那个函数留着备用）。
  会受语言影响的是**侧栏的时间列**：`"3 天前"` 很短，`"2026-11-20"`、`"vor 3 Tagen"`、`"5 мин назад"` 很长，
  所以列宽用 `SC(112)` 跟着字号走，并且**给右侧滚动条让出 `SC(14)`** ——
  不让的话时间字最后一两个字母压在 `scroll_bar_d` 上，看着就像“出界”了。
- **为什么不用 AWTK 自带的 `locale_info`**：那套要有人把全局 `locale_info()` 装起来
  （这份 AWTK 里没装，`tr` 等于原样返回），而且它的 `strings.xml` 是树形的、改一条要重编资源。
- **踩过的坑：key 里带 `=` 或开头有空格**。表是 `key=译文` 一行一条：
  key 里的 `=` 生成时写成 `\=`（`src/i18n.c` 的 `find_sep()` 只认没转义的 `=`，
  例：“Ctrl+= …”、“… set PIGUI_SOFT=1.”）；key 开头的空格**不能 trim**（
  “  Enter sends …” 这种项首缩进是文案的一部分），所以加载器只去行尾 `\r`。
  `python tools/gen_i18n.py --check` 会用跟 C 一样的规则把生成的表读回来比对，
  对不上就报“读不回来”（上次就是这四条 key 静默退回了英文，关于框里中英混杂）。
- **时间的单数/复数是两条 key**：`"%lld day ago"` / `"%lld days ago"`（`format_relative_time` 按数值挑）。
  只用一条就会打出德语的 `vor 1 Tagen` 这种病句；中文/日文/韩文两种写法一样，俄语用不分单复数的缩写
  （`%lld дн. назад`）。分分钟/小时那两档用缩写（`min`/`h`），没有语法问题。
- **加一门语言**：`src/i18n.c` 的 `s_langs` 表加一行（代码、该语言自称、英文名）+
  `gen_i18n.py` 里加一列 + `i18n_system_lang()` 里加个 `LANG_XXX` 分支 → 跑 `gen_i18n.py`。

## 会话与进程：用户正在跑的那一轮不能被打断

规则（用户要的）：**只有“停止”按钮会中断**。点别的会话、在跑的时候再提交，都不能打断当前这轮。

pi 的 RPC 是“一个进程 = 一个会话”：`switch_session` 内部 `teardownCurrent()` → `session.abort()`，
所以在跑的时候发 `switch_session` **就是打断**。于是 `src/app.c` 改成
**一个会话一个 pi 进程**（`static worker_t s_wk[WORKER_MAX]`，4 个位置）：

- `open_session()` 三条路：
  - 目标会话**已经有进程**（在跑或空闲）→ `worker_promote()` 接回它：转录按它的历史重建，
    还在跑就继续看实时输出（不重开、不打断）。
  - 前台进程**空闲**且同项目 → 复用它的进程发 `switch_session`（没东西在跑，打断不了什么）。
  - 前台进程**正在跑** → `worker_demote()` 转后台继续跑，另起进程 `pi --mode rpc --session "<会话文件>"`
    绑目标会话（跨项目也一样：`--session` 带 cwd 起新进程，不去碰原来那个）。
- 在跑的时候再提交 → 发 **`follow_up`**（不是 `prompt`），pi 在本轮结束后自动开始这一轮；
  界面上加一条“已排队：当前这轮结束后自动开始”。不用 `streamingBehavior:"steer"`（那是改道/打断）。
- 后台进程也要读管道（`pump_bg_processes()`，每泵 60ms），不然它的 stdout 堆在管道里、事件全卡住；
  后台记录只更新它自己的 `streaming` 和侧栏标记，**绝不碰前台转录**（`on_record_bg()`）。
- 后台会话的扩展弹窗（confirm/input/select…）标题前缀“（后台会话 xxx）”，
  应答必须回到**提问的那个进程**（`s_ui_pi`），否则那一轮会一直等下去。
- 侧栏项目行右边的「+」→ `new_chat_in_folder()` 三条路（同样不打断正在跑的）：
  当前项目且进程活着 → 在它上面发 `new_session`；这个文件夹已有活着的进程（后台）→
  `worker_promote()` 接回它再 `new_session`；否则 `start_process(dir)`（不绑 `--session`，
  pi 自己新建会话文件，前台照旧转后台）。折叠标记现在是 ▸/▾，“+”只表示新建会话。
  **行里的子按钮点完必须返 `RET_STOP`**：否则 `list_item` 自己还会补发一次 EVT_CLICK，
  项目会被顺手折叠（`widget_on_pointer_up_impl` 只在子控件返 RET_STOP 时不发 after_children）。
- 侧栏：正在后台跑的会话行显示“（运行中）”，脚注显示“后台 N 个会话在跑”；
  跑完弹一条 toast「后台会话跑完了：标题」（`agent_settled` 只在 streaming→空闲的跳变上弹一次）。
- 4 个位置都在跑：`worker_slot()` 先回收**空闲**的后台进程（正在跑的一个都不关），回收不到就报“先停一个”。
- **降后台之前必须 `worker_fg_sync()`**：否则它身上的会话文件还是空的，之后再点这个会话认不出是这个
  进程，会再起第二个进程绑**同一份会话文件**（两个 pi 写同一个会话，实测发生过）。
- 新建的会话文件落盘比 `get_state` 晚，泵里的 `catalog_ensure_session()`（自己限流 1s/3s）会补扫，
  有行之后才点得回去；第一条消息落盘后要再补扫一次才有标题。
- 路径比较一律用 `sessions_path_same()`：pi 报的是正斜杠，磁盘扫描出来带反斜杠，命令行传进来的又是另一种，
  `tk_str_eq` 会把同一个项目拆成两组（侧栏出现两个同名项目，其中一组永远“（无会话）”）。
- 每个项目的会话列表按 **mtime 倒序**留最近 40 条。以前是边扫边截（文件名以时间开头 = 目录顺序就是时间正序），
  结果留下的是**最旧的 40 条**，刚建出来的会话在侧栏里看不到。
- 一个后台会话 = 一个独立 `pi` 进程（Node），它自己的内存另算；本程序这边只多几条管道和状态。
- 开发钩子：`PIGUI_SEND2="..." PIGUI_SEND2_MS=毫秒`（跑的时候提交第二条，验证排队）、
  `PIGUI_CLICK_TEXT=子串 PIGUI_CLICK2_MS=毫秒`（按标题点侧栏行，验证“点回正在跑的会话 = 接回它自己的进程”）、
  `PIGUI_CLICK_PLUS=0,1,0`（隔 `PIGUI_CLICK_PLUS_MS`（默认 2.5s）点一个项目行右边的「+」，验证“在这个文件夹下新建会话”且不会顺手折叠；
  它从窗口层发 POINTER_DOWN/UP 走完整命中测试，比 `PIGUI_CLICK` 那种直接 `widget_dispatch` 更真）、
  `PIGUI_CLICK_MANY=3,5,7`（每 4 秒点一行，压进程池）、`PIGUI_ROWS=1`（打侧栏行编号 / 会话数 / 运行中标记）、
  `PIGUI_POS=1`（打整棵控件树的名字/类型/**中心坐标**，`tools/typeit.exe --clickwin` 直接拿它点），
  `PIGUI_PICK=1`（隔几秒自动按「打开」，专门用来看原生选文件夹框；原生模态框会停住主循环，只能从外面关）。

## 打开历史会话

- 侧栏点会话行 → `open_session()`：先看有没有现成进程（见上一节），没有才起进程 / 换 cwd。
- **关键：切换会话后必须 `get_messages` 重新拉历史**（否则界面看起来“点了没反应”）；
  启动 pi 后也会拉一次 `get_messages`，恢复上次会话的内容。
- `chat_rebuild()` 之后会滚到最新一条，避免残留的旧 `yoffset` 把列表顶进空白区域。
- **历史消息分页**：`get_messages` 的全部消息会留在 `a.msgs_json`，先只渲染最近 **120** 条（`MAX_LOAD_ITEMS`）；
  顶部有一条“上面还有 N 条更早的消息”提示，**向上滚到头会自动加载下一页**（`load_earlier()`），
  加载后按新增高度补偿 `yoffset`，阅读位置不跳。
- 侧栏会把**当前会话行自动滚进可视区**（`refresh_sidebar_now()` 里比较 `yoffset`），长列表里不会看不到高亮项。
- 开发钩子：`PIGUI_CLICK=1` 会在 2.5s 后自动打开侧栏第 N 个会话（验证这条链路）；
  `PIGUI_TOP=1` 会在 5s 后把聊天区滚到顶（验证自动加载更早消息）。

## 删会话 / 停进程：默认可反悔，最多确认一次

**删**（会话文件挪进回收目录）和 **停 pi**（只关进程，会话文件不动）是两件事，分开给。点之前状态点和状态词就先说清楚是哪种。

每个会话三态（`src/app.c` 的 `session_state()`）—— 配色用 B 方案「设备指示灯」：

| 状态 | 点 | 状态词 | 意思 |
|---|---|---|---|
| 运行中 | 绿 `#5FB27A` 实心 | `运行中`（一直占着时间那列） | 这一轮真在跑 |
| 已打开 | 黄 `#D9A05B` 实心 | 悬停时显 | pi 进程在，闲着 |
| 未打开 | 灰 `#6E6E6E` **空心** | 悬停时显 | 没进程 |

颜色从不是唯一通道：实心 / 空心 + 文字的区分对色觉弱者也在（红只留给破坏性动作，所以「未打开」不是红）。
`session_state()` 先查**前台**那个 `a.pi` —— 当前打开的会话不在后台 worker 数组里，早先按后台查会读成「没打开」
（行上是空心点、右键菜单里没有「停止 pi」，是真 bug）。

删除规则：

- 单条、没在跑 → **不弹确认框**。文件挪进 `%LOCALAPPDATA%\piGui\trash\<YYYYMMDD-HHMMSS>\<项目>\<文件>`，
  输入框上方浮一条 10 秒的撤销条（鼠标停上去倒计时就暂停）。开着但没在跑的也一样。
- 一批，或里面有在跑的 → M02 确认框：`取消` / `只停止` / `挪到回收`。那儿 **Enter 不删**（要 Tab 到红色那颗）。
- 停**运行中**的会话确认一次（M03，`Enter` = 停，因为没东西被毁掉）；停**已打开**的直接停，不确认。
  停止不删文件，也不出撤销条。
- 一次操作只确认一次：在 M02 里选「只停止」不会接着再弹 M03。
- 反悔：撤销条、`Ctrl+Z`、右键 → `撤销刚才的删除 (N)`。只有最近那一批能撤（每次删除开头 `undo_clear()`），
  放回原位时不覆盖同名文件。
- 真要删干净只有 `PIGUI_PURGE=1`。两个方向都不覆盖。

多选和键盘（侧栏；输入框里有焦点就不抢）：`Ctrl+A` 全选、`Esc` 退出多选、`Del` 删、`↑`/`↓` 移行焦点、
`Ctrl+点` 勾选、`Shift+点` 连选。勾选故意只给鼠标：`Space` 原来是「勾焦点行」顺带把整列切进多选态，误触一下很难发现、
也不知道怎么退。复选框是**真控件**、自己挂 `EVT_CLICK` —— 按坐标判热区不可靠
（AWTK 给行的指针事件 x 不是行内坐标），点标题会变成勾选。SDL 主循环不给指针事件填修饰键，所以
`s_mod_ctrl`/`s_mod_shift` 从键盘事件里镜像（`EVT_KEY_DOWN_BEFORE_CHILDREN` / `EVT_KEY_UP_BEFORE_CHILDREN`）。

右键菜单（`res/assets/default/raw/ui/dlg_menu.xml`）是真上下文菜单，不是对话框：没有过滤框、满宽扁平行、
发丝分隔线、右对齐快捷键、破坏性项 muted red、禁用的项留着并且点了会说明为什么不能点。样式取自
**Linear.app** 设计系统（`design-md` skill），令牌对照在 `docs/ixd/phase6-visual.md` §6.9 和 `page-M01.md` §11。
键盘：`Esc` 关、`↑↓` 跳过禁用项、`Enter`/`Space` 选中。

`catalog_scan()` 入口会先把整张表清掉重建（顺手记下手动加的项目）。以前它是**往下追加**的，于是每次删除 / 停止 /
撤销（都会触发重扫）都把侧栏行重复一遍（3 个会话报成 5 个）—— 这就是「删完列表反而变长」的原因。

以前**右键一按，那行的高亮就没了**：AWTK 开窗那段有个动作——新窗口里没光标，就给原来悬停的控件补发一个
`EVT_POINTER_LEAVE`（`window_manager_default.c`）——菜单弹在光标右下角，光标永远不算“在菜单里”，而光标不动又不会有
`EVT_POINTER_ENTER`。现在 `hover_reapply()` 在菜单开、关时重跑一遍 AWTK 自己那条“鼠标进窗口”的路
（`input_device_status_on_pointer_enter`），跑之前先把 `ids->last_x/last_y` 挪开一格：那条路里有个“坐标没变就丢掉
这次 MOVE”的判断，而这事的重点就是光标没动。自己直接给那行发 `EVT_POINTER_ENTER` 不行：AWTK 记的悬停链
（`widget->target`）还是空的，下一次真移动就不会补发 LEAVE，变两行一起亮。

测试：`tools/test_del_v2.sh`（直接删 / 撤销条 / `Ctrl+Z` / 停运行中要确认 / 停已打开不确认）、
`tools/test_del_session.sh`（菜单删一条 + 菜单撤销 / 批量删 / 项目行菜单 / 撤销条）、
`tools/test_dlg_fit.sh`（关于框 / 右键菜单 / M02 在德语 + 缩放下都在窗口里）、
`tools/test_hover.sh`（右键不该弄掉行上的悬停高亮）。全是真鼠标真按键（`tools/typeit.exe`）。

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

## 缺字形 / 乱码怎么处理

AWTK 一个 `font_t` 只用一张 face，缺字形直接画成空白（现象就是“有些字不见了”）。
`src/fonts.c` 的做法：

1. **自己解析字体**（只读文件）：`cmap` format 0/2/4/6/12 判断“这个字体有没有这个码点”，
   `hhea/hmtx + cmap` 取 advance 判断“是不是等宽”。
   注意 **`post.isFixedPitch` 不可靠**：宋体/黑体/MS Gothic 全是 0，只能用度量推
   （中日韩同宽 + 拉丁 `i`/`W` 同宽 → 等宽）。
2. **逐字回退**（见上一节）：一个 label 里混排中日韩/符号/emoji 都能各用各的 face，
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

## emoji 现在到什么程度

- **能显示了**（黑白轮廓）：链里有 `piEmoji`（本机是 `C:/Windows/Fonts/seguiemj.ttf`），
  FreeType 光栅 + HarfBuzz 整形，代理对正确合成一个码点：
  `U+D83D 21x21 adv=26 有位图`（截图里用户消息里的 `😀👍🔥` 就是它）。
- **还不是彩色**：AWTK 新不新版都没有彩色字形支持 —— `src/` 里没有 `emoji`/`COLR`/`CPAL`/`CBDT`/
  `FT_LOAD_COLOR` 相关代码，自带的 `3rd/freetype_single_header` 仍是 **FreeType 2.4.11（2013）**，
  `FT_LOAD_COLOR`(2.5+) / `FT_Get_Color_Glyph_Palette`(2.10+) 都没有；
  HarfBuzz 只管 shaping，不管颜色。
  （`glyph_format_t` 里有 `GLYPH_FMT_RGBA`，`vgcanvas_cairo.c` / `vgcanvas_nanovg_soft_text.inc` 也有
  `case GLYPH_FMT_RGBA:` 分支，但**没有任何 loader 产出 RGBA 字模**，而且我们用的 NANOVG_PLUS/GL3
  路径把 `g->data` 当 alpha 面具传给 `nvgp_glyph`，不看 format。）
- 要做彩色的两条路（都还要动 AWTK，补丁开在子模块里）：
  A. 在 piGui 里自己解 `COLR`(v0)+`CPAL`（`seguiemj.ttf` 就是这套），把每层轮廓用自带的 stb_truetype
     光栅成 alpha、按调色盘合成 RGBA 字模，再给 `vgcanvas_nanovg_plus_fill_text_by_glyphs` 加
     `GLYPH_FMT_RGBA` 分支（用 `nvgp_create_image_rgba` + `nvgp_image_pattern` 贴上去）。
  B. 把自带 FreeType 换成现代版（amalgamation 2.13），用 `FT_LOAD_COLOR` + palette API（顺便拿到更好的
     hinting，但重编成本高）。

## Markdown 渲染（md4c）

AWTK 自己没有 markdown 解析器（`rich_text` 只是行内富文本标签，不是块级解析）。
现在用 **md4c**（子模块 `third_party/md4c`，MIT，CommonMark + GFM，零依赖，只编一个 `md4c.c`）。
事件流正好映射成“一个块一个 label”（`src/chat.c` 的 `chat_render_markdown()`）：

| 语法 | 渲染 |
| --- | --- |
| 段落 | `t_md`，段内软换行**保留**（会话里换行有意义，不做 CommonMark 的软换行合并） |
| 标题 H1-H6 | `t_head`（H1-H3 更大），按 `level` 分级 |
| 无序/有序列表 | `• ` / `1. ` 前缀，按嵌套深度缩进（每级 14px×缩放） |
| 任务列表 `- [x]` | `☑ ` / `☐ `（彩色 emoji 字体接手绘框） |
| 引用 | `t_dim`（暗一档）+ 左缩进 |
| 表格 | 等宽字体 + 底色块；整张表画网格（上/下行 + 每行分隔 + `│` 分列），列宽按**实测像素宽**对齐（见下） |
| 围栏代码块 / HTML 块 | `t_code` + `code_well` 底色块 |
| 分割线 | 一行 `─`（`t_dim`） |
| 行内 `**粗体**` `` `代码` `` `~~删除~~` `[文字](url)` | **真样式**：一行按样式切成多个 label（`t_md_bold` / `t_md_code` / `t_md_link` / `t_md_em` / `t_md_strike`，引用里对应 `t_dim_*`），自己按实测像素宽排到同一行 |

细节：

- **表格列宽按实测像素宽算**：单元格里 CJK 常常来自另一张 face，它的 advance 不是等宽拉丁的严格 2 倍，
  按“字符格”估会整列错位。现在用同一个样式 + 同一条回退链把每个单元格 `label_resize_to_content` 量一遍，
  再按像素差补空格；总宽超出可用宽度就退回“不补齐、只加 `│` 分隔”，让它自然换行。
- 只有 `settled`（消息结束）的助手消息走 markdown；**流式过程中用整段纯文本**，省得每个 chunk 重解析重排版。
- 表格单元格上限 12 列 × 16 行；超了就不补齐（避免为超大表格做虚拟滚动）。
  单元格里只去标记（`**粗体**` 显示成“粗体”）：整列对齐靠补齐空格，套样式会让实测宽度对不上。
- **行内样式怎么排**：AWTK 一个 label 只能一个样式，`rich_text` 又不能在排版前问出高度（它只在 paint 时算），
  所以自己做了个小排版器（`md_emit_inline()`）：md4c 的 span 进出记录当前样式 → 文本切成 `md_run_t` 段
  → 按“中日韩/全角/emoji 一字一断、拉丁一个词一断”分单元并用隐藏 label 量宽 → 超宽就换行（行尾空格丢掉）
  → 每段一个 label 按 x 偏移贴上去，行高取该行最高的一段。没有 span 的段落仍走原来的单 label 路径。
- **真粗体**：`src/fonts.c` 里再挂一条 `default_bold` / `mono_bold` 回退链（成员 = 真 Bold face + 原链全部成员），
  机器上有 `msyhbd.ttc` / `consolab.ttf` 就用；一张 Bold face 都找不到时链内容和普通链一样，只是标题不再“加粗”，不会缺字。
- 代码块里的行首缩进保留（`code_text_keep_indent`），markdown 的缩进列表不会吃掉代码缩进。

## 聊天区选字复制（拖选 / 双击 / `Ctrl+C`）

聊天区是一堆 label 加自绘代码块，选区在 `src/chat.c` 的“文字选择”那一节。能用的：拖选（半行、跨行、跨叶子：
正文→语言标签→代码块）、双击选词、三击选整行；`Ctrl+C`、右键菜单里的「复制选区 / 复制这条」、每个代码块右上角
一个「复制」按钮（点了变“已复制”，1.2 秒后变回去）。点空白处或按 `Esc` 清选区。

实现上每个坑都真踩过：

- **事件挂在窗口上的 `*_BEFORE_CHILDREN`**（`POINTER_DOWN/MOVE/UP`）。工具行自己的 pointer 处理会 `RET_STOP`，
  挂在 scroll view 上就一个事件也收不到。
- **选区存的是“键”，不是控件指针**：键 = `item_t::uid × 100000 + 行内第几个叶子`（存在控件属性 `pi_seq` 里；
  `uid` 是 `src/model.c` 里进程级不重复的号，因为 `seq` 换会话会从头数）。流式刷新时每几帧就重建一批控件，
  存指针就变成“刚选了几个字就没了”（销毁钩子把选区清了），晚一步还是野指针。`chat_layout()` 会复查两个锚点那两条
  还在不在，删了行、换了会话就作废选区，不拿旧键去套新内容。
- **偏移按叶子类型各自算**：`code_view` 用 `hl_doc_t::text` 的字节偏移，label 用 `widget_t::text` 的 UTF-16 下标。
  只在复制时才转成 UTF-8；跨叶子的几段之间补一个 `\n`。
- **谁在前谁在后靠键比大小**，不靠遍历控件树（`SEQ_ROW_STRIDE = 100000`，大于每行叶子数）。
- **高亮由叶子自己画**：label 在 `EVT_BEFORE_PAINT`（画在字底下），`code_view` 在自己的 paint 里、画在 token 前——
  这样不用换算 scroll view 的偏移。
- **命中测试必须照搬 AWTK 运行时的字号**，不能拿样式里的数：`leaf_font_px()` 重算 `standard_font_size` +
  `font_scale` + 度量折算，换行过的视觉行用 `line_parser` 重算（`leaf_lines()`），否则蓝底一行偏几个像素。
- **临时 `glyphs_t` 得活过量宽这一步**：`leaf_lines()` 只管交出来，`leaf_lines_done()` 才释放——在里面释放就是
  use-after-free，`leaf_measure()` 还要用。
- **双击/三击计数单独存**（`s_click`），比的是叶子“键”：清选区太常见（点空白、`Esc`、重建），跟着选区一起清就永远
  数不到第二下。
- `Ctrl+C` 只在“有选区”而且“不在输入框里打字”时才接管。“在不在打字”看的是**输入法的目标**
  （`input_method()->widget`），不是 `win->key_target`：点输入框只会设 IME 目标（key_target 还是个普通 view），
  拿旧那个判断，在输入框里按 `Ctrl+A`/`Ctrl+C` 就变成“全选会话”了。
- 右键不清选区：这套 SDL/AWTK 下右键发的是 `EVT_CONTEXT_MENU`，没有一整套按下/抬起过程可以挂“清除”。
- 回归：`tools/test_sel_copy.sh`（11 项真鼠标用例：半行复制、双击选词、代码块「复制」按钮、右键「复制选区」、
  点空白与 `Esc` 清选区、跨叶子、输入框里的 `Ctrl+C` 仍归输入框、空格不该进多选、选区活过 6 秒流式刷新、不崩）。
  `PIGUI_SELDEBUG=1` 会打每次按下、命中的叶子偏移、连击展开的范围。

## 输入框附件（图片 / 文件）：只把路径交给 pi

- **一律只传路径**：附件（图片也一样）只把绝对路径追加到消息文本里
  （`附件（请用工具读这些文件）：\n- <路径>`），pi 自己用 `read` 工具去读 —— pi 的 `read` 本身认图片
  （jpg/png/gif/webp/bmp，读出来当附件）。以前图片要客户端读文件 + base64 塞 `prompt.images`：
  几 MB 进内存、卡在 5MB 上限，而且除图片以外的文件根本发不出去。
- 三个入口（都在 `src/clip.c` + `src/app.c`）：
  - **附件** 按钮 → 系统文件框，可多选（`GetOpenFileNameW`，`clip_pick`）。AWTK 自带的
    `file_chooser` 在 MinGW 下不可靠，别用。
  - **拖文件进窗口**（SDL 的 `EVT_DROP_FILE`）。
  - **Ctrl+V 粘贴**（在 `on_input_key` 里拦，只拦“剪贴板里有附件”的情况）：
    - 资源管理器里复制的文件（`CF_HDROP`）→ 直接取原路径；
    - 只在内存里的图片（截图：`CF_DIBV5` / `CF_DIB` / `CF_BITMAP`）→ 自己把 DIB 解码成 RGBA8888
      存成临时 PNG，把生成的路径当附件；
    - 普通文字 → 不拦，交给输入框自己粘贴（别把 Ctrl+V 抢过来）。
- 临时图片：目录 `%TEMP%\piGui`（`PIGUI_PASTE_DIR` 可换），文件名 `paste-YYYYMMDD-HHMMSS-NN.png`；
  启动时 `clip_clean_temp(7)` 清掉 7 天前的 `paste-*`。
- DIB 解码支持 1/4/8/16/24/32 bpp 与 `BI_BITFIELDS`；GDI 的 32 位位图 alpha 全是 0（不是真透明），
  整张全 0 就强制当不透明，否则截图存出来一片空白。`CF_BITMAP`（HBITMAP）先 `GetDIBits` 转 DIB。
- 限制：最多 8 个；同一个文件不重复加；发送后自动清空。图片不再判大小（不读文件内容）。
- 开发钩子：`PIGUI_PASTE=1`（3 秒后模拟一次粘贴附件）、`PIGUI_ATTACH=<路径>`、
  `PIGUI_KEY="ctrl+v,enter"`（往窗口发合成按键，见“测试辅助”）。
  `tools/setclip.exe img [秒] | files <秒> <文件...> | text <秒> <文本>` 往剪贴板放东西。

## 测试辅助（tools/）

- `tools/fakepi.js`：假 pi（走同样的 RPC 协议），用来触发扩展弹窗与状态。
  `PIGUI_PI_CMD="node tools/fakepi.js select" ./pigui.exe` → `confirm|input|editor|select|notify`
- `tools/shot.ps1` / `tools/crop.ps1`：截图、裁剪，用来肉眼核对布局。
- `tools/winact.ps1`：对窗口下命令（`-Action restore|max|resize`），验证缩放与最大化。
- `tools/keys.ps1`：往窗口里发快捷键，例：`-Keys "^=" -Repeat 2`（即 Ctrl+= 两次，验证即时字号缩放）。
- `tools/fakemd.js`：假 pi，吐一段 markdown（标题/表格/列表/代码块/emoji）验证渲染；
  `PIGUI_PI_CMD="node tools/fakemd.js" PIGUI_FAKE_TEXT=$'...' ./pigui.exe` 可自定义文本。
- `tools/setclip.c`（编成 `setclip.exe`）：往剪贴板放图片 / 文件（`CF_HDROP`）/ 文字，`img|files|text`，
  第二个参数是“持有几秒”，用来自动测 Ctrl+V 粘贴附件。
- **`SendKeys` 在这种环境送不进 SDL 窗口**（实测一条按键都收不到），所以键盘相关的回归用
  `PIGUI_KEY="ctrl+v,enter,ctrl+="`：从窗口这层调 `widget_on_keydown`，走的还是真实链路。
  配套 `PIGUI_KEYDEBUG=1`（打每个按键与 AWTK 读到的剪贴板文本）、`PIGUI_LAYOUT_DEBUG=1`（打按钮排怎么拆）。
- `tools/typeit.c`（编成 `typeit.exe`）：用 `SendInput` 注入**真**键盘/鼠标。
  `--text/--enter/--esc`，`--click x y`（屏幕坐标），`--clickwin x y`（**窗口客户区坐标**，
  就是日志里 `PIGUI_POS=1` 打出来的那种），`--move x y` / `--movewin x y`（**只挪鼠标不按键**，测悬停只有这个），
  `--dragwin x1 y1 x2 y2`（按下→中间挪 14 步→抬起：选字得让 AWTK 看到挪动），`--dblwin x y`（双击），
  `--where`（打窗口矩形/客户区原点/DPI），`--raise`（拉到最前）。
  为什么不用 `keys.ps1` 那种 `SendKeys`：那是 WM_ 假按键，原生选文件夹对话框里也不落。
  编：`gcc -Wall -O1 tools/typeit.c -o tools/typeit.exe -luser32`。
- **`tools/test_new_folder.sh`：真鼠标回归脚本**（只给开发跑）。用 `PIGUI_POS=1` 仍坐标从日志里抓
  （不写死，缩放一变也不会对不上），然后点：“打开”→选框→输入路径→回车，验证“选文件夹→在那个
  文件夹里起 pi”；再点项目行的「+」（验证不会顺手折叠）；再点项目名（验证折叠）。
- **`tools/test_sel_copy.sh`：选字复制真鼠标回归脚本**（只给开发跑）。假 pi（`tools/fakemd.js`）发一段带正文+代码块
  的回答，坐标全从 `PIGUI_POS=1` 日志里抓，每做完一个手势就断言**剪贴板内容**：拖半行、双击选词、代码块
  「复制」按钮、右键「复制选区」、点空白与 `Esc` 清选区、跨叶子拖选（段间补换行）、输入框里的 `Ctrl+C` 仍归输入框、
  空格不切多选，以及选区得活过 6 秒的流式重建。
- **`tools/test_lang.sh`：多语言真鼠标回归脚本**（只给开发跑）。
  用 `PIGUI_LANG=de` 启动验证读到 de 的表、左栏仍是定宽（图标按钮不该跟着语言变宽）；再点 🌐（`btn_lang`）→ 抓弹窗里列表项的坐标→点
  Deutsch → 验证真的换了语言、并存进了 `lang.txt`；最后用 `PIGUI_LANG_PICK=ja` 验证换完重画不崩。
- **`tools/test_side_times.sh`：侧栏会话时间的回归脚本**。造 5 个假会话（修改时间：现在/7 分/3 小时/3 天/20 天），
  用 `PIGUI_ROWS=1`（日志现在带 `时间=xxx`）验证不是“全部刚刚”，而且 20 天前那条打的是今年日期。
- `tools/ptest.c`：单独验证 `CreateProcessW` + 匿名管道启动子进程（排查启动失败时用）。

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
- **表格里的空格补齐别按字符数**：见“Markdown 渲染（md4c）”，用实测像素宽。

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
