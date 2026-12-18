# Architecture and internals

How the native client is put together: renderer DLLs, fonts and colour emoji, interface language, session processes, Markdown, text selection, and attachments. Behaviour notes that used to live in the README feature list are kept here with their code names.

Build and run: [BUILDING.md](BUILDING.md). Logs and gotchas: [TROUBLESHOOTING.md](TROUBLESHOOTING.md). Product overview: [README.md](../README.md). 简体中文: [INTERNALS.zh-CN.md](INTERNALS.zh-CN.md).


## Contents

- [Features](#ui-surface)
- [Fonts / colour emoji](#colour-emoji)
- [Rendering backends as dlls: one exe, backend chosen at runtime](#rendering-backends)
- [Fonts: read from the system at runtime (no commercial fonts in the repo)](#system-fonts)
- [Per-glyph font fallback](#glyph-fallback)
- [Font memory (load a face only when it is needed; never keep two copies)](#font-memory)
- [Font size = **100%-baseline pixels**; one scale knob (`system_info()->font_scale`)](#font-scale)
- [Interface language (i18n): the English string *is* the key](#i18n)
- [Sessions and processes: a turn the user is running must not be interrupted](#sessions)
- [Opening historical sessions](#history-sessions)
- [Deleting / stopping sessions: reversible by default, one confirmation at most](#delete-sessions)
- [Where emoji stand today](#emoji-status)
- [Markdown rendering (md4c)](#markdown)
- [Selecting and copying chat text (drag, double-click, `Ctrl+C`)](#text-selection)
- [Composer attachments (images / files): only paths go to pi](#attachments)

<a id="ui-surface"></a>

## Features

- **Session sidebar**: scans `~/.pi/agent/sessions` grouped by project (cwd), shows the session title
  (first user message) and a relative timestamp, opens a session on click, collapses/expands a project
  when you click its name (▸/▾), and **the “+” on a project row starts a new session inside that folder**.
  There is a filter box at the top.
- **Session management**: a state dot per row (green running / yellow opened / grey hollow not open), right-click
  menu (`Open` / `Stop pi` / `Delete (move to trash)` / multi-select / `Undo last delete`), multi-select with
  `Ctrl`/`Shift`/`Ctrl+A`/`Del`, and deletions that go to a trash folder with a 10 s undo bar — see
  “Deleting / stopping sessions”.
- **Left rail — four icon buttons** (icon-only, never translated, never resized for a language):
  **📂** pick a folder and start pi (and a new chat) in it — the same thing Ctrl+O does;
  **🔄** rescan sessions; **🌐** interface language; **ℹ️** about.
  The icons are set from `s_rail_icons` in `src/app.c` (and mirrored in `main.xml`).
  To start a new chat inside an already open project use the sidebar project row's “+”, or Ctrl+N.
  History: this used to be two text buttons, “New” and “Open”, which did exactly the same thing, so one
  was deleted; later the remaining words became icons — they stay recognisable if you accidentally switch
  to a language you cannot read, and the rail no longer has to grow for Latin/Cyrillic words.
- **Chat area**: user messages (right-aligned bubbles), assistant messages (block-level Markdown, monospace
  code blocks, indentation preserved), thinking blocks (click to expand), tool calls (click to expand
  input/result, with duration and status), system messages (compaction, errors, …). Text is selectable: drag,
  double-click a word, triple-click a line, `Ctrl+C`, right-click → copy, plus a `Copy` button on every code block
  (see “Selecting and copying chat text”).
- **Composer**: multiline input, Enter sends / Shift+Enter newline, model and thinking-level buttons
  (popup picker with a filter), Stop / Send.
- **Attachments**: multi-select file dialog, drag files onto the window, **Ctrl+V paste** (files copied in
  Explorer keep their real path; in-memory images such as screenshots are saved to a temp PNG).
  Only paths are handed to pi — pi reads them with its own `read` tool (see “Composer attachments”).
- **Never interrupt a running turn**: only **Stop** interrupts. Clicking another session only changes the
  view (the running one moves to the background, is marked “(running)” in the sidebar, and a toast appears
  when it settles); submitting while a turn runs queues the message as a `follow_up`.
- **Extension UI** (`extension_ui_request`): `confirm` / `input` / `editor` / `select` dialogs answered with
  `extension_ui_response`; plus `notify` (into the chat), `setStatus` (merged by `statusKey`, shown in the
  sidebar footer), `setTitle`, `setWidget`, `set_editor_text`.
- **Interface language**: 简体中文 / English / 日本語 / 한국어 / Deutsch / Français / Español / Русский.
  Pick it from the **🌐 icon button** in the left rail; it redraws immediately and is remembered
  (`%LOCALAPPDATA%\piGui\lang.txt`). If you never picked one, your Windows UI language is used.
  Each list entry is written in its own language (`简体中文`, `한국어`, …) and the dialog title carries the
  current language code (`Oberflächensprache (de)`), so a wrong choice is recoverable.
  The translation keys are the English strings themselves (see “Interface language (i18n)”).
- **Window**: freely resizable, standard Windows maximize/restore, starts maximized (`--no-max` to disable).
  Every layout is recomputed from the current window size in `relayout_window()`.
- **No console window**: the exe links as a GUI-subsystem app, so double-clicking it never flashes a black
  console. All logging goes to a file.

<a id="colour-emoji"></a>

## Fonts / colour emoji

- Fonts are **read from the system at runtime** (`C:/Windows/Fonts` and
  `%LOCALAPPDATA%/Microsoft/Windows/Fonts`); no Microsoft fonts are shipped. The body chain `default` and the
  code chain `mono` each carry several faces and pick one **per code point** based on `cmap` (`src/fonts.c`).
- Colour emoji: `res/assets/default/raw/fonts/twemoji.ttf` (Twemoji Mozilla, **COLRv0 + CPAL**, ~1.4 MB).
  `src/coloremoji.c` enumerates layers with FreeType → rasterises each layer at 8bpp → composites with the
  CPAL palette → hands AWTK a premultiplied RGBA glyph (`GLYPH_FMT_RGBA`). Both render paths draw it: the GPU
  path blits it as a texture in `vgcanvas_nanovg_plus.inc`, the software path blends it per pixel in
  `lcd_mem_draw_glyph_rgba` (`src/lcd/lcd_mem.inc`) — both live in the submodule. Cached by (code point, size).
  It only claims emoji code points, so ordinary symbols such as `✓ ★ ─ ①` stay with the monochrome system font.
- Twemoji artwork is **CC-BY 4.0** (X Inc.); the font file comes from <https://github.com/mozilla/twemoji-colr>.
- The system `C:/Windows/Fonts/seguiemj.ttf` uses an early draft of COLRv1 (Win11 26300) that public parsers
  cannot read (CPAL/paint offsets are garbage) and current FreeType has no final COLRv1 paint API — so it is
  only used as a monochrome emoji fallback.
- Related env vars: `PIGUI_NO_COLOR_EMOJI=1` disables colour glyphs, `PIGUI_CE_DUMP=<dir>` writes the composited
  bitmaps as BMP for debugging, `PIGUI_FONT_DEBUG=1` logs per-code-point coverage and the glyphs shaping produced.

<a id="rendering-backends"></a>

## Rendering backends as dlls: one exe, backend chosen at runtime

Product shape: `pigui.exe` + **one** `awtk.dll` (contains no rasterising code at all) + two renderer backend dlls.

| File | What is inside | When it is used |
|---|---|---|
| `pigui.exe` | the app itself + md4c (static) | the only entry point (there is no second exe) |
| `awtk.dll` | AWTK core: tkc / widgets / lcd base / native_window / fonts (FreeType + HarfBuzz) / cJSON / vgcanvas interface layer | always loaded |
| `awtk_be_gl3.dll` | nanovg_plus + glad/OpenGL + `lcd_nanovg.c` | OpenGL available (default) |
| `awtk_be_soft.dll` | nanovg + AGGE + `lcd_sdl2.c` + memory framebuffer | no OpenGL: no driver / RDP / VM |
| `SDL2.dll` | window + input | always loaded |

The `awtk_be_*.dll` link back against `awtk.dll`, so font state, allocators and widget state exist exactly once.
Switching backend only changes which dll gets loaded — on a machine that only ships `awtk_be_soft.dll`, mouse,
keyboard, font loading, Markdown and widget logic behave identically to the GPU build.

Implementation lives in the AWTK submodule (`src/base/awtk_backend.h`/`.c`,
`src/backend/awtk_backend_be_gl3.c`, `src/backend/awtk_backend_be_soft.c`):

- The backend is loaded **before the native window is created**: whether SDL must be given OpenGL attributes and
  `SDL_WINDOW_OPENGL` depends on which path is taken. Default order `gl3` → `soft`; `AWTK_BACKEND=gl3|soft|dll path`
  forces one; `AWTK_BACKEND_DIR=dir` says where the dlls are (default: next to the exe).
- Each candidate is `LoadLibraryExW`-ed (with `LOAD_WITH_ALTERED_SEARCH_PATH`, so it prefers the `awtk.dll` in the
  same folder), `awtk_backend_entry` is fetched, the `abi` magic and `awtk_backend_abi_fingerprint()` are verified,
  then `probe()` runs: the GPU backend probes OpenGL with bare WGL (`AWTK_GL_MIN=x.y`, default 3.0); software is
  always available. Context creation and window creation come after `probe()` — no window is ever opened just to test.
- The fingerprint includes the size of every cross-boundary struct (`awtk_backend_t` / `lcd_t` / `native_window_t` /
  `canvas_t` / `glyph_t` / `glyphs_t` / `font_t` / `font_vmetrics_t`) plus macros that change struct layout or glyph
  size conventions (`WITH_GPU`, `WITH_VGCANVAS`, `WITH_BITMAP_BGRA`, `WITH_FS_RES`, `WITH_FAST_LCD_PORTRAIT`,
  `WITH_LCD_CLEAR_ALPHA`). Mismatched macros are reported clearly at startup instead of painting garbage later.
  (Font engine / shaping macros do not affect the cross-boundary structs but are compiled into the **core**, so they
  still have to match.)
- `WITH_GPU` changes whether `font.c` multiplies glyph sizes by `device_pixel_ratio`, so in plugin mode `types_def.h`
  no longer auto-defines `WITH_NANOVG_GPU` — core and backend must agree on one glyph-size convention. The GPU
  backend's own renderer code uses `WITH_NANOVG_PLUS_GPU`, and the two relevant guards in
  `vgcanvas_nanovg_plus.inc` were relaxed to `#if defined(WITH_GPU) || defined(WITH_NANOVG_PLUS_GPU)`.
- The LCD instance, GL context and SDL renderer live inside the backend dll, so backend modules are never
  `FreeLibrary`-ed (they live as long as the process).
- Framebuffer-backed vgcanvas (`vgcanvas_create`, needed by the memory LCD) is provided by the backend in plugin
  mode: the software one supplies it, the GPU one returns NULL with a warning (`lcd_mem` only exists on the
  software path).

piGui (`src/main.c`) only does three things: log the probed OpenGL version, translate `PIGUI_SOFT=1` into
`AWTK_BACKEND=soft`, call `awtk_backend_load()` and log the result (`步骤：渲染后端 = gl3（GPU/OpenGL）`).
If neither backend dll can be found it shows a message box, logs exactly which file is missing and exits with 1 —
it no longer crashes inside AWTK.

Building AWTK in plugin mode (produces `awtk.dll` + both backends):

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

piGui defaults to `third_party/awtk/build_be` (`-DAWTK_BUILD=...` overrides).
⚠ piGui's own `CMakeLists.txt` also sets `AWTK_BACKEND_PLUGINS=ON`; the two builds must define the same macros,
otherwise the same headers produce different struct layouts and inline behaviour in exe and dll.
The build copies `awtk.dll` + both backend dlls + `SDL2.dll` (custom target `pigui_runtime`: it also runs when
only a backend dll was rebuilt — do not rely on the exe's POST_BUILD).

Measured difference between the two paths (same workload: open 178 history items + 25 wheel scrolls + 25 zooms,
35 s sample): GPU 16.3 CPU-seconds / 170 MB working set; software 11.1 CPU-seconds / 178 MB. Both stay responsive;
CPU time goes to text layout, not rasterisation. Fonts, Markdown, colour theme and scaling are identical.

Colour emoji work on **both** paths: GPU uses the `GLYPH_FMT_RGBA` texture path in `vgcanvas_nanovg_plus.inc`;
on the software path **text never goes through vgcanvas** — the memory LCD blits glyphs into the framebuffer
itself (`lcd_mem_draw_glyph8` / `lcd_mem_draw_glyph4` in `src/lcd/lcd_mem.inc`), which used to `RET_FAIL` for
colour glyphs (symptom: “emoji show nothing”, not a silhouette). `lcd_mem_draw_glyph_rgba` was added:
premultiplied RGBA → straight alpha → the per-pixel-format `blend_pixel`. `ce_supported()` no longer returns
`FALSE` based on compile macros (`src/coloremoji.c`).

- **Wrong place fixed first**: the obvious guess was the software vgcanvas (`fill_text_by_glyphs` in
  `vgcanvas_nanovg.inc` and `vgcanvas_nanovg_soft_text.inc`); log probes proved **those were never called** and the
  change was reverted. With this configuration the memory LCD never calls `vgcanvas_fill_text*`; text goes through
  `base->draw_glyph = lcd_mem_draw_glyph`, vgcanvas only draws shapes and images. To change text rendering, edit
  `lcd_mem.inc` only. The other LCD implementation, `lcd_vgcanvas.inc`, *does* call `vgcanvas_fill_text` — if that
  one is ever switched to, colour glyphs must be handled there too.
- **Trap**: macros like `color_to_pixel(c)` expand to a `{r,g,b}` initializer list, so they only work in a
  declaration initializer; `px = color_to_pixel(c);` or using it as a function argument does not compile
  (`lcd_mem.inc` is compiled once per pixel format and the error points at `src/base/pixel.h`).
- **Trap (historical)**: in the MinGW-generated `.def`, the `LIBRARY` line decides which dll name goes into the
  import library. When there were two exes and two AWTKs (`pigui-soft.exe` + `awtk_soft.dll`), a hardcoded
  `LIBRARY awtk` made `pigui-soft.exe` load the GPU build while its log claimed software rendering — and it kept
  crashing on machines without OpenGL. `CMakeLists.txt` now rewrites the `LIBRARY` line to match the output name,
  and backend import names follow. As a guard, every start logs `步骤：实际加载的 AWTK = <full path>`.
- **It used to be two exes / two AWTKs** (`pigui.exe + pigui-soft.exe`, `awtk.dll + awtk_soft.dll`): font chain,
  widgets, logging and crash handling duplicated, so every fix had to be applied twice and the package was bigger.
  Now there is exactly one of everything.
- AWTK-side additions for this structure (committed in the submodule): `cmake/awtk_options.cmake`
  (`AWTK_BACKEND_PLUGINS` / `AWTK_BACKEND_LIST`), `cmake/awtk_compile_defs.cmake` (core without renderer macros in
  plugin mode), `cmake/src_libs.cmake` and `cmake/third_party_libs.cmake` (each renderer built as its own static
  lib, fed to its own backend dll), `src/vgcanvas/vgcanvas_nanovg_gl_stub.c` (`awtk.def` is scanned from headers and
  lists `vgcanvas_create_gl2/gl3`; the GL-less core needs two stubs returning NULL or linking fails).

<a id="system-fonts"></a>

## Fonts: read from the system at runtime (no commercial fonts in the repo)

`res/assets/default/raw/fonts/` only contains AWTK's own `default.ttf` / `default_full.ttf` (AWTK is Apache-2.0),
as the last-resort fallback. **Microsoft YaHei, Consolas etc. are not shipped** (licensing).

The fonts actually used are discovered **at startup** from the system font folders and registered into AWTK
(`src/fonts.c`, `fonts_install(res_root)` called from `app_open()`, ~0.2 s):

| AWTK font name | Where it comes from (in priority order) | This machine |
|---|---|---|
| `default` (body) | `msyh.ttc` → Noto Sans SC → SimSun/SimHei … → built-in fallback | `C:/Windows/Fonts/msyh.ttc` |
| `mono` (code) | Cascadia → `consola.ttf` → built-in fallback | `C:/Windows/Fonts/consola.ttf` |
| `piMonoCjk` (CJK inside code) | monospace **and** contains CJK (decided from hmtx metrics) | `C:/Windows/Fonts/simsun.ttc` |
| `piSym` (missing symbols in body) | `segsym.ttf` / `SegoeIcons.ttf` / `segmdl2.ttf` / `micross.ttf` … | `C:/Windows/Fonts/micross.ttf` |
| `piExtra*` (missing glyphs) | whatever makes the chain cover more characters | `C:/Windows/Fonts/NotoSansSC-VF.ttf` |
| `piEmoji` (emoji) | `seguiemj.ttf` / Noto Color Emoji … | `C:/Windows/Fonts/seguiemj.ttf` |

These are not registered as independent font names but hang under the two **fallback chains** `default` / `mono`
(see next section).

Key trick: **register the runtime fonts under the same names the styles use** (`default`/`mono`).
`font_manager_get_font()` matches registered names first, so it never loads a resource file — the style XML needs
no changes, and if registration fails the built-in AWTK fonts are used automatically.

Log sample:

```
piGui: 注册字体 default <- C:/Windows/Fonts/msyh.ttc（19583608 字节）
piGui: 注册字体 mono <- C:/Windows/Fonts/consola.ttf（453088 字节）
piGui: 等宽中文字体 monocjk=C:/Windows/Fonts/simsun.ttc
piGui: 补入回退字体 C:/Windows/Fonts/NotoSansSC-VF.ttf（能补 11 个字符）
piGui: 补上 emoji 字体 C:/Windows/Fonts/seguiemj.ttf（能补 19 个）
piGui: 字体就绪（用时 336ms）正文=…msyh.ttc 等宽=…consola.ttf 等宽CJK=…simsun.ttc 符号=…micross.ttf emoji=piEmoji 回退=开
```

TTC trap: AWTK's stb **does not understand TTC (font collections)**, so `sfnt_extract()` in `src/fonts.c` rebuilds
one face into a standalone sfnt in memory (rebuilds the table directory, offsets made relative to the new buffer;
checksum fields zeroed). (In a TTC each face's table offsets are relative to the **start of the file**, not to the
start of that face.)

<a id="glyph-fallback"></a>

## Per-glyph font fallback

`src/fonts.c` implements its own “chain font” object (`fb_font_t`), registered as `default` / `mono`:

- Each chain carries several faces (body chain: YaHei → symbols → monospace CJK → monospace → gap fillers → emoji).
- It implements the modern `font_t.init_glyphs`: split the string by “which member can draw this”, hand **each
  run** to that member for shaping+rasterisation (HarfBuzz still applies, emoji surrogate pairs produce one glyph),
  then stitch the results: accumulate advances, recompute `l2v_maps`/`v2l_maps`, redirect `next_glyph` pointers,
  copy each bitmap so they can be freed together.
- Coverage is decided by **our own cmap parsing** (`cmap` format 0/2/4/6/12), which avoids hitting `.notdef` boxes.
- So a mixed line like `中✓★─①😀` gets one face per character: `中`→YaHei, `✓`→Noto, `─`→Consolas, `😀`→Segoe UI Emoji.
- Verification (`PIGUI_FONT_DEBUG=1` at startup; it runs a mixed sample and loads every face in the chain, so it is
  off by default):

```
piGui: 链 default 整形出 11 个字模： U+4E2D 12x12 adv=14 有位图 U+2713 11x13 adv=10 有位图 … U+D83D 21x21 adv=26 有位图
```

- A/B without fallback: `PIGUI_NO_FALLBACK=1`.

<a id="font-memory"></a>

## Font memory (load a face only when it is needed; never keep two copies)

For FreeType to shape/rasterise a face it needs the **whole sfnt** (cmap/hmtx/glyf/loca/GSUB…); laziness can only
save the bitmap cache (a few MB), the tables must stay resident. Therefore:

- **Coverage tables compressed**: the chain relied on our own cmap parsing, but `font_cov_t` used to keep the entire
  font file in memory (the cmap pointers pointed into it) — i.e. every font was stored twice (FreeType copy +
  coverage copy, 68 MB total). Now the cmap is reduced to a `[lo,hi]` range table (**68 MB → 10 KB**) and the file
  bytes are released immediately (`font_cov_shrink`). If no reliable ranges can be derived (format 2 only, or too
  many ranges) it falls back to “assume it can draw everything” — better to draw extra than to drop characters.
- **Lazy faces**: chain members only record `path` + coverage (the `s_faces` registry); the file is read the first
  time a code point actually needs it (log: `用到才读字体 …`). Both chains sharing a path share one copy. Startup
  only reads the body and monospace fonts.
- Measured (`PIGUI_MEM=1` prints working set / private bytes per stage):

| Stage | Before | After |
|---|---|---|
| Startup | 258MB / 211MB | **142MB / 95MB** |
| Open 177 history items (bold, CJK-in-code, symbols, emoji all loaded on demand) | 268MB / 214MB | **~180MB / 130MB** |

  Remaining savings: variable fonts read (18 MB) to cover 3 characters (filter by chars-per-MB), TTC face extraction
  keeping original and extracted copy alive simultaneously (~40 MB peak), FreeType per-face glyph cache limits.

<a id="font-scale"></a>

## Font size = **100%-baseline pixels**; one scale knob (`system_info()->font_scale`)

- Every `font_size` (XML styles, `widget_set_style_int`, `MENU_FS` / `RAIL_ICON_FONT` in code) is a **pixel at 100%
  (96 dpi)** — `14` means the glyph body (em) is 14 device pixels tall on a 100% screen at zoom 1. Nothing in the
  codebase uses points, and there is no `font_set_dpi()` anywhere.
- One trap in AWTK's font loaders decides what that number means: they treat `font_size` as the
  **ascent+descent height** (the stb_truetype convention, `stbtt_ScaleForPixelHeight`; `font_ft_get_char_size()`
  in the fork reproduces it for FreeType). MS YaHei has `(asc-desc)/em ≈ 1.32`, so a raw `18` renders as a ~13.6px
  body, and different faces disagree (`consola` ratio 1.0 vs `msyh` 0.758 — mono bigger than CJK at the same size).
  piGui therefore calls `font_manager_set_standard_font_size(font_manager(), TRUE)` right after `tk_init`
  (`src/main.c`): `canvas_set_font()` then compensates per face, so **rendered em == font_size × font_scale for every
  font**. `PIGUI_STD_FONT_SIZE=0` switches it back off (A/B comparison, debugging).
- Enlarging is **one number**: `scale_compute()` (`src/app.c`) calls `system_info_set_font_scale(system_info(), s_scale)`
  with `s_scale = (DPI ÷ 96) × user zoom × Windows "text size"`. The same `s_scale` drives geometry (`SC(v)`) and
  `line_gap` (`src/style_scale.c`), so glyphs, boxes, padding and line spacing always stay in proportion.
  Switching monitors, pressing `Ctrl+=`, or moving the Windows accessibility slider changes that single value; the XML
  never changes.
- The Windows “Make text bigger” slider (`HKCU\Software\Microsoft\Accessibility\TextScaleFactor`, `os_text_scale()` in
  `src/util.c`) is a *separate* axis from display DPI and is multiplied in. Force it with `PIGUI_TEXT_SCALE=1.25`,
  ignore it with `PIGUI_NO_TEXT_SCALE=1`.
- AWTK-side patches needed for this (in the submodule, all ABI-neutral):
  `system_info_set_font_scale()` upper bound raised `2 → 6.0` (200% display scaling × 200% user zoom = 4.0 was being
  rejected); `canvas_set_font()` now *rounds* `base × font_scale` and clamps to `1..0xFFFF` instead of truncating
  (`14 × 1.2 = 16.8` became `16`) and overflowing `font_size_t`; `text_edit` also remembers the current `font_scale`,
  so `Ctrl+=` re-lays out the composer instead of keeping cached line heights.
- `src/style_scale.c` does **not** touch font sizes — only `line_gap` (which `font_scale` does not apply to), with the
  per-widget originals trick. `PIGUI_SCALE_DEBUG=1` dumps `样式像素 × font_scale → 实际像素`.
- Still true (unchanged): `os_set_dpi_aware()` must run **before** `tk_init` (Per-Monitor V2, with fallbacks),
  otherwise Windows stretches the window and the real DPI is unavailable; dialog **geometry** is still scaled
  (x/y/w/h — the relative XML notations `w="-48"`, `h="-104"`, `x="m"` are linear in the size, so multiplying equals
  recomputing at the scaled design size); code metrics (sidebar row height, composer height, button sizes, chat
  `PAD/GAP/INNER_PAD`) still go through `SC(v)`; dynamically created rows still get an extra
  `style_scale_*` pass (`scale_fixup_timer`, 150 ms after the window opens) — now for `line_gap` only.
- Anything that measures text in code uses `font_px(base_px)` (= `SC(base_px)`) and must **not** apply `SC()` again.
  `TK_DEFAULT_FONT_SIZE` stays AWTK's own `18` (pixels, this convention).
- DPI is only ever queried in `os_window_dpi()` / `os_window_dpi_scale()` (`src/util.c`): `GetDpiForWindow`, fallback
  `GetDeviceCaps(LOGPIXELSX)`, fallback 96. The Windows-specific part stays inside `util.c`; AWTK stays
  platform-neutral.
- Test knobs: `PIGUI_FONT_DPI=144` pretends the screen is 144dpi (i.e. forces `s_scale = 1.5`, so regressions are
  deterministic); `PIGUI_SCALE=1.4` / `%LOCALAPPDATA%\piGui\scale.txt` stay as they were.
- Tests: `bash tools/test_font_scale.sh` — `font_scale` follows DPI (1.00/1.50/2.00), user zoom folds into it, the DPI
  really comes from the system (feeding the same DPI back gives the same pixels), and — measured from the real layout
  dump (`PIGUI_DEMO=1 PIGUI_LAYOUT_DEBUG=1`), not from the log — text widths and row heights grow proportionally
  (115 → 164 → 216 px at DPI 96/144/192) and follow a runtime `PIGUI_ZOOM_AT=150`.
- Shortcuts unchanged: `Ctrl+=` in, `Ctrl+-` out, `Ctrl+0` reset (user zoom 0.6–2.0); `dpi_timer` (800 ms) still
  re-computes on monitor/scale changes. The expensive chat relayout is still deferred 150 ms in `pump_timer`, and the
  reading position is restored proportionally.
- Because the fixes live in the submodule, `awtk.dll` must be rebuilt (`cmake --build third_party/awtk/build_be`) and
  the parent repo's submodule pointer bumped.

<a id="i18n"></a>

## Interface language (i18n): the English string *is* the key

- **key = the English text**: code says `TR("Open")`, `res/assets/default/raw/ui/*.xml` says `text="Open"`, other
  languages look it up in `res/i18n/<code>.txt` (`Open=打开`). A missing entry falls back to the English key — no
  blanks, no mojibake, so adding a string never breaks the other languages first.
- **Maintained in one place**: the `KEYS` table in `tools/gen_i18n.py` (per row: English key, zh, ja, ko, de, fr,
  es, ru).
  - `python tools/gen_i18n.py` writes the 7 `res/i18n/*.txt` files (no `en.txt`: the key already is English).
  - `python tools/gen_i18n.py --check` verifies every key used in code + XML exists (a missing one silently shows
    English), reports table entries no longer used by the UI, and compares `%d/%s/%.0f` format specifiers per row
    (a mismatch would crash).
  - `--apply` was the one-off migration that turned the original Chinese literals into English keys; not needed now.
- **The whole left rail is icons, no words**: `s_rail_icons` in `src/app.c` (📂 🔄 🌐 ℹ️), mirrored in `main.xml`.
  Icons are not in the translation table and are never re-translated, so if you switch to a language you cannot
  read, all four entry points are still recognisable. Picker entries use each language's own name plus its code
  (`简体中文 (zh)`, `Deutsch (de)` …) and the title shows the current code (`Oberflächensprache (de)`).
- **Runtime**: `src/i18n.c` loads one text file at startup (one entry per line, `#` comments, `\n` = newline),
  sorts by key and `bsearch`es. `i18n_apply_tree()` walks a freshly created window/dialog and replaces `text` and
  `tips` (placeholders) from English to the current language; after a language change `i18n_refresh_ui()` re-sets
  the fixed main-window strings by name, re-applies the rail icons, then runs
  `update_header/update_side_foot/refresh_sidebar_now/...`. **Already rendered conversation content is not
  re-translated** (that is user/model text, not UI chrome).
- **Language selection order**: `PIGUI_LANG=<code>` > `%LOCALAPPDATA%\piGui\lang.txt` > Windows UI language
  (`GetUserDefaultUILanguage`). If the file does not exist nothing changes (log: `缺语言文件`).
- **Layout follows the language**: the rail is icon-only so `RAIL_W = 56` for every language (it used to widen to 92
  via `i18n_wide_words()` for Latin/Cyrillic words; with icons that is no longer needed, the helper is kept for
  other uses). What *is* language-sensitive is the **sidebar time column**: `"3 天前"` is short but
  `"2026-11-20"`, `"vor 3 Tagen"`, `"5 мин назад"` are long, so the column is `SC(112)` (follows the font size) and
  **gives `SC(14)` to the right-hand scroll bar** — otherwise the last letters of the timestamp sit on top of
  `scroll_bar_d` and look like they overflow the panel.
- **Singular/plural timestamps are two keys**: `"%lld day ago"` / `"%lld days ago"` (chosen by value in
  `format_relative_time`). With one key you get German ungrammaticality like `vor 1 Tagen`; zh/ja/ko are identical
  for both, and Russian uses a number-neutral abbreviation (`%lld дн. назад`). The minute/hour buckets use
  abbreviations (`min`, `h`), which have no grammar problem.
- **Why not AWTK's built-in `locale_info`**: it requires someone to install the global `locale_info()` (this AWTK
  does not, so `tr` returns the input verbatim) and its `strings.xml` is a tree where one edit means rebuilding resources.
- **Trap: keys containing `=` or starting with spaces**. The table is `key=translation`, one per line: `=` inside a
  key is written as `\=` when generating (`find_sep()` in `src/i18n.c` only accepts unescaped `=` — e.g.
  “Ctrl+= …”, “… set PIGUI_SOFT=1.”), and leading spaces in keys **must not be trimmed** (“  Enter sends …” keeps its
  indentation as part of the text), so the loader only strips a trailing `\r`.
  `python tools/gen_i18n.py --check` re-parses the generated tables with exactly the C rules and reports keys that do
  not survive (“读不回来”) — that is how four shortcut lines silently fell back to English inside a Chinese About
  dialog.
- **Adding a language**: add a row to `s_langs` in `src/i18n.c` (code, native name, English name) + a column in
  `gen_i18n.py` + a `LANG_XXX` branch in `i18n_system_lang()` → run `gen_i18n.py`.

<a id="sessions"></a>

## Sessions and processes: a turn the user is running must not be interrupted

The rule (asked for by the user): **only the Stop button interrupts**. Clicking another session, or submitting while
a turn runs, must not break the current turn.

pi's RPC is “one process = one session”: `switch_session` internally does `teardownCurrent()` → `session.abort()`,
so sending `switch_session` while something runs **is an interruption**. Therefore `src/app.c` keeps
**one pi process per session** (`static worker_t s_wk[WORKER_MAX]`, 10 slots):

- `open_session()` has three paths:
  - the target session **already has a process** (running or idle) → `worker_promote()` re-adopts it: the transcript
    is rebuilt from its history, and if it is still running you keep watching live output (no restart, no interrupt).
  - the foreground process is **idle** and in the same project → reuse it and send `switch_session` (nothing is running,
    nothing can be broken).
  - the foreground process is **running** → `worker_demote()` moves it to the background where it keeps running, and a
    new process is started as `pi --mode rpc --session "<session file>"` bound to the target session (same across
    projects: `--session` plus cwd starts a new process instead of touching the old one).
- Submitting while a turn runs sends a **`follow_up`** (not `prompt`); pi automatically starts that turn after the
  current one. The UI shows “queued: starts automatically when this turn ends”. `streamingBehavior:"steer"` is not used
  (that is redirect/interrupt).
- Background processes must also be pumped (`pump_bg_processes()`, 60 ms per pump), otherwise their stdout fills the
  pipe and all events stall; background records only update their own `streaming` state and sidebar marker and
  **never touch the foreground transcript** (`on_record_bg()`).
- Extension dialogs from a background session are prefixed “(background session xxx)” and the answer must go back to
  **the process that asked** (`s_ui_pi`), otherwise that turn waits forever.
- The “+” on a sidebar project row → `new_chat_in_folder()`, three paths (again never interrupting a running turn):
  current project and process alive → send `new_session` on it; this folder already has a live (background) process →
  `worker_promote()` it and then `new_session`; otherwise `start_process(dir)` (no `--session`; pi creates the session
  file, foreground is as before). The collapse marker is now ▸/▾ and “+” only means “new session”.
  **Child buttons inside a row must return `RET_STOP`**: otherwise `list_item` re-fires its own EVT_CLICK and the
  project gets collapsed as a side effect (`widget_on_pointer_up_impl` only skips after_children when the child
  returned RET_STOP).
- Sidebar: sessions running in the background show “(running)”, the footer shows “N background sessions running”;
  when one settles a toast appears (“background session finished: title”) — `agent_settled` fires only on the
  streaming→idle transition.
- All 4 slots busy: `worker_slot()` first reclaims an **idle** background process (never one that is running); if none
  can be reclaimed it reports “stop one first”.
- **`worker_fg_sync()` before demoting to background**: otherwise its session file is still empty, and clicking that
  session later does not recognise this process, so a second process is started bound to the **same session file**
  (two pi writing one session — this actually happened).
- Newly created session files land on disk later than `get_state`; `catalog_ensure_session()` in the pump
  (self-throttled 1 s/3 s) rescans, so the row becomes clickable once it has content; after the first message lands it
  rescans again so the title appears.
- Path comparisons always go through `sessions_path_same()`: pi reports forward slashes, the disk scan yields
  backslashes, the command line yet another form — `tk_str_eq` splits one project into two groups (two identically
  named projects in the sidebar, one of them forever “(no sessions)”).
- Each project's session list keeps the latest 40 items sorted by **mtime descending**. Previously it truncated while
  scanning (file names start with the timestamp, so directory order = oldest first), which kept the **oldest 40** and
  brand-new sessions never appeared in the sidebar.
- One background session = one separate `pi` process (Node), with its own memory; on our side it is a few extra pipes
  and state records.
- Dev hooks: `PIGUI_SEND2="..." PIGUI_SEND2_MS=ms` (submit a second prompt while one runs, to test queueing),
  `PIGUI_CLICK_TEXT=substr PIGUI_CLICK2_MS=ms` (click a sidebar row by title, to verify “clicking back into a running
  session re-adopts its own process”), `PIGUI_CLICK_PLUS=0,1,0` (click the “+” of a project row after
  `PIGUI_CLICK_PLUS_MS` (default 2.5 s) to verify “new session inside this folder” without collapsing; it dispatches
  POINTER_DOWN/UP from the window so the real hit test runs, unlike `PIGUI_CLICK`'s direct `widget_dispatch`),
  `PIGUI_CLICK_MANY=3,5,7` (click rows every 4 s to stress the process pool), `PIGUI_ROWS=1` (log sidebar row index /
  session counts / running markers **and each row's rendered time text**), `PIGUI_POS=1` (log the whole widget tree's
  name/type/**centre coordinates**, which `tools/typeit.exe --clickwin` clicks directly),
  `PIGUI_PICK=1` (press the 📂 button every few seconds, specifically to look at the native folder dialog; a native
  modal blocks the main loop, so it can only be closed from outside).

<a id="history-sessions"></a>

## Opening historical sessions

- Clicking a sidebar row → `open_session()`: first look for an existing process (previous section), only then start a
  process / change cwd.
- **Important: after switching sessions you must re-fetch history with `get_messages`** (otherwise the UI looks like
  the click did nothing); after starting pi, `get_messages` is also called once to restore the previous session.
- After `chat_rebuild()` we scroll to the newest item so a stale `yoffset` does not push the list into blank space.
- **History pagination**: all messages from `get_messages` stay in `a.msgs_json`, but only the latest **120**
  (`MAX_LOAD_ITEMS`) are rendered; a “N earlier messages above” hint sits at the top and **scrolling up to the top
  loads the next page** (`load_earlier()`), compensating `yoffset` by the added height so the reading position does not
  jump.
- The sidebar **auto-scrolls the current session row into view** (comparing `yoffset` in `refresh_sidebar_now()`), so
  the highlighted row is never off-screen in long lists.
- Dev hooks: `PIGUI_CLICK=1` opens sidebar row N after 2.5 s (tests this chain); `PIGUI_TOP=1` scrolls the chat to the
  top after 5 s (tests auto-loading earlier pages).

<a id="delete-sessions"></a>

## Deleting / stopping sessions: reversible by default, one confirmation at most

Two different verbs, deliberately separate: **delete** (the session file goes to a trash folder) and
**stop pi** (the process is closed, the session file is untouched). A status word and a dot tell you which is which
before you click anything.

Three states per session (`session_state()` in `src/app.c`) — palette B, "device indicator" semantics:

| state | dot | word | meaning |
|---|---|---|---|
| running | green `#5FB27A`, filled | `running` (persistent in the time column) | this turn is really streaming right now |
| opened | yellow `#D9A05B`, filled | on hover | pi process alive, idle |
| not open | grey `#6E6E6E`, **hollow** | on hover | no process |

Colour is never the only channel: filled vs hollow plus the word stay readable for colour-blind users (red is kept
for destructive actions only, so "not open" is never red). `session_state()` checks the **foreground** `a.pi` first —
the currently open session is not in the background worker array, and reading it as "not open" was a real bug
(the row showed a hollow dot and the menu had no "Stop pi").

Deletion rules:

- One session, not running → **no confirmation dialog**. It moves to
  `%LOCALAPPDATA%\piGui\trash\<YYYYMMDD-HHMMSS>\<project>\<file>` and an undo bar floats above the composer for
  10 s (hover pauses the countdown). Same for an opened-but-idle session.
- A batch, or anything that is running → M02 confirmation with `Cancel` / `Stop only` / `Move to trash`.
  **Enter does not delete there** (you have to Tab to the red button).
- Stopping a **running** session asks once (M03, `Enter` = stop, because nothing is destroyed); stopping an
  **opened** session happens immediately. Stop never deletes a file and never shows the undo bar.
- One action confirms once: picking "Stop only" inside M02 does not open M03 afterwards.
- Undo: the bar, `Ctrl+Z`, or right-click → `Undo last delete (N)`. Only the latest batch is restorable
  (`undo_clear()` at the start of every delete), and restoring never overwrites a same-named file.
- Real deletion only with `PIGUI_PURGE=1`. Nothing is ever overwritten in either direction.

Selection and keyboard (sidebar, ignored while typing in the composer): `Ctrl+A` all, `Esc` leave selection mode,
`Del` delete, `↑`/`↓` move row focus, `Ctrl+click` toggle, `Shift+click` range. Checking rows is mouse-only on
purpose: `Space` used to toggle the focused row and thereby switch the whole sidebar into multi-select mode, which
was an easy mis-press with no obvious way out.
The checkbox is a real widget with its own `EVT_CLICK` — coordinate-based hit testing on the row was unreliable
(AWTK does not give a row-relative pointer x) and turned ordinary title clicks into toggles.
Because the SDL main loop does not fill modifier flags on pointer events, `s_mod_ctrl`/`s_mod_shift` are mirrored
from key events (`EVT_KEY_DOWN_BEFORE_CHILDREN` / `EVT_KEY_UP_BEFORE_CHILDREN`).

The right-click menu (`res/assets/default/raw/ui/dlg_menu.xml`) is a real context menu, not a dialog: no filter box,
flat full-width rows, hairline separators, right-aligned shortcut hints, a muted-red destructive row, and disabled
rows that stay visible and explain themselves when clicked. It is styled from the **Linear.app** design system
(`design-md` skill); the token table lives in [phase6-visual.md](ixd/phase6-visual.md) §6.9 and [page-M01.md](ixd/phase4-page-specs/page-M01.md) §11.
Keyboard: `Esc` closes, `↑`/`↓` skip disabled rows, `Enter`/`Space` choose.

`catalog_scan()` rebuilds the whole table on entry (remembering manually added projects). It used to *append*, so
every delete/stop/undo — which all trigger a rescan — duplicated every sidebar row (3 sessions reported as 5);
this is what made the list grow after a delete.

Right-clicking used to make the row's highlight disappear. Opening a popup makes AWTK send `EVT_POINTER_LEAVE` to
whatever the pointer was over (`window_manager_default.c` does it whenever the pointer is not inside the new window,
and the menu opens at cursor+6 so the cursor is never "inside"), and with the pointer not moving no
`EVT_POINTER_ENTER` ever follows. `hover_reapply()` re-runs AWTK's own "pointer entered the window" path
(`input_device_status_on_pointer_enter`) when the menu opens and when it closes; it first nudges
`ids->last_x/last_y`, because that path silently drops a MOVE whose coordinates did not change — and the whole
point is that the pointer did not move. Dispatching `EVT_POINTER_ENTER` on the row by hand does *not* work: AWTK's
hover chain (`widget->target`) stays empty, so the next real move never sends the matching LEAVE and two rows end
up lit at once.

Tests: `tools/test_del_v2.sh` (direct delete, undo bar, `Ctrl+Z`, running-stop confirms, idle-stop does not),
`tools/test_del_session.sh` (menu delete + menu undo, batch delete, project-row menu, undo bar),
`tools/test_dlg_fit.sh` (About / context menu / M02 all fit under German + scaling),
`tools/test_hover.sh` (right-clicking must not kill the row's hover state). All real mouse and real keys
through `tools/typeit.exe`.

<a id="emoji-status"></a>

## Where emoji stand today

- **They render** (monochrome outlines): the chain includes `piEmoji` (`C:/Windows/Fonts/seguiemj.ttf` here), rasterised
  by FreeType and shaped by HarfBuzz, surrogate pairs correctly producing one code point:
  `U+D83D 21x21 adv=26 有位图` (the `😀👍🔥` in user messages in screenshots).
- **Colour is done** — see “Fonts / colour emoji” above: Twemoji COLRv0+CPAL composited into RGBA glyphs, on both the
  GPU and software paths. What is still not supported: COLRv1 (system `seguiemj.ttf` on Win11 26300 uses an early draft
  no public parser can read, and FreeType has no final COLRv1 paint API).

<a id="markdown"></a>

## Markdown rendering (md4c)

AWTK has no markdown parser (`rich_text` is inline rich text, not block-level parsing). We use **md4c** (submodule
`third_party/md4c`, MIT, CommonMark + GFM, zero dependencies, one translation unit `md4c.c`). The event stream maps
nicely onto “one block, one label” (`chat_render_markdown()` in `src/chat.c`):

| Syntax | Rendering |
| --- | --- |
| Paragraph | `t_md`; soft line breaks inside a paragraph are **kept** (line breaks are meaningful in chat; no CommonMark soft-break joining) |
| Headings H1–H6 | `t_head` (H1–H3 larger), by `level` |
| Bullet/ordered lists | `• ` / `1. ` prefixes, indented per nesting depth (14 px per level × scale) |
| Task list `- [x]` | `☑ ` / `☐ ` (colour emoji font draws the boxes) |
| Blockquote | `t_dim` (one step darker) + left indent |
| Table | monospace + background block; grid drawn for the whole table (top/bottom rules + per-row separator + `│` columns), column widths aligned by **measured pixel width** (below) |
| Fenced code / HTML blocks | `t_code` + `code_well` background block |
| Horizontal rule | one line of `─` (`t_dim`) |
| Inline `**bold**` `` `code` `` `~~strike~~` `[text](url)` | **real styling**: a line is split into several labels by style (`t_md_bold` / `t_md_code` / `t_md_link` / `t_md_em` / `t_md_strike`, with `t_dim_*` variants inside quotes), laid out by measured pixel width |

Details:

- **Table column widths from measured pixels**: CJK in cells often comes from another face whose advance is not
  exactly 2× a monospace Latin character, so estimating by “character cells” misaligns whole columns. Each cell is
  measured with `label_resize_to_content` using the same style and the same fallback chain, then padded by pixel
  difference; if the total exceeds the available width it falls back to “no padding, only `│` separators” and lets it
  wrap naturally.
- Only **settled** assistant messages are rendered as markdown; **during streaming the whole block stays plain text**,
  to avoid re-parsing and re-laying-out on every chunk.
- Table cell budget: 12 columns × 16 rows; beyond that no padding (no virtual scrolling for giant tables). Inside cells
  only the markup is removed (`**bold**` shows as “bold”): column alignment relies on padding, and styling would break
  the measured widths.
- **How inline styling is laid out**: one AWTK label = one style, and `rich_text` cannot report its height before
  painting, so there is a small layouter (`md_emit_inline()`): md4c span enter/exit tracks the current style → text is
  split into `md_run_t` runs → segmented into units (“CJK/fullwidth/emoji = one char per unit, Latin = one word per
  unit”) and measured with hidden labels → wrap when too wide (trailing spaces dropped) → each run placed as a label at
  an x offset, line height = tallest run. Paragraphs without spans still use the single-label path.
- **Real bold**: `src/fonts.c` adds `default_bold` / `mono_bold` fallback chains (members = real Bold faces + all members
  of the normal chain), used when the machine has `msyhbd.ttc` / `consolab.ttf`; if no Bold face exists the bold chain
  equals the normal chain and headings simply are not bold — no missing glyphs.
- Leading indentation inside code blocks is preserved (`code_text_keep_indent`); markdown indented lists do not eat code
  indentation.

<a id="text-selection"></a>

## Selecting and copying chat text (drag, double-click, `Ctrl+C`)

The chat area is a scroll view full of labels plus self-painted code views, so selection lives in `src/chat.c`
(the “文字选择” section). What works: drag across half a line, across wrapped lines, or across leaves
(paragraph → language tag → code block); double-click selects a word, triple-click the visual line; `Ctrl+C`,
right-click → `Copy selection` / `Copy message`, and a `Copy` button on every code block (label turns into
`Copied` for 1.2 s). A blank click or `Esc` clears the selection.

Implementation notes (each of these was a bug):

- **Events are grabbed on the window with `*_BEFORE_CHILDREN`** (`POINTER_DOWN/MOVE/UP`). Tool rows return
  `RET_STOP` from their own pointer handlers, so a handler on the scroll view itself would receive nothing.
- **The selection stores keys, not widget pointers**: key = `item_t::uid × 100000 + leaf index inside the row`
  (stored in the `pi_seq` widget property; `uid` is a process-wide counter in `src/model.c`, because `seq` restarts
  per session). Streaming re-renders rows every few frames, so widgets die constantly — keeping pointers meant the
  selection vanished a second after selecting (“selected a few characters, then nothing”), and would have dangled.
  `chat_layout()` re-checks that both anchor items still exist and drops the selection when a row was deleted or the
  session switched.
- **Offsets are per leaf type**: `code_view` uses byte offsets into `hl_doc_t::text`, labels use UTF-16 code-unit
  indices into `widget_t::text`. Converted to UTF-8 only when copying; cross-leaf pieces are joined with `\n`.
- **Order comes from the key**, not from walking the widget tree (`SEQ_ROW_STRIDE = 100000` > leaves per row).
- **The highlight is painted by the leaf itself** — labels in `EVT_BEFORE_PAINT` (under the glyphs), `code_view` in
  its own paint before the tokens — so no scroll-view coordinate translation is involved.
- **Hit testing must repeat AWTK's runtime font size**, not the style number: `leaf_font_px()` redoes
  `standard_font_size` + `font_scale` + metric conversion, and wrapped lines are recomputed with `line_parser`
  (`leaf_lines()`), otherwise the blue band drifts per line.
- **Temporary `glyphs_t` must outlive the measurement**: `leaf_lines()` hands them out, `leaf_lines_done()` frees
  them — freeing inside was a use-after-free, because `leaf_measure()` still needs them.
- **Double/triple-click counting is separate state** (`s_click`), keyed by leaf *key*: clearing the selection is
  routine (blank click, `Esc`, rebuild), and clearing it together with the click chain made the second click never
  count as two.
- `Ctrl+C` is only taken over when there is a chat selection **and** the composer is not focused. “Focused” is read
  from **the input method's target** (`input_method()->widget`), *not* `win->key_target`: clicking the composer only
  sets the IM target (key_target stays a plain `view`), so the old check turned `Ctrl+A` / `Ctrl+C` typed inside the
  composer into “select all sessions”.
- Right-click does **not** clear the selection: in this SDL/AWTK build right-click produces `EVT_CONTEXT_MENU` with
  no pointer-down sequence to hang a “clear” on.
- Regression: `tools/test_sel_copy.sh` (11 real-mouse cases: half-line copy, word copy, code-block button,
  right-click copy, blank click, `Esc`, cross-leaf, composer `Ctrl+C` untouched, `Space` must not enter multi-select,
  selection surviving 6 s of streaming, no crash). `PIGUI_SELDEBUG=1` logs each pointer-down, the leaf hit offsets
  and the click expansion ranges.

<a id="attachments"></a>

## Composer attachments (images / files): only paths go to pi

- **Always paths only**: an attachment (including an image) is appended to the message text as an absolute path
  (`附件（请用工具读这些文件）：\n- <path>`) and pi reads it with its own `read` tool — pi's `read` handles images
  (jpg/png/gif/webp/bmp) and returns them as attachments. Previously the client read image files and base64-embedded
  them in `prompt.images`: several MB in memory, capped at 5 MB, and non-image files could not be sent at all.
- Three entry points (`src/clip.c` + `src/app.c`):
  - The **Attach** button → native file dialog, multi-select (`GetOpenFileNameW`, `clip_pick`). AWTK's own
    `file_chooser` is unreliable under MinGW — do not use it.
  - **Drag files onto the window** (SDL `EVT_DROP_FILE`).
  - **Ctrl+V paste** (intercepted in `on_input_key`, only when the clipboard actually carries an attachment):
    - files copied in Explorer (`CF_HDROP`) → use the real paths;
    - in-memory images (screenshots: `CF_DIBV5` / `CF_DIB` / `CF_BITMAP`) → decode the DIB to RGBA8888 and save a temp
      PNG, attach the generated path;
    - plain text → not intercepted, the input field pastes it normally (Ctrl+V is not stolen).
- Temp images: directory `%TEMP%\piGui` (`PIGUI_PASTE_DIR` overrides), file name
  `paste-YYYYMMDD-HHMMSS-NN.png`; at startup `clip_clean_temp(7)` deletes `paste-*` older than 7 days.
- DIB decoding supports 1/4/8/16/24/32 bpp and `BI_BITFIELDS`; GDI 32-bit bitmaps have all-zero alpha (not truly
  transparent) — if every alpha byte is 0 it is forced opaque, otherwise screenshots come out blank. `CF_BITMAP`
  (HBITMAP) is converted with `GetDIBits` first.
- Limits: at most 8 attachments; the same file is not added twice; cleared automatically after sending; image size is
  no longer checked (the file is never read).
- Dev hooks: `PIGUI_PASTE=1` (simulates a paste attachment after 3 s), `PIGUI_ATTACH=<path>`,
  `PIGUI_KEY="ctrl+v,enter"` (synthetic keys into the window, see [Test helpers](BUILDING.md#test-helpers)).
  `tools/setclip.exe img [seconds] | files <sec> <file...> | text <sec> <text>` puts things on the clipboard.
