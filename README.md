<p align="center">
  <img src="docs/logo.png" alt="piGui logo — ultra-lightweight native C desktop & WASM GUI for the pi coding agent" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>The ~6 MB native C desktop &amp; &lt;1 MB WASM multi-device workspace for the <a href="https://pi.dev">pi</a> coding agent.</strong><br/>
  Zero Electron. Zero bloated browser runtime. Encrypted real-time sync across desktop, remote Linux/GPU boxes, and mobile browsers.
</p>

<p align="center">
  <strong>English</strong> ·
  <a href="README.zh-CN.md">简体中文</a> ·
  <a href="README.ja.md">日本語</a> ·
  <a href="README.ko.md">한국어</a> ·
  <a href="README.de.md">Deutsch</a> ·
  <a href="README.fr.md">Français</a> ·
  <a href="README.es.md">Español</a> ·
  <a href="README.ru.md">Русский</a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/github/v/release/MasterLivens/PiAwtkUI?label=Latest%20Release&color=2ea44f" alt="Latest Release" /></a>
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS%20%7C%20WASM-blue" alt="Platforms: Windows, Linux, macOS, WASM" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="License: MIT" /></a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>⬇️ Download Latest Release</strong></a> ·
  <a href="#quick-start-in-60-seconds"><strong>⚡ 60-Second Quick Start</strong></a> ·
  <a href="#multi-device--remote-sync"><strong>📱 Desktop + Remote + Mobile Sync</strong></a>
</p>

---

![piGui desktop workspace — Carbon-Slate dark UI with Markdown, syntax-highlighted code, collapsed thinking/tool traces, and project sidebar](docs/screenshot-desktop.png)

## Why developers switch to piGui

Most AI coding GUIs ship an entire Chromium browser just to render a chat window—burning hundreds of megabytes of RAM before your first prompt. On the other hand, pure terminal sessions make parallel projects, screenshots, clickable diffs, and remote servers painful to juggle.

**piGui gives you a real native workspace in ~6 MB**, written in pure C on [AWTK](https://github.com/MasterLivens/awtk)—plus a **&lt;1 MB WebAssembly client** built right in so you can control your local machine and remote GPU/Linux hosts from a phone or any browser on your LAN.

| | Terminal CLI (`pi`) | Typical Electron GUI | **piGui (Pure C + WASM)** |
| --- | --- | --- | --- |
| **Download size** | Lightweight CLI | 100–300+ MB | **~6 MB portable desktop / &lt;1 MB WASM** |
| **Bundled browser** | None | Chromium + Node runtime | **None** |
| **No-GPU / RDP / VM fallback** | Terminal only | Often breaks or lags | **Auto OpenGL → Software renderer in one binary** |
| **Parallel sessions** | Manual terminal tabs | Heavy per-window cost | **Background workers, switch freely without interrupting runs** |
| **Remote &amp; Mobile control** | SSH + tmux | Usually desktop-only | **Encrypted WebSocket Hub (AES-256-GCM) + QR code pairing + 1-hop relay** |
| **Built-in languages** | English | 1–2 | **8 languages out of the box** |

---

## Visual tour

<table>
  <tr>
    <td width="50%">
      <strong>🌐 &lt;1 MB WASM Web &amp; Mobile Client</strong><br/>
      Responsive desktop-wide &amp; mobile layout, real-time streaming sync, remote <code>@</code> file completion, image uploads, Fork, and Question cards—straight from any browser.
      <br/><br/>
      <img src="docs/screenshot-web.png" alt="piGui WASM web client connected to local and remote Linux hosts" />
    </td>
    <td width="50%">
      <strong>🖥️ Remote Hosts, mDNS Discovery &amp; QR Pairing</strong><br/>
      Manage saved Linux/macOS/Windows hosts, discover LAN agents via mDNS, or toggle the opt-in Local Service and scan a QR code from your phone.
      <br/><br/>
      <img src="docs/screenshot-remote.png" alt="piGui Remote Hosts and Local Service dialog" />
    </td>
  </tr>
</table>

<details>
  <summary><strong>More screenshots (Clean start &amp; cross-platform builds)</strong></summary>
  <br/>
  <p align="center">
    <img src="docs/screenshot-empty.png" alt="piGui clean empty state with project sidebar" />
  </p>
</details>

---

## Key features built for daily coding

### ⚡ Native C speed, zero bloat
- **~6 MB portable Windows zip** (and lightweight `.tar.gz` / `.deb` for Linux and macOS). Unzip anywhere—no installer, no registry mess, no flashing console window.
- **Automatic GPU → Software fallback**: one binary tries OpenGL first and seamlessly falls back to software rendering on RDP, VMs, or headless-driver machines.
- **Sharp on 1080p, 2K, and 4K screens**: tracks monitor DPI and OS text scaling automatically, with `Ctrl+=` / `Ctrl+-` / `Ctrl+0` zoom.

### 📱 Multi-device &amp; remote sync
- **Encrypted Session Hub (`pigui-agent.js`)**: RFC6455 WebSocket + `PIGUI2` HMAC mutual authentication + `AES-256-GCM` per-direction encryption. Plaintext connections and empty tokens are rejected at startup.
- **Opt-in Local Service (never auto-starts behind your back)**: start sharing only when you want it, show a QR code (`#token=` in URL fragment so tokens never hit HTTP logs), and scan from your phone or tablet.
- **One client, all your machines**: connect your phone or browser to your desktop Hub and manage both local projects and registered remote Linux/GPU hosts through **1-hop encrypted relay**—no need to pair every server separately.
- **Single shared `pi` process per session**: multiple clients watching the same session stay in lockstep with sequence-based catch-up (`fromSeq`) on reconnect, independent thinking/tool folding per device, and multi-subscriber crosstalk guards.

### 🧠 Designed around an agent that's actually working
- **Never interrupt a running turn**: switch to another project or session while `pi` is streaming—it keeps running in the background and notifies you when done. Send follow-ups mid-turn and they queue cleanly.
- **Readable Markdown for engineers**: clean headings, tables, syntax-highlighted fenced code blocks with one-click Copy, inline code spans, and auto-collapsed `Process` (thinking + tool call) groups.
- **Smart attachments &amp; `@` mentions**: type `@` to fuzzy-complete project files (even on remote machines!), drag-and-drop files, or paste screenshots with `Ctrl+V` (binary-uploaded over the encrypted channel when remote).
- **Safe session management**: Fork any conversation turn, rename sessions (`F2`), stop `pi` without deleting files, or delete to a reversible Trash with a 10-second Undo bar (`Ctrl+Z`). Damaged/headerless `.jsonl` files are automatically detected and flagged instead of crashing.
- **8 UI languages built in**: English, 简体中文, 日本語, 한국어, Deutsch, Français, Español, and Русский—with system font fallback and color emoji (`Twemoji`).

---

## Quick start in 60 seconds

No pre-install required: even if `pi` or Node.js is missing, piGui opens immediately and guides you through installing both with one click.

1. **Download** the latest portable build from [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest) (`.zip` for Windows, `.tar.gz` / `.deb` for Linux, `.tar.gz` for macOS).
2. **Launch** `pigui.exe` (Windows) or `./pigui` (Linux / macOS).
3. **Open a project folder** from the sidebar—or launch directly from your terminal:

```sh
# Open a project folder
pigui.exe D:\Work\my-project
./pigui ~/src/my-project

# Send a prompt right on launch
./pigui ~/src/my-project --send "summarize the latest git diff"

# Reopen an existing session file
./pigui path/to/session.jsonl
```

### Pair your phone or browser in 10 seconds

1. Click the **Remote Hosts** icon on the left rail.
2. Click **Start service** in the **Local service** card, then click **QR code**.
3. Scan the QR code with your phone (or open the URL in any LAN browser) to load the built-in **&lt;1 MB WASM client** over an encrypted WebSocket tunnel.

---

## Shortcuts

| Shortcut | Action |
| --- | --- |
| `Enter` / `Shift+Enter` | Send message (queues if a turn is running) / Insert newline |
| `Ctrl+V` | Paste text, copied files, or clipboard screenshots as attachments |
| `Ctrl+O` / `Ctrl+N` | Open a project folder / Start a new session in the current project |
| `Ctrl+K` / `Ctrl+R` | Compact context / Rescan sessions |
| `Ctrl+=` / `Ctrl+-` / `Ctrl+0` | Zoom UI in / out / reset to 100% |
| `F2` / `Del` / `Ctrl+Z` | Rename focused session / Confirm delete focused session / Undo last delete |
| `Alt+Q` / `Alt+I` | Withdraw / Promote queued message |

---

## Origin story: born with `qwen3.8-flash-next-iq3_s`

piGui started as an experiment in building a real, zero-Electron C desktop application with an AI coding assistant.

From commit #1 all the way to **`v0.0.8`**, the interaction design, visual polish, pure-C implementation, crash hunting, 8-language i18n, test harnesses, and documentation were crafted end-to-end with **`qwen3.8-flash-next-iq3_s`**. Having carried piGui from an empty repository to a rock-solid cross-platform desktop release at `v0.0.8`, `qwen3.8-flash-next-iq3_s` has **gracefully retired after fulfilling its mission**—and subsequent versions have continued evolving on top of that foundation into today's Carbon-Slate workspace, encrypted Session Hub, and &lt;1 MB WASM multi-device client.

---

## Build from source &amp; documentation

piGui is written in C on [AWTK](https://github.com/MasterLivens/awtk) with FreeType, HarfBuzz, md4c, and Emscripten (for the WASM build).

| Guide | Topics |
| --- | --- |
| [Building, packaging, and running](docs/BUILDING.md) | Submodules, MinGW / Linux / macOS / WASM builds, CLI flags, environment variables, test helpers |
| [Architecture and internals](docs/INTERNALS.md) | Renderers, font fallback, Twemoji, sessions &amp; background workers, Markdown, attachments |
| [Troubleshooting and gotchas](docs/TROUBLESHOOTING.md) | Startup logs (`pigui.log`), no-GPU environments, DPI/layout notes |
| [Third-party notices](THIRD-PARTY.md) | AWTK, SDL2, FreeType, HarfBuzz, md4c, Twemoji licenses |

Chinese guides: [构建与运行](docs/BUILDING.zh-CN.md) · [架构与内部实现](docs/INTERNALS.zh-CN.md) · [排查与踩坑](docs/TROUBLESHOOTING.zh-CN.md)

## License

Released under the [MIT License](LICENSE). Copyright © 2026 MasterLivens.

Third-party components retain their respective licenses (Twemoji artwork is CC-BY 4.0); see [THIRD-PARTY.md](THIRD-PARTY.md).
