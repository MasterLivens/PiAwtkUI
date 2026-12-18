<p align="center">
  <img src="docs/logo.png" alt="piGui logo — lightweight native desktop GUI for the pi coding agent" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>Lightweight native desktop GUI for the <a href="https://pi.dev">pi</a> coding agent</strong>
</p>

<p align="center">
  <strong>English</strong> · <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/github/v/release/MasterLivens/PiAwtkUI?label=Latest%20Release&color=2ea44f" alt="Latest Release" /></a>
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS-blue" alt="Platforms: Windows, Linux, and macOS" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="License: MIT" /></a>
</p>

piGui is a lightweight native C desktop client for the [pi](https://pi.dev) coding agent,
an AI coding assistant that runs on your machine. No Electron: there is no bundled
browser and no hundred-megabyte runtime. The portable Windows build is about 6 MB,
and the same desktop GUI runs on Windows, Linux, and macOS.

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>Download the latest release</strong></a>
</p>

Double-click the program and you get a window, not a black console. If `pi` or Node.js
is not installed yet, piGui still opens and walks you through installing both.

## Screenshots of the desktop client

![piGui on Windows: native desktop client for the pi coding agent, with the session sidebar and Markdown chat](docs/screenshot.jpg)

| Linux | macOS |
|---|---|
| ![piGui desktop GUI on Linux](docs/screenshot-linux.png) | ![piGui desktop GUI on macOS](docs/screenshot-macos.png) |

## Why a native desktop GUI

- **Small enough to keep around.** The portable Windows zip is about 6 MB. piGui is written
  in C on top of [AWTK](https://github.com/MasterLivens/awtk), so it does not pay Electron’s
  memory cost just to draw a window. The executable is a GUI program: launching it never
  flashes a console.
- **A window even without a GPU.** One executable tries an OpenGL renderer and, if that
  machine has no usable GPU (remote desktop, a VM, a missing driver), switches to a software
  renderer. You do not install a second build.
- **Made for a coding agent that is already busy.** Switch sessions while a turn is still
  running; it keeps going in the background, and a toast appears when it finishes. Send
  another message and it waits its turn instead of cutting the current one off. Drop files
  on the window, or paste a screenshot with Ctrl+V. Deleting a session moves it to trash,
  with 10 seconds to undo.
- **Eight languages, colour emoji, your fonts.** English, 简体中文, 日本語, 한국어, Deutsch,
  Français, Español, and Русский ship in the box. The interface picks them up immediately,
  and system fonts fill in the characters a single face cannot draw.

## Quick start on Windows, Linux, and macOS

You do not have to install `pi` or Node.js before the first launch. Download the portable
build, unzip it, and open piGui. If either tool is missing, a bar at the bottom of the
window offers to install it and streams the installer log into the chat.

1. **Download and unzip.** Take the latest build from
   [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest).
   Windows is a portable zip (nothing to install). Linux is a `.tar.gz` or a `.deb`.
   macOS is a `.tar.gz`. The archive does not bundle `pi` or Microsoft fonts; those stay
   on the machine, which is why the zip stays small.
2. **Launch the desktop client.** On Windows, run `pigui.exe`. On Linux and macOS, run
   `./pigui` (the `.deb` also adds a `pigui` command). The window opens even when `pi`
   is not on the PATH.
3. **Let piGui install what is missing, then start a chat.** The bar appears on startup
   when `pi` cannot be launched. It asks for Node.js first, because `pi` needs it, and
   only then for `pi` itself. Each step is one click. The log scrolls in the chat while
   the installer runs.
   - **Windows.** **Install Node.js** installs Node.js LTS with `winget`
     (`OpenJS.NodeJS.LTS`). If `C:` has less than 4 GB free, piGui picks another fixed
     drive so Node.js and the npm cache have room. The button then becomes **Install pi**
     and runs `npm install -g @earendil-works/pi-coding-agent`. If npm fails, piGui runs
     the official script from <https://pi.dev/install.ps1>. When `winget` is not
     available, piGui opens <https://nodejs.org/> so you can install the LTS yourself
     and click again.
   - **macOS.** With Homebrew, **Install Node.js** runs `brew install node`. Without
     Homebrew, piGui opens <https://nodejs.org/>. **Install pi** uses the same npm
     package, and falls back to <https://pi.dev/install.sh> if npm fails.
   - **Linux.** **Install pi** uses npm, then the same official `install.sh` if npm
     fails. piGui does not install Node.js for you on Linux: the bar asks you to install
     Node.js first, then click **Install pi**.

   When `pi` is already installed, skip the bar. Open a folder from the folder button,
   or point the portable build at a project from a terminal:

   ```sh
   pigui.exe D:\Work\my-project
   pigui.exe D:\Work\my-project --send "reply with: ok"
   ./pigui ~/src/my-project --send "reply with: ok"
   ```

   `pigui.exe some-session.jsonl` reopens that session. On Linux and macOS the binary
   is `pigui`, without `.exe`.

## What the desktop client does

- **Sessions you can leave and come back to.** The sidebar groups chats by project, with
  a search box, a state dot, and a right-click menu. Multi-select with Ctrl, Shift, and
  Ctrl+A. Trash is reversible for 10 seconds, including Ctrl+Z. Stop and delete are
  different actions: stop closes the process and leaves the file alone.
- **Markdown a coding agent can actually use.** Assistant replies are block Markdown:
  headings, tables, and fenced code with the indentation kept. Thinking blocks and tool
  calls stay collapsed until you open them. Every code block has a copy button. Drag,
  double-click a word, triple-click a line, or press Ctrl+C.
- **A composer that does not interrupt.** Enter sends. Shift+Enter inserts a newline.
  Model and thinking level sit on popup pickers with a filter. Only Stop cuts off a
  running turn. A message sent during a turn is queued and starts when that turn ends.
- **Files and screenshots as paths.** Attach from a file dialog, drop files on the
  window, or paste with Ctrl+V. Explorer file copies keep their real path. A screenshot
  that exists only in memory is saved as a temporary PNG. pi reads the path itself.
- **Questions an extension can ask.** Confirm, a one-line input, a small editor, or a
  choice list, plus a status line in the sidebar footer.
- **Eight interface languages.** Switch from the language button on the left edge. The
  choice is remembered. Every name in the list is written in that language, so a wrong
  pick is easy to undo.
- **A window that follows the screen.** It starts maximized, resizes freely, and tracks
  monitor DPI and the system text-size slider. Ctrl+= / Ctrl+- zoom the interface;
  Ctrl+0 resets it.

## The portable build

On Windows the zip is the whole desktop client. Unzip it anywhere and run `pigui.exe`
from that folder. Text, icons, and translations are read from a `res` directory beside
the executable, so the folder can move to another disk or a USB stick. There is no
setup program.

Linux and macOS archives are the same idea: the `pigui` binary and `res` stay together.
The Linux `.deb` is the exception. It installs under `/opt/pigui`, adds a `pigui`
command, and registers an application-menu entry.

If a launch disappears immediately, piGui has already written `pigui.log` next to the
executable, or under your local app-data folder when that directory cannot be written.
The About dialog shows the path in use. What the log records, and what happens on a
machine with no GPU, is in [Troubleshooting](docs/TROUBLESHOOTING.md).

## Shortcuts

- Ctrl+O picks a folder and starts a chat there. Ctrl+N starts another chat in the
  project that is already open. The “+” on a project row does the same thing.
- Enter sends. Shift+Enter breaks the line. A message sent while a turn is running
  waits, and starts when that turn ends.
- Ctrl+V pastes text into the composer. A copied file or a screenshot becomes an
  attachment instead of text.
- Ctrl+= and Ctrl+- zoom the interface. Ctrl+0 returns to 100%. Ctrl+Z undoes the
  last time you moved sessions to trash.

## Built by an AI coding assistant

Interaction and visual design, the C implementation, crash hunting, internationalisation,
the test scripts, and the docs were produced by `qwen3.8-flash-next-iq3_s`.

## Build the native C client

The desktop client is C and [AWTK](https://github.com/MasterLivens/awtk), with FreeType
and HarfBuzz for text. Windows (MinGW) is the primary build. Linux and macOS are built
in CI, and Linux can also be built with `tools/build_linux.sh`.

| Guide | What is in it |
| --- | --- |
| [Building, packaging, and running](docs/BUILDING.md) | Submodules, FreeType, AWTK, the portable zip, the command line, environment variables, the guided installer, test helpers |
| [Architecture and internals](docs/INTERNALS.md) | Renderer choice, system fonts and per-glyph fallback, colour emoji, interface language, sessions and processes, Markdown, text selection, attachments |
| [Troubleshooting and gotchas](docs/TROUBLESHOOTING.md) | The startup log, machines without OpenGL, layout traps, missing glyphs, and the full gotcha list |
| [Third-party notices](THIRD-PARTY.md) | AWTK, SDL2, FreeType, HarfBuzz, md4c, Twemoji, and what is deliberately not bundled |

The same guides in Simplified Chinese:
[构建与运行](docs/BUILDING.zh-CN.md),
[架构与内部实现](docs/INTERNALS.zh-CN.md),
[排查与踩坑](docs/TROUBLESHOOTING.zh-CN.md).

## License

piGui is released under the [MIT License](LICENSE). Copyright 2026 MasterLivens.

Other components keep their own licenses. Twemoji artwork is CC-BY 4.0.
Details are in [THIRD-PARTY.md](THIRD-PARTY.md).
