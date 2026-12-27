<p align="center">
  <img src="docs/logo.png" alt="piGui 标志：面向 pi 编码代理的纯 C 轻量桌面端与 WASM 多端工作台" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>~6 MB 纯 C 原生桌面端 + &lt;1 MB WASM 多端工作台，为 <a href="https://pi.dev">pi</a> 编码代理打造。</strong><br/>
  拒绝 Electron 臃肿套壳。没有几百兆内嵌浏览器，支持桌面、远端 Linux/GPU 服务器与手机浏览器端到端加密实时同步。
</p>

<p align="center">
  <a href="README.md">English</a> ·
  <strong>简体中文</strong> ·
  <a href="README.ja.md">日本語</a> ·
  <a href="README.ko.md">한국어</a> ·
  <a href="README.de.md">Deutsch</a> ·
  <a href="README.fr.md">Français</a> ·
  <a href="README.es.md">Español</a> ·
  <a href="README.ru.md">Русский</a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/github/v/release/MasterLivens/PiAwtkUI?label=Latest%20Release&color=2ea44f" alt="最新发布版" /></a>
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS%20%7C%20WASM-blue" alt="跨平台：Windows、Linux、macOS、WASM" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="许可证：MIT" /></a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>⬇️ 下载最新发布版</strong></a> ·
  <a href="#60-秒快速上手"><strong>⚡ 60 秒快速上手</strong></a> ·
  <a href="#一端管多端桌面--远端服务器--手机实时同步"><strong>📱 多端实时同步</strong></a>
</p>

---

![piGui 新版 Carbon-Slate 深色桌面工作台：左侧项目会话树、Markdown 代码高亮、折叠思考与工具过程](docs/screenshot-desktop.png)

## 为什么选择 piGui

大多数 AI 编程客户端为了画一个聊天窗口，都要塞进整套 Chromium 浏览器——还没发第一条消息，内存先吃掉几百兆；而只靠纯终端 CLI，在多项目并行、贴截图、看表格/代码、跨机器操控 Linux/GPU 服务器时又非常折腾。

**piGui 用纯 C + [AWTK](https://github.com/MasterLivens/awtk) 做出了一套仅 ~6 MB 的原生桌面工作台**，并内置了 **&lt;1 MB 的 WebAssembly 网页/手机端**：桌面本地直接干活，出门或躺沙发时拿手机扫码，也能加密直连本机和所有已登记的远端主机。

| | 纯终端 CLI（`pi`） | 常见 Electron 客户端 | **piGui（纯 C + WASM）** |
| --- | --- | --- | --- |
| **安装包体积** | 轻量命令行 | 100–300+ MB | **桌面便携包 ~6 MB / 网页 WASM &lt;1 MB** |
| **内嵌浏览器** | 无 | 整套 Chromium + 运行时 | **零内嵌浏览器** |
| **无显卡 / 远程桌面 / 虚拟机** | 仅字符界面 | 容易黑屏或掉帧 | **单程序自动 OpenGL → 软件渲染回退** |
| **多项目并发会话** | 手动切终端标签 | 多开窗口内存暴涨 | **后台进程不中断，随时切会话，消息自动排队** |
| **远端机器与手机遥控** | SSH + tmux | 往往仅限本机桌面 | **加密 WebSocket Hub（AES-256-GCM）+ 二维码扫码 + 1 跳多机中继** |
| **界面语言** | 英文 | 1–2 种 | **内置 8 种语言开箱即用** |

---

## 新版界面一览

<table>
  <tr>
    <td width="50%">
      <strong>🌐 &lt;1 MB WASM 网页与手机端</strong><br/>
      宽屏自动对齐桌面布局、窄屏自适应手机交互；实时流式同步、远端 <code>@</code> 文件补全、图片上传、Fork 分叉、扩展提问卡片全支持。
      <br/><br/>
      <img src="docs/screenshot-web.png" alt="piGui WASM 网页端连接本机与远端 Linux 主机" />
    </td>
    <td width="50%">
      <strong>🖥️ 远端主机、局域网 mDNS 发现与二维码配对</strong><br/>
      统一管理 Linux/macOS/Windows 远端主机，支持局域网自动发现；按需开启本机服务并展示二维码，手机一扫即连。
      <br/><br/>
      <img src="docs/screenshot-remote.png" alt="piGui 远端主机管理与本机服务弹窗" />
    </td>
  </tr>
</table>

<details>
  <summary><strong>查看更多界面（干净空态首页）</strong></summary>
  <br/>
  <p align="center">
    <img src="docs/screenshot-empty.png" alt="piGui 简洁空态工作台与侧边栏" />
  </p>
</details>

---

## 为真实编码场景打磨的核心能力

### ⚡ 纯 C 原生质感，拒绝臃肿
- **Windows 便携包约 6 MB**（Linux 提供 `.tar.gz` / `.deb`，macOS 提供 `.tar.gz`），解压即用、无安装器、双击不闪黑框。
- **有显卡走 GPU，没显卡也能开**：同一份二进制自动探测 OpenGL，在远程桌面、虚拟机或无驱环境下自动回退软件渲染。
- **高分屏清晰锐利**：原生适配 1080p / 2K / 4K 多 DPI 缩放与系统文本大小，随时按 `Ctrl+=` / `Ctrl+-` / `Ctrl+0` 微调。

### 📱 一端管多端：桌面 + 远端服务器 + 手机实时同步
- **端到端加密会话 Hub（`pigui-agent.js`）**：基于标准 RFC6455 WebSocket + `PIGUI2` HMAC 双向鉴权 + `AES-256-GCM` 逐帧加密，启动即强制非空口令，拒绝明文连接。
- **本机服务默认不自启，由你掌控**：后台只静默探测已有服务、绝不阻塞界面；需要分享时一键启动并生成二维码（口令放在 URL `#token=` 片段中，不随 HTTP GET 泄露）。
- **1 跳中继，一端管理多台机器**：手机或另一台电脑连上你桌面端后，即可同时查看并操控本机与所有已登记远端主机（如 Linux GPU 机）的会话，无需逐台配置。
- **单会话共享唯一 `pi` 进程**：桌面与手机/浏览器同时看一个会话时实时同步、断线重连按 `fromSeq` 自动补发、各端独立折叠思考过程，并在多端在线时防止误切会话串台。

### 🧠 顺手不打断的 AI 编码体验
- **后台并发不打断**：当前会话正在流式输出时，可直接切到别的项目继续干活，原会话在后台跑完后会弹提示；中途追问自动排队执行。
- **工程师友好 Markdown 排版**：清晰标题、表格、保留缩进的语法高亮代码块（带一键复制）、高亮行内代码、`Process`（思考 + 工具调用）自动折叠。
- **跨机器 `@` 文件补全与图片附件**：输入 `@` 模糊搜索项目文件（远端主机同样可用）；支持拖放文件、`Ctrl+V` 直接粘贴剪贴板截图，远端会话自动走加密二进制上传。
- **安全可逆的会话管理**：支持任意轮次一键 Fork、重命名（`F2`）、仅停 `pi` 不删文件、删除进回收站并保留 10 秒撤销条（`Ctrl+Z`）；键盘 `Del` 强制弹确认防误删，受损缺头 `.jsonl` 自动识别标记而非报错崩溃。
- **内置 8 种语言 + 彩色 Emoji**：支持简体中文、English、日本語、한국어、Deutsch、Français、Español、Русский，自动系统字体回退与 Twemoji 彩色表情。

---

## 60 秒快速上手

机器上还没装 `pi` 或 Node.js 也没关系：piGui 照样能启动，并在底部提供一键引导安装（自动处理磁盘空间与安装日志流式展示）。

1. 前往 [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest) 下载对应平台最新压缩包并解压。
2. Windows 运行 `pigui.exe`，Linux / macOS 运行 `./pigui`。
3. 点击左侧文件夹图标选择项目，或直接在终端启动：

```sh
# 打开指定项目目录
pigui.exe D:\Work\my-project
./pigui ~/src/my-project

# 启动后直接发送首条指令
./pigui ~/src/my-project --send "总结最近一次 git diff"

# 直接打开指定历史会话文件
./pigui path/to/session.jsonl
```

### 10 秒扫码用手机连上桌面

1. 点击最左侧栏的 **远端主机** 图标。
2. 在右侧 **本机服务** 卡片点击 **启动服务**，随后点击 **二维码**。
3. 手机扫码（或局域网任意浏览器打开链接），即可加载内置 **&lt;1 MB WASM 客户端**，加密同步操控你的桌面和远端主机。

---

## 常用快捷键

| 快捷键 | 功能 |
| --- | --- |
| `Enter` / `Shift+Enter` | 发送消息（运行中自动排队）/ 换行 |
| `Ctrl+V` | 粘贴文字，或将剪贴板文件/截图转为附件 |
| `Ctrl+O` / `Ctrl+N` | 打开项目文件夹 / 在当前项目新建会话 |
| `Ctrl+K` / `Ctrl+R` | 压缩上下文 / 重新扫描会话列表 |
| `Ctrl+=` / `Ctrl+-` / `Ctrl+0` | 放大 / 缩小 / 恢复 100% 缩放 |
| `F2` / `Del` / `Ctrl+Z` | 重命名焦点会话 / 确认删除焦点会话 / 撤销刚才的删除 |
| `Alt+Q` / `Alt+I` | 撤回 / 提前执行排队中的消息 |

---

## 开发故事：从 0 到 `v0.0.8` 功成身退的 `qwen3.8-flash-next-iq3_s`

piGui 最早诞生于一次大胆尝试：完全用 AI 编程助手从零写出一个不依赖 Electron 的纯 C 跨平台桌面应用。

从最初的空白仓库一路做到 **`v0.0.8`** 版本，项目的交互与视觉设计、纯 C 核心实现、崩溃排查、8 国语言国际化、自动化测试脚本和开发文档，全部由 **`qwen3.8-flash-next-iq3_s`** 一手完成。在把 piGui 稳稳推向可用的跨平台桌面发布版后，**`qwen3.8-flash-next-iq3_s` 已在 `v0.0.8` 功成身退**；后续版本则在它打下的坚实底座上继续演进，发展出如今全新的 Carbon-Slate 界面、端到端加密会话 Hub 与 &lt;1 MB WASM 多端联动体系。

---

## 从源码构建与技术文档

桌面端采用纯 C + [AWTK](https://github.com/MasterLivens/awtk) + FreeType + HarfBuzz + md4c；网页端通过 Emscripten 编译为 WASM。

| 文档 | 内容说明 |
| --- | --- |
| [构建、打包与运行](docs/BUILDING.zh-CN.md) | 子模块、MinGW / Linux / macOS / WASM 构建、命令行参数、环境变量与测试脚本 |
| [架构与内部实现](docs/INTERNALS.zh-CN.md) | 渲染后端、字体回退、Twemoji、会话与后台进程管理、Markdown 与附件机制 |
| [排查与踩坑](docs/TROUBLESHOOTING.zh-CN.md) | 启动日志（`pigui.log`）、无显卡环境、DPI 与排版排查清单 |
| [第三方组件声明](THIRD-PARTY.md) | AWTK、SDL2、FreeType、HarfBuzz、md4c、Twemoji 开源协议说明 |

English guides: [Building](docs/BUILDING.md) · [Internals](docs/INTERNALS.md) · [Troubleshooting](docs/TROUBLESHOOTING.md)

## 许可证

piGui 采用 [MIT 许可证](LICENSE) 开源。版权所有 © 2026 MasterLivens。

第三方组件各自保留原许可证（Twemoji 图标为 CC-BY 4.0），详见 [THIRD-PARTY.md](THIRD-PARTY.md)。
