<p align="center">
  <img src="docs/logo.png" alt="piGui 标志：给 pi 用的轻量原生桌面端，纯 C，无需 Electron" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>pi 桌面客户端：轻量原生桌面端，给 <a href="https://pi.dev">pi</a> 这款 AI 编程助手用</strong>
</p>

<p align="center">
  <strong>简体中文</strong> · <a href="README.md">English</a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/github/v/release/MasterLivens/PiAwtkUI?label=Latest%20Release&color=2ea44f" alt="最新发布版" /></a>
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS-blue" alt="跨平台：Windows、Linux、macOS" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="许可证：MIT" /></a>
</p>

piGui 是 [pi](https://pi.dev) 编码代理的桌面客户端，纯 C 写成，跑在你自己的机器上。
它不是 Electron 套壳：没有内嵌浏览器，也没有几百兆的运行时。Windows 便携版大约 6 MB，
同一套跨平台界面也能在 Linux 和 macOS 上打开。界面基于
[AWTK](https://github.com/MasterLivens/awtk)。

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>下载最新发布版</strong></a>
</p>

双击打开的是窗口，不是黑控制台。机器上还没有 `pi` 或 Node.js 也没关系：piGui 照样启动，
并一步步带你把两者装上。

## 跨平台界面

![Windows 上的 piGui：pi 桌面客户端，左侧会话栏，Markdown 对话](docs/screenshot.jpg)

| Linux | macOS |
|---|---|
| ![Linux 上的 piGui 轻量原生桌面端](docs/screenshot-linux.png) | ![macOS 上的 piGui 轻量原生桌面端](docs/screenshot-macos.png) |

## 为什么用这款轻量原生桌面端

- **小，而且不吃一套浏览器的内存。** Windows 便携版 zip 大约 6 MB。piGui 是纯 C 程序，
  无需 Electron，不会为了画一个窗口先占掉几百兆。它按图形程序链接，双击不会先闪一个黑框。
- **没有显卡也能开。** 同一个可执行文件启动时自己挑：有 OpenGL 就用 GPU，远程桌面、虚拟机、
  没装驱动的机器则改走软件绘制。不用另下一个“兼容版”。
- **对着正在干活的 AI 编程助手来设计。** 这一轮还在跑，你可以去看别的会话，它在后台继续，
  跑完会弹一条提示。中途再发一条会排队，而不是把当前这轮掐掉。文件拖进窗口，或者 Ctrl+V
  粘贴截图，交给 pi 的是路径。删掉的会话进回收区，10 秒内可以撤销。
- **打开就能换语言。** 界面自带 8 种语言：English、简体中文、日本語、한국어、Deutsch、
  Français、Español、Русский。彩色 emoji 和系统字体负责把缺的字补上。

## 快速开始：下载便携版就能用

不用事先装好 `pi` 和 Node.js。下载、解压、打开 piGui。缺哪一个，窗口底部都会出现一条
安装提示，点一下就跑安装脚本，过程写在对话区里。

1. **下载并解压。** 到
   [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest)
   拿最新构建。Windows 是便携版 zip，不用安装程序。Linux 是 `.tar.gz` 或 `.deb`。
   macOS 是 `.tar.gz`。压缩包里不带 `pi`，也不带微软字体，所以体积才小。
2. **打开 pi 桌面客户端。** Windows 运行 `pigui.exe`。Linux 和 macOS 运行 `./pigui`
   （`.deb` 还会装一个 `pigui` 命令）。就算这台机器上还没有 `pi`，窗口也会打开。
3. **缺什么就让 piGui 装什么，然后开始聊天。** 启动时如果叫不起 `pi`，底部会出现安装条。
   先处理 Node.js（`pi` 依赖它），再装 `pi`。每一步都是点一次按钮，安装日志在对话里往下滚。
   - **Windows。** **安装 Node.js** 用 `winget` 安装 Node.js LTS（`OpenJS.NodeJS.LTS`）。
     `C:` 剩余空间不足 4 GB 时，piGui 会改到另一块固定磁盘，给 Node.js 和 npm 缓存留地方。
     装完后按钮变成 **安装 pi**，执行
     `npm install -g @earendil-works/pi-coding-agent`。npm 失败就改走 pi 官方脚本
     <https://pi.dev/install.ps1>。系统里没有 `winget` 时，piGui 会打开
     <https://nodejs.org/>，你装好 LTS 再回来点一次。
   - **macOS。** 装了 Homebrew 的话，**安装 Node.js** 会跑 `brew install node`。
     没有 Homebrew，就打开 <https://nodejs.org/>。**安装 pi** 用同一个 npm 包，
     npm 失败则改走 <https://pi.dev/install.sh>。
   - **Linux。** **安装 pi** 用 npm，失败后再走同一份 `install.sh`。Linux 上 piGui
     **不会**替你安装 Node.js：提示条会请你先装好 Node.js，然后再点 **安装 pi**。

   机器上已经有 `pi` 就不用管这条。点左侧文件夹按钮选项目，或者在终端里直接打开：

   ```sh
   pigui.exe D:\Work\my-project
   pigui.exe D:\Work\my-project --send "只回复：好"
   ./pigui ~/src/my-project --send "只回复：好"
   ```

   `pigui.exe 某个会话.jsonl` 会直接打开那个会话。Linux 和 macOS 上的文件名是 `pigui`，没有 `.exe`。

## pi 桌面客户端能做什么

- **会话可以走开再回来。** 侧栏按项目分组，上面有过滤框，每一行有状态点，右键能打开、停止或丢进回收。
  Ctrl、Shift、Ctrl+A 可以多选。回收默认能反悔 10 秒，Ctrl+Z 也行。停止和删除是两件事：
  停止只关进程，会话文件还在。
- **编程助手的回复是真 Markdown。** 标题、表格、保留缩进的代码块。思考过程和工具调用先折起来，
  点开才展开。每个代码块都有复制按钮。其余文字可以拖选、双击选词、三击选一行，或按 Ctrl+C。
- **输入的时候不打断正在跑的那一轮。** Enter 发送，Shift+Enter 换行。模型和思考等级是带过滤的弹出列表。
  只有“停止”会掐掉当前这一轮。这一轮还在跑时再发送，会排队，本轮结束后自动开始。
- **附件只交路径。** 文件框、拖进窗口、Ctrl+V 都可以。资源管理器里复制的文件用原来的路径；
  只活在内存里的截图会先存成一张临时 PNG。pi 自己去读这些路径。
- **扩展可以弹窗问你。** 确认、单行输入、一小段编辑器、或者一个选项列表，侧栏底部还能挂一条状态。
- **8 种界面语言。** 从左侧的语言按钮切换，选过一次会记住。列表里每一项都用那种语言自己的名字写，
  选错了也能认出来再换回去。
- **窗口跟着屏幕走。** 默认最大化，可以自由缩放，并跟上显示器 DPI 和系统“文本大小”。
  Ctrl+= / Ctrl+- 放大缩小界面，Ctrl+0 恢复。

## 便携版目录

Windows 上，zip 就是整个 pi 桌面客户端。解压到任意位置，运行旁边的 `pigui.exe`。
文案、图标和翻译都从可执行文件旁边的 `res` 读取，所以整个文件夹可以换盘、放进 U 盘。
没有安装程序。

Linux 和 macOS 的压缩包也是这个样子：`pigui` 和 `res` 放在一起。Linux 的 `.deb` 是例外，
它会装到 `/opt/pigui`，并加上 `pigui` 命令和应用程序菜单项。

如果一打开就消失，piGui 已经把 `pigui.log` 写在可执行文件旁边；那个目录不能写时，
会改写到本地应用数据目录。「关于」里能看到当前用的路径。日志里有什么、没有显卡时会怎样，
写在 [排查与踩坑](docs/TROUBLESHOOTING.zh-CN.md)。

## 常用快捷键

- Ctrl+O 选一个文件夹并在那里开聊。Ctrl+N 在当前已经打开的项目里再开一个会话。
  项目行上的「+」是同一件事。
- Enter 发送，Shift+Enter 换行。这一轮还在跑的时候再发送，会排队，结束后自动开始。
- Ctrl+V 往输入框贴文字。剪贴板里如果是文件或截图，则会变成附件，而不是一段文本。
- Ctrl+= 和 Ctrl+- 缩放界面，Ctrl+0 回到 100%。Ctrl+Z 撤销刚才丢进回收的会话。

## 由 AI 编程助手完成

交互和视觉、C 实现、崩溃排查、多语言、测试脚本和文档，都由 `qwen3.8-flash-next-iq3_s` 完成。

## 从源码构建（纯 C 与 AWTK）

这个桌面客户端是纯 C，界面用 [AWTK](https://github.com/MasterLivens/awtk)，文字用 FreeType 和 HarfBuzz。
Windows（MinGW）是主要构建。Linux 和 macOS 在 CI 里构建，Linux 也可以用 `tools/build_linux.sh`。

| 文档 | 里面有什么 |
| --- | --- |
| [构建、打包与运行](docs/BUILDING.zh-CN.md) | 子模块、FreeType、AWTK、便携包、命令行、环境变量、引导安装、测试辅助 |
| [架构与内部实现](docs/INTERNALS.zh-CN.md) | 渲染后端、系统字体和逐字回退、彩色 emoji、界面语言、会话与进程、Markdown、选字、附件 |
| [排查与踩坑](docs/TROUBLESHOOTING.zh-CN.md) | 启动日志、没有 OpenGL 的机器、排版坑、缺字乱码，以及改代码前的踩坑清单 |
| [第三方组件](THIRD-PARTY.md) | AWTK、SDL2、FreeType、HarfBuzz、md4c、Twemoji，以及故意不打包的东西 |

English guides:
[Building](docs/BUILDING.md),
[Internals](docs/INTERNALS.md),
[Troubleshooting](docs/TROUBLESHOOTING.md).

## 许可证

piGui 以 [MIT 许可证](LICENSE) 发布。版权所有 © 2026 MasterLivens。

其余组件保留各自的许可证。Twemoji 图形为 CC-BY 4.0。
详见 [THIRD-PARTY.md](THIRD-PARTY.md)。
