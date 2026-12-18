# Troubleshooting and gotchas

Startup logs, machines without OpenGL, layout traps, missing glyphs, and the list to read before changing code.

Build and run: [BUILDING.md](BUILDING.md). Architecture: [INTERNALS.md](INTERNALS.md). Product overview: [README.md](../README.md). 简体中文: [TROUBLESHOOTING.zh-CN.md](TROUBLESHOOTING.zh-CN.md).


## Contents

- [When something goes wrong, read the log (written on every start)](#logs)
- [Machines without OpenGL (no GPU driver / RDP / VM)](#no-opengl)
- [Layout traps (each of these really crashed or really misaligned)](#layout-traps)
- [Missing glyphs / mojibake](#missing-glyphs)
- [Gotchas (read before changing code)](#gotchas)

<a id="logs"></a>

## When something goes wrong, read the log (written on every start)

Double-click launches that die instantly, “works on my machine” differences … nothing stays on screen, so
**every start writes a log file**:

- Location: `pigui.log` next to `pigui.exe` first; if that directory is not writable it falls back to
  `%LOCALAPPDATA%\piGui\pigui.log`, then `%TEMP%\piGui\pigui.log`. The About dialog shows the active path.
- Contents: command line, Windows version, CPU, DPI, resource root, **which awtk.dll was actually loaded**
  (`步骤：实际加载的 AWTK = ...\awtk.dll` — the only line that reveals a mixed pair of renderers),
  **which rendering backend was chosen** (`步骤：渲染后端 = gl3（GPU/OpenGL）`), the probed OpenGL version,
  which font files were used, the session directory and session count, whether pi was found (and why not),
  the pi command line, and AWTK's own log lines (GL init, font loading, …) because `log_set_hook` is installed.
- On a crash it additionally records: the exception code with a plain-language explanation, read/write/execute
  and the target address, the `module + offset` of the faulting instruction, then return addresses found on the
  stack as `module + offset` (up to 20). Send the whole log back and run `sh tools/resolve.sh pigui.log`.
  Release builds carry `-g` (see CMakeLists), so `pigui.exe` offsets resolve to `file:line`; modules without
  line info (e.g. `awtk.dll`) fall back to the nearest symbol.
- Switches: `PIGUI_NOLOG=1` disables the file, `PIGUI_LOG=<path>` picks the path, `PIGUI_CRASH_TEST=1`
  deliberately crashes once so you can check the crash report is complete (developer only).
- Every line is followed by `FlushFileBuffers`, so a crash in step N still keeps step N-1.
- Code: `src/util.c` — `app_log_open` / `app_log_install` / `log_hook` / `log_exc_filter` / `log_stack_scan`.
  They are installed **before** `tk_init()`, so never call AWTK time/filesystem helpers inside them:
  `time_now_ms()` (`stm_now_ms`) dereferences a null pointer before tk_init, which shows up as an instant
  double-click crash (`0xC0000409`). Log timestamps come from our own `GetLocalTime()`.

<a id="no-opengl"></a>

## Machines without OpenGL (no GPU driver / RDP / VM)

Symptom: double-click, window flashes, nothing. The log looks like this (real case):

```
[STEP ] 步骤：开始初始化 AWTK
[STEP ] !!! 崩了：异常代码 0xC0000005（访问违规…）
[STEP ] !!! 操作=执行 目标地址=0x0
[STEP ] !!! 栈里第 1 个可能是返回地址：awtk.dll + 0x33EF88   ->  nanovg_plus_gl.c
```

Cause: AWTK's renderer is GPU-based (nanovg_plus + OpenGL3). Without a driver Windows hands out GDI Generic
OpenGL 1.1 — the context is created fine, but the GL3 entry points (`glGenVertexArrays` and friends) are null,
so the first call is an execute-at-address-0 access violation. Nothing to do with pi (pi was never reached).

Now: before `tk_init`, a bare-WGL probe reads the OpenGL version and adapter string into the log
(`步骤：这台机器的 OpenGL = 4.6（Intel(R) UHD Graphics / Intel…）`), then the backend loader decides: the GL
backend probes again and, if it is not good enough, is skipped in favour of the software backend ([Rendering backends as dlls](INTERNALS.md#rendering-backends)).
If neither backend dll exists you get a message box + log line and a clean exit instead of a crash.
Related switches: `AWTK_GL_MIN=x.y` changes the GL requirement (`=9.9` forces software, `=0` accepts GL 1.1),
`AWTK_BACKEND=gl3` allows only the GPU backend (error exit rather than silently switching to CPU),
`PIGUI_NO_MSGBOX=1` suppresses the dialog. Code: `os_gl_probe` / `os_message_box` in `src/util.c`, and
`awtk_backend_gl_probe` in the AWTK submodule's `src/base/awtk_backend.c`.

<a id="layout-traps"></a>

## Layout traps (each of these really crashed or really misaligned)

- **Clicking a history entry made the window disappear** (memory went from 270 MB to several GB, then crashed):
  AWTK's `line_parser_next_impl` advances zero characters when “the available width is narrower than the first
  character of the line”, `line_size` stays 0, and the outer `line_parser_init` loop `while (index < size)` spins
  forever, `realloc`-appending an element to the line array every iteration. Inline layout pushing the pen near the
  right edge hits exactly that (1–2 px left). Upstream fix: the parser guarantees at least one character per line
  (AWTK `a217577`); local belt: `md_line_flush` gives a segment its measured full width when the split width is too
  small.
- **Glyph mapping misaligned** (e.g. `glyph=9 str=9 sum(str_count)=11 nr=6`): when stitching chain members'
  `init_glyphs` results, `Σ glyph.str_count` and `glyphs->str_length` disagree (HarfBuzz shaping, surrogate pairs and
  colour emoji all change them). Now `len` is first truncated to the first `\0` using `glyphs_init`'s own algorithm,
  then `str_count` / `v2l_maps` / `l2v_maps` are normalised; `PIGUI_GLYPH_CHECK=1` self-checks by walking the line
  parser (missing/out-of-range glyphs are logged).
- **A blank gap between every CJK character**: a label's auto width = text width + left and right margin (default 2
  each) + 1, so using it as “how wide this text is” adds 5 px; with CJK one character per run it looks like spacing
  after every character. Run advances now use `w - margin_left - margin_right - 1`, with the left margin compensated
  at placement time (same for table column widths).
- **Hundreds of labels for one CJK line** (slow): adjacent runs with the same style are merged into one label.
- **Table cells get no inline styling**: column alignment relies on measured pixel widths, and restyling makes the
  alignment estimate unstable.

<a id="missing-glyphs"></a>

## Missing glyphs / mojibake

One AWTK `font_t` uses one face, and missing glyphs are drawn as nothing (symptom: “some characters disappear”).
`src/fonts.c` does:

1. **Parse fonts itself** (read-only): `cmap` format 0/2/4/6/12 answers “does this font have this code point”,
   `hhea/hmtx + cmap` gives advances to answer “is it monospace”. Note **`post.isFixedPitch` is unreliable**:
   SimSun/SimHei/MS Gothic all report 0, so monospace is inferred from metrics (CJK uniform width + Latin `i` and `W`
   equally wide → monospace).
2. **Per-glyph fallback** ([Per-glyph font fallback](INTERNALS.md#glyph-fallback)): one label mixing CJK/symbols/emoji uses one face each, no per-block style
   switching needed.
3. **Last-resort removal**: `fonts_sanitize()` strips code points that **the entire chain cannot draw** (and invalid
   UTF-8) from the **display text** (the text sent to pi is unchanged); debug logs include context:
   `隐藏了 N 个字符（非法 UTF8=24 首个缺字=U+05BF 位置=3）上下文=[...]`. The `非法 UTF8=N` seen in old sessions is
   dirty data written by early argv mojibake, not a new bug.

Diagnostic tool:

```bash
PIGUI_PROBE="garbled text" ./pigui.exe D:/Work/piGui_scratch   # per-code-point coverage
# U+4E2D '中' ui=1 mono=0 sym=-1 monoCJK=1
# U+2713 '✓' ui=0 mono=0 sym=-1 monoCJK=0
```

Candidate font lists: `s_ui_candidates[] / s_mono_candidates[] / s_monocjk_candidates[] / s_sym_candidates[] /
s_more_candidates[] / s_emoji_candidates[]` in `src/fonts.c`.

<a id="gotchas"></a>

## Gotchas (read before changing code)

- **Font sizes: everything is 100%-baseline pixels; the loader convention is the trap.** XML styles /
  `style_get_int("font_size")` / `font_get_glyph()` all take the same number, and it means *device pixels at scale 1* —
  but only because `src/main.c` turns on `font_manager_set_standard_font_size(font_manager(), TRUE)`. Without it the
  loaders read that number as ascent+descent, so MS YaHei text comes out ~24% small and mono/CJK disagree.
  Enlargement must only ever go through `system_info()->font_scale` (set in `scale_compute()`); never scale a font size
  yourself, and never wrap `font_px(base)` in `SC()` again — that is double scaling.
- **Every sidebar timestamp said “Just now”: AWTK's `time_now_ms()` is not wall clock.** It is `stm_now()` (QPC, a
  monotonic counter since boot); compared against a file mtime (milliseconds since 1970) it is always negative, and
  `format_relative_time` clamping to 0 turned everything into “Just now”. Now separated: `now_ms()` only measures
  elapsed time (tool durations, reconnect backoff); wall clock uses `now_epoch_ms()` (converted from
  `GetSystemTimeAsFileTime`).
- **Dates printed as `1657-11-20`: epoch ms → FILETIME forgot the 1601→1970 offset.** FILETIME starts in 1601, so it
  takes `(epoch_ms + 11644473600000) * 10000`; forgetting it is exactly 369 years off. Also call
  `FileTimeToLocalFileTime()` before `FileTimeToSystemTime`, otherwise you get the UTC date (off by one day).
- **`place_holder=` in XML is read by nobody** (this AWTK has no such attribute); input placeholders must use `tips=`
  (`WIDGET_PROP_TIPS` on `edit`/`mledit`, i.e. `edit_set_tips`/`mledit_set_tips`).
- **In bash, env prefixes must be visible at parse time**: `PIGUI_LANG_PICK=ja start_app en` works, but expanding
  `${2:-}` inside the command turns the assignment into a **command name**
  (`PIGUI_LANG_PICK=ja: command not found`). To add env vars dynamically write `VAR=x func` at the call site or use
  `env "$VAR" cmd`.
- **Clicking 📂 did nothing: AWTK's `file_chooser` was missing its resources**.
  `file_chooser_choose_folder()` needs the `folder_chooser` UI resource
  (AWTK ships `res/.../ui/folder_chooser.bin`), which is not in this project's `res/` → `window_open()` fails
  **silently, no error, no dialog**, so it just looked like the button was dead. Now we do not use AWTK for this:
  `os_pick_folder()` in `src/util.c` uses the system dialog directly
  (`IFileOpenDialog` + `FOS_PICKFOLDERS`, COM via `lpVtbl`). Notes: `CLSID_FileOpenDialog`/`IID_IFileOpenDialog` need
  `uuid` linked (already in CMake); buffers from `GetDisplayName` are freed with `CoTaskMemFree`; the dialog is
  **native modal**, so `Show()` blocks the AWTK main loop (tests must close it with real mouse/keyboard from outside;
  `PIGUI_PICK=1` exists precisely to open it for screenshots).
- **Typing a path into a native dialog: `SendKeys` does nothing, and coordinate mismatches are DPI-related** — use
  `tools/typeit.exe` (`SendInput`), and it must itself be DPI-aware (it calls
  `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`), otherwise `SetCursorPos`/`ClientToScreen` get virtualised.
  If clicks miss, use `--where` to inspect coordinates and `--raise` to bring the window forward (plain
  `SetForegroundWindow` is blocked by the foreground lock; simulate Alt before the click).
- **Typing a folder name that does not exist into 📂 returns nothing**: `FOS_PICKFOLDERS` can only select an existing
  directory; pressing Enter on a wrong name does nothing (the dialog stays open). Test scripts must `mkdir` the target
  project directory first.
- **Text “overflowing” is usually not a layout bug but a missing ellipsis flag**: writing `with_ellipses="true"` on an
  XML widget is **ignored** (that is a style property name); the widget property is `ellipses="true"`
  (`WIDGET_PROP_ELLIPSES`). Both `widget_draw_icon_text` (buttons) and `label_paint_text` read
  `widget_get_prop_bool(widget, WIDGET_PROP_ELLIPSES, FALSE)`. Without it the whole string is drawn over the neighbouring
  button (looks like “the attachment name grows out from behind the Stop button”). `lb_session/lb_usage/lb_state/
lb_attach/lb_mode` and the `model`/`thinking` buttons now all set `ellipses="true"`.
- **The Windows clipboard needs SDL compiled with `UNICODE`**: in SDL 2.0.x's `SDL_windowsclipboard.c`, `TEXT_FORMAT`
  is `#ifdef UNICODE ? CF_UNICODETEXT : CF_TEXT`; without the define it uses the ANSI code page and pasting Chinese
  yields U+FFFD garbage (GBK bytes read as UTF-8). Fixed in
  `third_party/awtk/cmake/third_party_libs.cmake` by adding `-DUNICODE -D_UNICODE` to the bundled SDL2 (that is what the
  official Windows builds do). After changing SDL's compile definitions, rebuild AWTK and copy the new `SDL2.dll` into
  `build_ft/` (the POST_BUILD of `cmake --build build_ft` copies it, but it does not run when the exe was not relinked).
- **The bottom button row (model/thinking/attach/clear/attachment name) used to slide under Stop/Send on narrow windows
  with big scaling** (collides at 1280 wide × 1.4, and at 2.0 even model+thinking do not fit one row). `relayout_window()`
  now computes how many rows are needed: model/thinking get their own row (split into two if necessary), the attach row
  shares the row with Stop/Send, and the composer grows by row count (input height unchanged); when it still cannot fit,
  items hide in the order “attachment name → clear button → attach button” (Ctrl+V still works).
  `PIGUI_LAYOUT_DEBUG=1` shows the row count.
- **Under MSYS/MinGW, CJK in `argv` is not UTF-8** (decoded with the ANSI code page at startup), so
  `MultiByteToWideChar(CP_UTF8, ...)` fails outright. pigui uses its own `argv_utf8()` (`CommandLineToArgvW`), and
  `tools/setclip.c` must do the same — otherwise a test tool reports “success” while the clipboard contains garbage and
  you waste an afternoon debugging SDL.
- **Do not write your own parser**: the old home-grown `md_parse` swallowed in-paragraph line breaks and treated tables
  as paragraphs, so lists and tables looked “totally wrong”. After switching to md4c the old `md_parse` must be deleted
  completely — it **collides by name** with md4c's `md_parse(text, size, parser, ud)` (not at link time but as
  `conflicting types` at compile time).
- **Do not pad table cells by character count**: see [Markdown rendering (md4c)](INTERNALS.md#markdown), use measured pixel widths.
- **Never swap themes at runtime** (`assets_managers_set_theme()` / `assets_manager_set_theme()` / `widget_set_theme()`):
  they all call `assets_manager_clear_all_cache()` (styles included), and `assets_manager_set_theme` also calls
  `font_managers_unload_all()`. Style data is freed and the font fallback chains are detached while live widgets still
  point at the old `widget->style_data` → **about twenty consecutive zooms always crash** (`0xC0000005`, stack in
  `widget_get_style_int ← theme_str_value_from ← theme_str_int ← widget_update_style`, i.e. some widget's `style` name no
  longer resolves). `PIGUI_ZOOM=60 PIGUI_MEM=1` reproduces it reliably; the current `style_scale` approach survives 81
  presses with 352 history items open, with no memory growth.
- **`widget_set_style_int()` on a shared style does nothing**: if the style name (our `t_md`/`default`…) is not in AWTK's
  mutable style table, `style_set_int` finds no object and silently does nothing (symptom: changes have no effect). So do
  not edit shared styles — use `widget_set_style_int(w, ...)` (internally `widget_ensure_style(w, FALSE)` creates a
  mutable copy) or `widget_set_style(w, s)`.
- **One mutable style per widget has a cost**: `widget_load_style_data` copies the whole style array, so
  `style_scale_remember` only records `font_size`/`line_gap` — do not move every numeric property there.
- **Do not use `widget_set_theme()` to change themes at runtime**: it calls `font_managers_unload_all()` and clears the
  asset cache, leaving dangling font/style pointers — bouncing the zoom a few times reliably crashes (segfault after
  `load asset default`). Correct way: first destroy the widgets bound to the old styles (chat rows), then
  `theme_set(theme_load_from_data(xml))`, then `widget_update_style_recursive(win)` so existing widgets pick up sizes.
- **A plain `view` never fires `EVT_CLICK`** (in AWTK only controls like `button`/`list_item` emit click on press+release).
  Sidebar and chat rows are created in code, and the earlier `view_create` + `widget_on(EVT_CLICK)` combination simply
  never fired → “clicking a session does nothing”. Now `list_item_create` is used (it only emits click when pressed and
  not dragged, so scroll drags do not misfire). For clickable labels use `EVT_POINTER_DOWN` (as in “Back to bottom”).
- **DPI awareness must be declared before any window is created**: call `os_set_dpi_aware()` before `tk_init()`;
  otherwise Windows renders at 96 dpi and stretches (everything blurry), `GetDpiForWindow` always returns 96 and moving
  to another monitor never recomputes font sizes.
- **`scroll_view`'s `yoffset` is positive downwards** (range `0..virtual_h-h`): it used to be written as “negative
  downwards” (`sv->h - total`), drawing content below the viewport → any time scrolling was needed the screen went blank
  (opening a long session, wheel scrolling, all looked dead). Correct: to the bottom `scroll_view_set_offset(sv, 0,
  total_h - h)`; at-bottom check `yoffset + h >= total_h - 24`.
- **AWTK XML does not support offset expressions like `x="r-76"`, `y="b-56"`**: the offset is dropped (becomes `r`/`b`)
  and buttons stack invisibly. Only `c/m/r/b`, absolute values, and `-N` / `N%` for width/height work. That is why all
  main-window dynamic layout lives in `relayout_window()` in `src/app.c`; dialogs have fixed sizes and use absolute
  coordinates.
- **In a wide-character format string, `swprintf`'s `%s` treats the argument as a narrow string** (MinGW/MSVC semantics);
  passing a `wchar_t*` needs `%ls`, otherwise the path is truncated to one character.
- **The environment block must have exactly one `\0` after each entry**, plus a final empty string for the double
  terminator; one extra `\0` makes node crash at a `CSPRNG` assertion (exit code 134).
- **Strip inherited `PI_*` from the child environment**, otherwise the inner pi thinks it is inside a managed environment.
- **Do not ship system fonts in the repo** (YaHei/Consolas have licence problems). Only AWTK's own fonts stay as a
  fallback; the real fonts are read from `C:/Windows/Fonts` and registered at startup (see [Fonts: read from the system at runtime](INTERNALS.md#system-fonts)).
- **In a TTC, each face's table offsets are relative to the start of the file**, not to that face; when copying a face
  directory into a new sfnt you must take tables relative to the file start and rewrite offsets relative to the new
  buffer. Also the TTC header field order is `tag, version, numFonts, offsets[]` (reading `version` as `numFonts` gives
  131072). Getting this wrong shows up as “every character disappeared” (stb receives a face with no valid cmap) rather
  than an error.
- **`post.isFixedPitch` cannot be used to detect monospace**: SimSun/SimHei/MS Gothic all report 0. Infer it from
  `hhea/hmtx` metrics: CJK equally wide and Latin `i`/`W` equally wide.
- **Truncating strings by bytes cuts UTF-8 characters in half** (symptom: mojibake/replacement boxes in some session
  titles). After truncation call `utf8_trim_partial()`; `sessions.c` counts title length in code points.
- **Prefer ASCII (`+ - [ ] * ·`) and real words in the UI**: even YaHei does not have every symbol (`●▸▾✓✗★↓` are
  incomplete), and a missing one is blank space (it is now removed by `fonts_sanitize`, which still looks like “a
  character dropped”). The left rail is a rare exception: its four buttons are emoji icons (📂 🔄 🌐 ℹ️) drawn by the
  Twemoji colour path, which is safe precisely because icons are never translated.
