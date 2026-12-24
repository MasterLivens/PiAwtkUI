# Building, packaging, and running piGui

A desktop client for the [pi](https://pi.dev) coding agent, built with [AWTK](https://github.com/MasterLivens/awtk) (our fork of <https://github.com/zlgopen/awtk>, pinned as the `third_party/awtk` submodule).
Windows + MinGW is the primary target (with Linux and macOS builds as well); pi is driven through its JSONL RPC mode (`--mode rpc`).

Linux and macOS release builds follow [`.github/workflows/build.yml`](../.github/workflows/build.yml). On Linux, [`tools/build_linux.sh`](../tools/build_linux.sh) runs the same FreeType → AWTK → piGui sequence (`AWTK_BACKEND_PLUGINS=OFF` there; Windows uses plugin backends, below).

Product overview: [README.md](../README.md). Architecture: [INTERNALS.md](INTERNALS.md). Logs and gotchas: [TROUBLESHOOTING.md](TROUBLESHOOTING.md). 简体中文: [BUILDING.zh-CN.md](BUILDING.zh-CN.md).


## Contents

- [Build](#build)
- [Portable packaging](#packaging)
- [Running](#running)
- [Guided install of Node.js and pi](#guided-install)
- [Note for manual testing](#manual-testing)
- [Test helpers (tools/)](#test-helpers)

<a id="build"></a>

## Build

Requirements: CMake + Ninja + w64devkit (gcc). AWTK is now a **project submodule** at `third_party/awtk`.
Colour emoji additionally need a **modern FreeType** (the single-header copy bundled inside AWTK is 2.4.11
and has no COLR/CPAL API).

```sh
git submodule update --init --depth 1        # submodules: AWTK + md4c
# The submodule is pinned at bbdf16c and already carries our patches
# (CMake font/layout switches + external FreeType + RGBA glyph blitting); no manual patching needed.
# The patches are pushed to MasterLivens/awtk, branch master.

# md4c (Markdown parser) is pinned at v0.6.0:
#   git submodule add https://github.com/mity/md4c third_party/md4c
#   git -C third_party/md4c checkout v0.6.0

# Modern FreeType: outline rasterizer + COLRv0/CPAL only, every external dependency off, static lib.
git clone --depth 1 --branch VER-2-13-3 https://github.com/freetype/freetype.git third_party/freetype
cmake -S third_party/freetype -B third_party/freetype/build -G Ninja \
  -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_BUILD_TYPE=Release \
  -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON \
  -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON -DSKIP_TESTS=ON -DSKIP_INSTALL=ON
cmake --build third_party/freetype/build -j8          # → libfreetype.a

# AWTK: build with FreeType + HarfBuzz (recommended — quality, TTC support and shaping all beat stb).
# third_party/ft-shim swaps AWTK's bundled 2.4.11 for the build above without touching AWTK sources.
# AWTK_BACKEND_PLUGINS=ON: awtk.dll carries no renderer; two backend dlls are built instead (gl3 / soft).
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

Notes:

- `AWTK_BACKEND_PLUGINS` / `AWTK_FONT_LOADER` / `AWTK_TEXT_SHAPING` **must match** between the AWTK build and
  the piGui build (piGui includes AWTK's `cmake/awtk_compile_defs.cmake`; mismatched definitions mean
  mismatched struct layouts and available APIs). Mismatches are caught at startup by the backend ABI
  fingerprint instead of mis-painting halfway through a session.
- `-DDIRECTX=OFF`: the SDL2 bundled with current AWTK wrongly insists on the DXSDK under Ninja+MinGW.
- `third_party/ft-shim/freetype_single_header/freetype.h` is an adapter: AWTK's
  `#include "freetype_single_header/freetype.h"` stays untouched and the include order points it at the
  modern FreeType. Without those three shim variables you get AWTK's bundled 2.4.11 (works, no colour emoji).
- The legacy stb loader still works (`-DAWTK_FONT_LOADER=stb`, the default), but the per-glyph fallback chain
  uses the **modern `font_t.init_glyphs`** hook (older AWTK calls it `create_glyphs`), so `third_party/awtk`
  is required.
- The build copies `awtk.dll`, both renderer backend dlls and `SDL2.dll` next to the exe; resources are read
  straight from `res/` (AWTK's `WITH_FS_RES` mode).

<a id="packaging"></a>

## Portable packaging

- The version number lives in exactly one place: `PIGUI_VERSION` in `CMakeLists.txt`. The About page, the exe
  file version, the package name and the git tag all use it.
- Package: `powershell -File tools/pack.ps1` (version read from CMakeLists, or `-Version 0.0.2`)
  → `dist\piGui-<version>-win-x64\` plus a zip of the same name (~6 MB). The script also verifies that the
  file version inside the exe matches the package name.
- Binaries in the package: `pigui.exe` (md4c statically linked), `awtk.dll` (AWTK core + FreeType + HarfBuzz +
  cJSON, all static), `awtk_be_gl3.dll` (GPU renderer), `awtk_be_soft.dll` (software renderer), `SDL2.dll`,
  plus the MinGW runtime DLLs `libstdc++-6.dll`, `libgcc_s_seh-1.dll`, `libwinpthread-1.dll`;
  plus `res\assets\default\raw\{ui,styles,fonts}`, **`res\i18n\*.txt`** (the translation tables — without them
  the build is English-only), `README.md`, `README.zh-CN.md`, `THIRD-PARTY.md`, `LICENSE`. The script also writes a short `README.txt` (how to launch, where the log is). A missing backend dll just
  removes one rendering path (`tools/pack.ps1` warns). `tools/pack.ps1` scans every exe/dll recursively with
  `objdump -p`, copies non-system DLL dependencies into the package, and fails if any remain missing.
- Portable: resources are looked up as “`res` next to the exe” (`setup_res_root()` tries `cwd/res` → exe dir →
  exe's parent …), so the folder can be moved anywhere (verified from a different cwd). Microsoft fonts are not
  shipped (they are read from the system at runtime), and pi is not bundled.
- The exe's file version comes from `version.rc.in` (compiled by windres). **Do not put CJK text in there** —
  windres' code page chokes. Same reason: `tools/*.ps1` files containing CJK must be saved as **UTF-8 with
  BOM**, otherwise PowerShell 5.1 reads them as GBK and fails to parse.
- Release in four steps: bump `PIGUI_VERSION` → re-configure and rebuild (the RC version only lands in the exe
  after a re-configure) → `tools/pack.ps1` → `git tag -a v<version> -m "..." && git push origin v<version>`,
  then upload `dist\piGui-<version>-win-x64.zip` to that tag's Release (zips are not committed; `dist/` is
  gitignored).

<a id="running"></a>

## Running

```sh
cd build && ./pigui.exe                       # reopens the last project
./pigui.exe D:/Work/piGui --send "reply with: ok"   # open a project and send one prompt
./pigui.exe <some-session.jsonl>              # open a session file directly
```

| Env var | Effect |
| --- | --- |
| `PIGUI_PROJECT` | project directory to open at startup |
| `PIGUI_SEND` | one prompt to send automatically once the state is ready |
| `PIGUI_PI_CMD` | override the pi command line (default: `~/.pi/agent/bin/pi-launcher.js`, then `node`/`pi`) |
| `PIGUI_DEBUG=1` | enable debug logging (every RPC record type, extension method names) |
| `PIGUI_LOG=<path>` | write the startup log to a specific file ([Logs](TROUBLESHOOTING.md#logs)) |
| `PIGUI_NOLOG=1` | do not write the log file (there is no console window, so the log simply goes nowhere) |
| `PIGUI_SOFT=1` | force the software renderer even when OpenGL exists (same as `AWTK_BACKEND=soft`) |
| `AWTK_BACKEND=gl3\|soft\|full dll path` | choose the rendering backend (see [Rendering backends as dlls](INTERNALS.md#rendering-backends)); to force the GPU path on a weak GL, `gl3` + `AWTK_GL_MIN=0` |
| `AWTK_BACKEND_DIR=<dir>` | where the backend dlls live if not next to the exe |
| `AWTK_GL_MIN=x.y` | minimum OpenGL for the GPU backend (default 3.0; `=9.9` forces software, `=0` accepts GL 1.1) |
| `PIGUI_NO_MSGBOX=1` | no error message boxes (the ones shown when launched by double-click) |
| `PIGUI_DEMO=1` | fill a synthetic demo transcript (needs the CMake option `-DPIGUI_DEMO=ON`) |
| `PIGUI_NO_MAX=1` | do not start maximized (same as `--no-max`) |
| `PIGUI_CONSOLE=1` | keep the runtime console window (only builds configured with `-DPIGUI_CONSOLE=ON` have one) |

**No console window**: the exe is linked as a GUI-subsystem app (`option(PIGUI_CONSOLE OFF)` in
`CMakeLists.txt`), so launching it from Explorer or by double-click never opens a black console; logs always go
to a file. To watch logs in a terminal, reconfigure with `-DPIGUI_CONSOLE=ON` — that build keeps the console
subsystem, and at runtime piGui unhooks/hides any console unless `PIGUI_CONSOLE=1` is set.

Log level defaults to INFO; `log_debug` output only appears with `PIGUI_DEBUG=1`.
The pi child's stderr is redirected to `%LOCALAPPDATA%/piGui/pi-stderr.log`.

<a id="guided-install"></a>

## Guided install of Node.js and pi

The desktop client opens even when `pi` is not installed. On startup, if `pi_is_installed()` is false, piGui writes a system line and shows an install bar (`install_bar_show()` in `src/app.c`). pi is checked first. Node.js is checked only when pi itself cannot be launched (`pi_is_installed()` / `pi_has_node()` in `src/pi.c`). Failing to start pi for a folder (`start_process()`) shows the same bar.

The bar has one button:

- Node.js is missing (`node` and `npm` are both required): **Install Node.js**.
- Node.js is present and pi is missing: **Install pi**.

A click streams the installer into an expanded tool row in the chat (ANSI colour codes stripped). The button stays disabled until that process exits. Node.js finishing does **not** start the pi install by itself: the bar switches to **Install pi** and waits for a second click. After pi is installed, piGui starts it in the folder that was waiting, or tells you to use the folder button.

### Windows

- **Node.js.** `winget install -e --id OpenJS.NodeJS.LTS`, with `--accept-source-agreements --accept-package-agreements`, started through `cmd.exe` and `CREATE_NO_WINDOW`. If `C:` has less than 4 GB free, a fixed drive with at least 512 MB free is chosen and winget gets `--location <letter>:\nodejs`. That directory is remembered so later lookups of `node.exe` / `npm.cmd` find it. When `C:` has enough space the default location is `%ProgramFiles%\nodejs`. Lookup order after that: `PATH`, the saved directory, `%ProgramFiles%\nodejs`, `%LOCALAPPDATA%\Programs\nodejs`.
- **No winget.** The browser opens <https://nodejs.org/> and the bar stays, so you can install Node.js LTS and click again.
- **pi.** `npm install -g @earendil-works/pi-coding-agent`, with that npm's directory prepended to `PATH`.
- **npm fails.** Fallback: `powershell -NoProfile -ExecutionPolicy Bypass -Command "irm https://pi.dev/install.ps1 | iex"`.

### macOS

- **Node.js.** `brew install node` when `brew` is on `PATH`. Otherwise piGui runs `open https://nodejs.org/` and tells you to install the LTS and restart.
- **pi.** The same global npm install.
- **npm fails.** `curl -fsSL https://pi.dev/install.sh | sh`.

### Linux

- **Node.js is not installed by the app.** The button reports that Node.js has to be installed from <https://nodejs.org/> first, unless `PIGUI_NODE_INSTALL_CMD` is set to a command of your own.
- **pi.** The same global npm install, then the same `https://pi.dev/install.sh` fallback as macOS.

### Overrides

| Env var | Effect |
| --- | --- |
| `PIGUI_NODE_INSTALL_CMD` | replace the Node.js installer command entirely |
| `PIGUI_PI_INSTALL_CMD` | replace the npm install of pi |
| `PIGUI_SIMULATE_NO_NODE=1` | pretend Node.js is missing (the pi check still wins if pi itself launches) |
| `PIGUI_SIMULATE_NO_PI=1` | pretend pi is missing |

The chat line for the npm fallback always names `https://pi.dev/install.ps1`. On Linux and macOS the process that actually starts is `install.sh`.

<a id="manual-testing"></a>

## Note for manual testing

**Do not point piGui at the project directory your current pi session uses** (e.g. running a repo session inside
`D:/Work/piGui` while testing piGui there). pi groups sessions by cwd; the pi started by piGui takes over the
current session and the two interfere. Use another directory, e.g.
`./pigui.exe D:/Work/piGui_scratch --send "..."`.

<a id="test-helpers"></a>

## Test helpers (tools/)

- `tools/fakepi.js`: fake pi speaking the same RPC protocol, to trigger extension dialogs and state.
  `PIGUI_PI_CMD="node tools/fakepi.js select" ./pigui.exe` → `confirm|input|editor|select|notify`
- **UI automation (AWTK appium agent)**: `tools/uiauto_test.py` drives real pi for “new session / send / session file”;
  `tools/uiauto_switch_test.py` with `tools/fakepi_switch.js` deterministically tests session switching (idle
  `switch_session`, failure rollback, spawn a `--session` process while the foreground is busy, re-adopt a background
  session); `tools/uiauto_mention_test.py` tests the composer `@` file completion popup (filtering, Enter/Tab/mouse,
  continuing into directories, quoted paths with spaces); `tools/uiauto_remote_test.py` starts the local service from the
  Remote hosts dialog, verifies mDNS discovery -> add host -> remote session open/prompt, checks the keep-service-on-quit prompt,
  and verifies local services are filtered from LAN discovery by default; `tools/uiauto_remote_folder_test.py` tests the remote folder picker
  (menu, directory scroll, new folder, select folder, delayed session file refresh, collapse persistence);
  `tools/uiauto_remote_delete_test.py` tests remote session deletion and undo via remote trash; `tools/uiauto_url_image_test.py`
  sends a tool result containing image URLs (`https://.../*.png`, `//host/*.png`, UNC paths) and verifies the UI stays responsive
  (regression for treating URL paths as Windows UNC network paths in image path scanning); `tools/uiauto_concurrent_test.py` runs three
  fake-pi sessions concurrently through real work turns (thinking/text streaming + tool calls), switches among them, and verifies UI
  responsiveness, live output, and transcript isolation; `tools/uiauto_queue_switch_test.py` verifies a queued message stays bound to
  its own session across session switches (queue bar/header state hidden on other sessions; steer/withdraw only targets the owner);
  `tools/uiauto_update_test.py` uses a local fake release
  feed to verify the About dialog Upgrade button (check/download/extract/ready and up-to-date states).
  Linux CI (Xvfb virtual display), macOS CI and Windows CI all run these UI automation tests automatically.
  The workflow also runs a scheduled macOS-only build every 30 minutes (`cron: "*/30 * * * *"`) to retry when the
  GitHub-hosted macOS runner is temporarily unavailable; a successful scheduled build attaches the macOS package to
  the matching `v<version>` Release if it exists.
- **About updates & local discovery filter**: the About dialog has a Version & updates card; clicking Upgrade checks GitHub Releases,
  downloads and extracts the platform package in the background, then offers **Restart & upgrade** (a detached helper replaces the
  install folder and relaunches after the app exits). `PIGUI_UPDATE_API_URL` can override the release API for tests; update state lives
  in the app data `updates/` folder. LAN mDNS discovery filters out this machine (loopback / local hostname / local interface IP) by
  default; test builds can set `PIGUI_SHOW_LOCAL_DISCOVERY=1` to show it for UI automation.
- **Cross-machine sessions (MVP)**: click the 🖥 rail button to open the Remote hosts dialog:
  - **Local service** card: auto-generates a token; **Start service** launches the bundled `pigui-agent.js` bound to `0.0.0.0`
    and advertises `_pigui-agent._tcp.local` via mDNS; supports stop and copy-token.
  - **Saved hosts**: add/edit/test/start/delete/refresh. The Add host dialog only configures a host (no start button); the token is
    shown by the remote agent and entered manually. Starting a local host runs the local service; `user@host` starts over SSH.
  - **LAN discovery (mDNS)**: lists nearby `pigui-agent` services found on the LAN; clicking **Add** prefills name/host/port and
    prompts for the token. mDNS broadcasts name, address, port, platform and protocol version only — never the token.
  - Remote sessions are encrypted: a token-based HMAC handshake (the token itself is never sent) followed by AES-256-GCM
    frames for all JSONL / pi RPC traffic; the legacy plaintext protocol is rejected.
  - On quit, if a locally started service is still running, piGui asks whether to **Keep service & quit**, **Stop service & quit**,
    or Cancel.
  - You can still run `node tools/pigui-agent.js --port 8765 --token <token>` manually from the source repo; release packages also
    ship a root-level `pigui-agent.js` (run `node pigui-agent.js --port 8765 --token <token>` after extracting) plus the internal
    copy at `res/assets/default/raw/agent/pigui-agent.js` used by the app. Binds 127.0.0.1 by default; add `--bind 0.0.0.0` for LAN,
    or use `ssh -L 8765:127.0.0.1:8765 user@remote` for tunneling. Hosts are saved to `hosts.json`
    (or `PIGUI_REMOTE_HOSTS`), local service settings to `local-service.json`; tests can override the mDNS port with `PIGUI_MDNS_PORT`.
  - Remote projects appear in the sidebar with `[name]`; clicking a remote session starts/adopts a remote pi RPC process through the agent.
  - The MVP does not yet support remote `@` completion, attachment upload, or remote delete/rename/folder picker.
- `tools/shot.ps1` / `tools/crop.ps1`: screenshots and crops, for eyeballing layout. `-Full` captures the whole virtual
  screen (needed while a native modal dialog is open, since it is a separate window).
- `tools/enumwin.ps1`: list all top-level windows of a process with their class names — used to check “did anything else
  open” (e.g. a stray `ConsoleWindowClass`).
- `tools/winact.ps1`: drive the window (`-Action restore|max|resize`) to verify scaling and maximize.
- `tools/keys.ps1`: send shortcuts to the window, e.g. `-Keys "^=" -Repeat 2` (Ctrl+= twice, for instant zoom).
- `tools/fakemd.js`: fake pi that emits markdown (headings/tables/lists/code/emoji) to verify rendering;
  `PIGUI_PI_CMD="node tools/fakemd.js" PIGUI_FAKE_TEXT=$'...' ./pigui.exe` for custom text.
- `tools/setclip.c` (built as `setclip.exe`): put image / files (`CF_HDROP`) / text on the clipboard, `img|files|text`,
  second argument = “hold for N seconds”, used to test Ctrl+V automatically.
- **`SendKeys` does not reach an SDL window in this environment** (not one key arrives), so keyboard regressions use
  `PIGUI_KEY="ctrl+v,enter,ctrl+="`: it calls `widget_on_keydown` at window level but still walks the real chain.
  Together with `PIGUI_KEYDEBUG=1` (log each key and the clipboard text AWTK reads) and `PIGUI_LAYOUT_DEBUG=1` (log how
  the button row is split).
- `tools/typeit.c` (built as `typeit.exe`): injects **real** keyboard/mouse via `SendInput`. `--text/--enter/--esc`,
  `--click x y` (screen coordinates), `--clickwin x y` (**window client coordinates**, i.e. exactly what
  `PIGUI_POS=1` logs), `--clickshot x y` (screenshot/window-rect coordinates), `--move x y` / `--movewin x y`
  (move the cursor **without** pressing a button — the only way to test hover), `--dragwin x1 y1 x2 y2` (press,
  move through 14 intermediate steps, release — text selection needs to see the motion), `--dblwin x y` (double
  click), `--where` (window rect, client origin,
  DPI, foreground state), `--raise` (bring to front), `--text` for UTF-8 text. Why not `keys.ps1`'s `SendKeys`: those
  are synthetic WM_ key messages that never land in the native folder dialog. Build:
  `gcc -Wall -O1 tools/typeit.c -o tools/typeit.exe -luser32`.
- **`tools/test_new_folder.sh`: real-mouse regression script** (developers only). Coordinates are extracted from
  `PIGUI_POS=1` logs (nothing hardcoded, so a different scale cannot break it), then it clicks: 📂 → dialog → type the
  path → Enter, verifying “pick a folder → start pi in that folder”; then the project row's “+” (verifying it does not
  collapse the project on the way); then the project name (verifying collapse).
- **`tools/test_sel_copy.sh`: text-selection regression with real mouse** (developers only). Uses a fake pi
  (`tools/fakemd.js`) whose message contains a paragraph plus a code block, finds every coordinate from
  `PIGUI_POS=1` logs, then asserts the **clipboard contents** after each gesture: drag half a line, double-click a
  word, the code block's `Copy` button, right-click → `Copy selection`, blank click and `Esc` clearing the selection,
  cross-leaf drag (joined with newlines), `Ctrl+C` inside the composer still belonging to the composer, `Space` not
  switching the sidebar into multi-select, and a selection that must survive 6 s of streaming re-rendering.
- **`tools/test_lang.sh`: multi-language real-mouse regression script** (developers only). Starts with `PIGUI_LANG=de`
  to verify the de table is loaded and the rail stays fixed-width (icon buttons must not grow with the language); then
  clicks 🌐 (`btn_lang`) → grabs the list item coordinates from the dialog → clicks Deutsch → verifies the language
  really changed and was saved to `lang.txt`; finally `PIGUI_LANG_PICK=ja` verifies the redraw after a language change
  does not crash.
- **`tools/test_font_scale.sh`: font-scaling regression script** (developers only). Reads the `font_scale=` debug line
  (`PIGUI_DEBUG=1`) and asserts `PIGUI_FONT_DPI=96/144/192` → `font_scale` 1.00/1.50/2.00; that user zoom folds into it
  (`PIGUI_FONT_DPI=96 PIGUI_SCALE=1.5` → 1.50); that the DPI really comes from the OS (same pixel count as feeding that
  DPI back in). Then it measures the **real** layout (`PIGUI_DEMO=1 PIGUI_LAYOUT_DEBUG=1`): row widths must grow
  proportionally (115 → 164 → 216 px) and a runtime `PIGUI_ZOOM_AT=150` must re-measure the same row bigger.
- **`tools/test_side_times.sh`: sidebar timestamp regression script**. Creates 5 fake sessions (mtimes: now / 7 min /
  3 h / 3 d / 20 d) and uses `PIGUI_ROWS=1` (the log now carries `时间=xxx`) to verify it is not “all Just now” and that
  the 20-day-old row shows a date in the current year.
- `tools/ptest.c`: standalone check of `CreateProcessW` + anonymous pipes for launching the child (useful when startup
  fails).
