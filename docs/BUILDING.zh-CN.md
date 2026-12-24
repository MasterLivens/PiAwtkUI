# 构建、打包与运行

用 [AWTK](https://github.com/MasterLivens/awtk)（zlgopen/awtk 的 fork，就是 `third_party/awtk` 子模块锁的那份）写的 [pi](https://pi.dev) 编码代理桌面客户端。支持 Windows（MinGW）、Linux 与 macOS，通过 pi 的 JSONL RPC 模式（`--mode rpc`）与 pi 进程通信。

Linux 与 macOS 的发布构建跟 [`.github/workflows/build.yml`](../.github/workflows/build.yml) 一致。Linux 上 [`tools/build_linux.sh`](../tools/build_linux.sh) 走同一条 FreeType → AWTK → piGui（那边 `AWTK_BACKEND_PLUGINS=OFF`；Windows 用下面的插件后端）。

产品介绍：[README.zh-CN.md](../README.zh-CN.md)。架构：[INTERNALS.zh-CN.md](INTERNALS.zh-CN.md)。日志和踩坑：[TROUBLESHOOTING.zh-CN.md](TROUBLESHOOTING.zh-CN.md)。English: [BUILDING.md](BUILDING.md).


## Contents

- [构建](#build)
- [打包 portable 版](#packaging)
- [运行](#running)
- [引导安装 Node.js 和 pi](#guided-install)
- [手工验收注意](#manual-testing)
- [测试辅助（tools/）](#test-helpers)

<a id="build"></a>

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

<a id="packaging"></a>

## 打包 portable 版

- 版本号只有一处：`CMakeLists.txt` 里的 `PIGUI_VERSION`。关于页、exe 属性、包名、git tag 全用它。
- 打包：`powershell -File tools/pack.ps1`（版本从 CMakeLists 读，也可 `-Version 0.0.2`）
  → `dist\piGui-<版本>-win-x64\` 加同名 zip（约 6MB）。脚本会顺手核对 exe 里的文件版本跟包名对不对得上。
- 包里的 Binary：`pigui.exe`（md4c 静态在里面）、`awtk.dll`（AWTK 内核 + FreeType + HarfBuzz + cJSON 全静态）、
  `awtk_be_gl3.dll`（GPU 渲染后端）、`awtk_be_soft.dll`（软件渲染后端）、`SDL2.dll`，
  以及 MinGW 运行库 `libstdc++-6.dll`、`libgcc_s_seh-1.dll`、`libwinpthread-1.dll`；
  加 `res\assets\default\raw\{ui,styles,fonts}`、**`res\i18n\*.txt`**（翻译表，缺了就只剩英文）、`README.md`、`README.zh-CN.md`、`THIRD-PARTY.md`、`LICENSE`。
  脚本还会写一份短的 `README.txt`（怎么启动、日志在哪）。
  少了哪个后端 dll 就少一条渲染路（`tools/pack.ps1` 会提）。
  `tools/pack.ps1` 会用 `objdump -p` 递归扫描所有 exe/dll 的非系统依赖并自动补进包里，
  最后再复扫一遍，发现还有缺的非系统 dll 会直接报错停止。
- 便携：资源找的是“exe 旁边的 `res`”（`setup_res_root()` 依次试 cwd/res → exe 旁 res → exe 上一级 res → …），
  整个目录拨到哪都能跑（实测从别的 cwd 跑包里那份没问题）。不带微软字体（运行时读系统的），也不带 pi。
- exe 属性里的版本号来自 `version.rc.in`（windres 编进 exe）。**别在里面写中文**，windres 的代码页会翻车；
  同理 `tools/*.ps1` 里有中文就得存成 **带 BOM 的 UTF-8**，否则 PowerShell 5.1 当 GBK 读，直接解析错误。
- 发版四步：改 `PIGUI_VERSION` → 重新 configure + build（RC 里的版本必须重新 configure 才会进 exe）
  → `tools/pack.ps1` → `git tag -a v<版本> -m "..." && git push origin v<版本>`，
  再把 `dist\piGui-<版本>-win-x64.zip` 传到那个 tag 的 Release 上（zip 不进 git，`dist/` 已 gitignore）。

<a id="running"></a>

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
| `PIGUI_LOG=<路径>` | 启动日志写到指定文件（见 [日志](TROUBLESHOOTING.zh-CN.md#logs)） |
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

<a id="guided-install"></a>

## 引导安装 Node.js 和 pi

桌面客户端在没装 pi 时也会打开。启动时若 `pi_is_installed()` 为假，piGui 写一条系统消息并弹出安装条（`src/app.c` 的 `install_bar_show()`）。先查 pi，只有 pi 自己启动不了才查 Node.js（`src/pi.c` 的 `pi_is_installed()` / `pi_has_node()`）。在某个文件夹里 `start_process()` 启动失败，也会弹出同一条。

安装条只有一颗按钮：

- 没有 Node.js（`node` 和 `npm` 都要有）：**安装 Node.js**。
- 有 Node.js、没有 pi：**安装 pi**。

点下去之后，安装进程的输出流进聊天区里一条默认展开的工具行（ANSI 颜色码会去掉）。进程没结束时按钮是灰的。Node.js 装完**不会**自动接着装 pi：按钮改成 **安装 pi**，等你再点一次。pi 装好之后，如果当时有一个等待中的文件夹，piGui 就在那里把 pi 拉起来；没有的话，提示你点左上角的文件夹按钮。

### Windows

- **Node.js。** `winget install -e --id OpenJS.NodeJS.LTS`，带上 `--accept-source-agreements --accept-package-agreements`，经 `cmd.exe` 启动，并且 `CREATE_NO_WINDOW`（不闪控制台）。`C:` 剩余空间不足 4 GB 时，另找一块至少还有 512 MB 的固定磁盘，给 winget 加上 `--location <盘符>:\nodejs`，并把这个目录记下来，后面找 `node.exe` / `npm.cmd` 才找得到。`C:` 空间够就装到 `%ProgramFiles%\nodejs`。之后的查找顺序：`PATH`、记下的目录、`%ProgramFiles%\nodejs`、`%LOCALAPPDATA%\Programs\nodejs`。
- **没有 winget。** 浏览器打开 <https://nodejs.org/>，安装条留着，装完 Node.js LTS 再点一次。
- **pi。** `npm install -g @earendil-works/pi-coding-agent`，并把这份 npm 所在目录加到 `PATH` 前面。
- **npm 失败。** 改走 `powershell -NoProfile -ExecutionPolicy Bypass -Command "irm https://pi.dev/install.ps1 | iex"`。

### macOS

- **Node.js。** `PATH` 里有 `brew` 就跑 `brew install node`。没有 Homebrew 就 `open https://nodejs.org/`，并提示装好 LTS 后重启 piGui。
- **pi。** 同一条 npm 全局安装。
- **npm 失败。** `curl -fsSL https://pi.dev/install.sh | sh`。

### Linux

- **程序自己不装 Node.js。** 按钮会告诉你先到 <https://nodejs.org/> 装 Node.js，除非你自己设了 `PIGUI_NODE_INSTALL_CMD`。
- **pi。** 同一条 npm 全局安装；失败后和 macOS 一样走 `https://pi.dev/install.sh`。

### 覆盖命令

| 环境变量 | 作用 |
| --- | --- |
| `PIGUI_NODE_INSTALL_CMD` | 整段换成你自己的 Node.js 安装命令 |
| `PIGUI_PI_INSTALL_CMD` | 整段换成你自己的 pi 安装命令 |
| `PIGUI_SIMULATE_NO_NODE=1` | 假装没有 Node.js（若 pi 自己能启动，仍以 pi 的检查为准） |
| `PIGUI_SIMULATE_NO_PI=1` | 假装没有 pi |

npm 失败时聊天区那句话写的一直是 `https://pi.dev/install.ps1`。Linux 和 macOS 上真正拉起的是 `install.sh`。

<a id="manual-testing"></a>

## 手工验收注意

**不要把 piGui 的项目目录设成你当前 pi 会话所在的目录**（比如就在 `D:/Work/piGui` 里跑本仓库的会话时）。
pi 按 cwd 分会话，piGui 启动的 pi 会接管的当前会话，两边互相干扰。
验收请用别的项目目录，例如 `./pigui.exe D:/Work/piGui_scratch --send "..."`。

<a id="test-helpers"></a>

## 测试辅助（tools/）

- `tools/fakepi.js`：假 pi（走同样的 RPC 协议），用来触发扩展弹窗与状态。
  `PIGUI_PI_CMD="node tools/fakepi.js select" ./pigui.exe` → `confirm|input|editor|select|notify`
- **UI 自动化（AWTK appium 代理）**：`tools/uiauto_test.py` 走真实 pi 测“新建会话/发消息/落盘”；
  `tools/uiauto_switch_test.py` 配 `tools/fakepi_switch.js` 确定性测会话切换（空闲 `switch_session`、
  失败回滚、前台在跑时另起 `--session` 进程、点回后台会话接回原进程）；
  `tools/uiauto_mention_test.py` 测输入框 `@` 文件补全（弹层、过滤、Enter/Tab/鼠标、目录继续补全、带空格引号路径）；
  `tools/uiauto_remote_test.py` 在「远端主机」界面点「启动服务」拉起内置 `pigui-agent.js`，验证 mDNS 发现、添加主机、远程会话打开/发 prompt，并验证退出时保留服务提示；
  `tools/uiauto_url_image_test.py` 发送带图片 URL（`https://.../*.png`、`//host/*.png`、UNC 路径）的工具结果，验证界面仍保持响应（回归：扫描图片路径时把 URL 当成 Windows UNC 网络路径卡死主线程）；
  `tools/uiauto_concurrent_test.py` 并发运行 3 个假 pi 会话并让它们同时经历真实工作轮次（thinking/text 流式输出 + 工具调用），期间反复切会话并抓界面树，验证界面响应、实时工作输出和会话内容不串台；
  `tools/uiauto_queue_switch_test.py` 验证排队消息严格归属原会话：切到别的会话时排队条和头部 queued 状态隐藏，旧位置点击/插队不会发给别的会话，切回原会话后排队条恢复且只向原会话发 clear_queue + steer；
  `tools/uiauto_update_test.py` 用本地假 release 数据验证关于页「升级」按钮的检查/下载/解压/就绪状态和已是最新状态。
  Linux（Xvfb 虚拟显示器）、macOS 和 Windows CI 都会自动跑这些 UI 自动化测试。
- **关于页升级与局域网发现过滤**：关于页包含独立的「版本与更新」卡片，点「升级」会从 GitHub Releases 检查最新版本，
  后台下载并解压当前平台安装包；准备完成后用户可点「重启并升级」由独立脚本替换安装目录并重启（不会打断下载前的使用，也不自动重启）。
  同一安装目录有其他 piGui 实例时会先提醒；升级脚本等待旧进程退出并重试复制，失败则记录日志并重新启动旧版本。
  `PIGUI_UPDATE_API_URL` 可覆盖 GitHub API（测试用 `file://` 假数据）；升级状态目录为应用数据目录下的 `updates/`。
  局域网 mDNS 发现默认过滤本机自己的服务（回环地址 / 本机主机名 / 本机网卡 IP），本机服务只在右侧「本机服务」卡片显示；
  测试构建可用 `PIGUI_SHOW_LOCAL_DISCOVERY=1` 临时放开。
- **跨机器会话（MVP）**：本机打开 piGui 左侧 🖥 按钮打开「远端主机」管理界面：
  - 顶部「本机服务」卡片：自动生成 Token，点「启动服务」直接用内置 `pigui-agent.js` 启动本机 agent（监听 `0.0.0.0`），
    启动后自动通过 **mDNS** 广播 `_pigui-agent._tcp.local`；支持停止服务、复制令牌。
  - 「已保存主机」列表：可添加、编辑、测试连接、启动服务（本机地址会启动本机服务；`user@host` 则通过 SSH 在远端启动）、删除、刷新全部。
    添加主机对话框只负责配置，不再包含启动按钮；Token 由远端机器显示，需手动填入。
  - 「局域网发现（mDNS）」列表：启动/扫描局域网自动列出同网段的 `pigui-agent`，点「添加」自动填好名称/地址/端口，
    再填入对方显示的令牌即可。
  - 退出 piGui 时，如果有通过界面启动且仍在运行的本机服务，会提示「保留服务并退出 / 停止服务并退出 / 取消」。
  - 也可以手动执行 `node tools/pigui-agent.js --port 8765 --token <token>`（源码仓库；发布包根目录自带一份 `pigui-agent.js`，
    解压后可直接 `node pigui-agent.js --port 8765 --token <token>`；默认只绑 127.0.0.1，监听局域网请加 `--bind 0.0.0.0`），
    跨机也可用 SSH 隧道 `ssh -L 8765:127.0.0.1:8765 user@remote`。发布包同时包含 `res/assets/default/raw/agent/pigui-agent.js` 供应用启动本机服务。
  - 主机配置写入状态目录 `hosts.json`（或 `PIGUI_REMOTE_HOSTS` 指定路径），本机服务配置写入 `local-service.json`。
    保存后侧栏会合并远程项目（项目名后带 `[名称]`），点远程会话会通过 agent 在远端启动/接管 pi RPC 进程。
  - mDNS 只广播服务名称、地址、端口、平台、协议版本，不广播 Token。测试可用 `PIGUI_MDNS_PORT` 指定非 5353 端口。
  - 远程会话传输已加密：先做基于 Token 的 HMAC 握手（Token 不在网络上传输），之后所有 JSONL / pi RPC 数据走 AES-256-GCM 密文帧；旧的明文协议会被拒绝。
  - 当前 MVP 暂不支持远程 `@` 补全、附件上传、远程删/改名/选文件夹。
- `tools/shot.ps1` / `tools/crop.ps1`：截图、裁剪，用来肉眼核对布局。`-Full` 截整块虚拟屏幕（原生模态框是另一个窗口，开着框时必须用它）。
- `tools/enumwin.ps1`：列出某进程的全部顶层窗口和类名，用来确认“有没有多开别的窗口”（比如漏出来的 `ConsoleWindowClass`）。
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
