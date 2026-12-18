# 施工单：AWTK 回退到 `2ddaa82`（原生像素 + `font_scale`）并修复后端插件/渲染缺陷

> **背景与决策**：
> - `third_party/awtk` 的 `8199f8b` 将全库字号单位改成印刷 `pt`，不仅改动面过大（破坏 `style_vtable_t` ABI、与 AWTK 内置控件的像素假设冲突、影响嵌入式/桌面/iOS/Android 跨平台一致性），且与 `font_loader_ft` 的 `upem/(asc-desc)` 换算叠加后出现 `96/72 × 0.7577 ≈ 1` 的语义混淆。
> - 正确的多屏自适应方式是：**XML 保持 100% 基准逻辑像素（px）**，通过统一缩放倍率 `s_scale = (sys_dpi / 96.0f) * user_zoom` 同时驱动布局 `SC()` 与 AWTK 原生自带的 **`system_info_set_font_scale(system_info(), s_scale)`**。
> - 本施工单分两部分：**① `third_party/awtk` 回退至 `2ddaa82` 并打上最小必要补丁 + 修复审核查出的高危 Bug；② `piGui` 适配回 `font_scale`（保留 `f88f8be` 与 `ba734be` 的全部修复，切勿回退它们）**。

---

## 第一部分：`third_party/awtk` 改动

### 步骤 1：回退 `third_party/awtk` 到 `2ddaa82`

```bash
cd third_party/awtk
git reset --hard 2ddaa824db2ed20874d426170e78397b604dbd83
```

确认 `git log -1 --oneline` 为：
`2ddaa82 渲染后端插件化：核心 awtk.dll 不含渲染器，运行时挑 awtk_be_gl3.dll / awtk_be_soft.dll`

---

### 步骤 2：AWTK 原生 `font_scale` 最小增强（3 处，约 15 行，零 ABI 破坏）

1. **放宽 `font_scale` 上限** — `third_party/awtk/src/base/system_info.c:300`
   - 现状：`return_value_if_fail(info != NULL && font_scale >= 0.5f && font_scale <= 2, RET_BAD_PARAMS);`
   - 改为：`return_value_if_fail(info != NULL && font_scale >= 0.5f && font_scale <= 6.0f, RET_BAD_PARAMS);`
   - 原因：Windows 200% 系统 DPI 叠加 200% 用户缩放需要 `font_scale = 4.0f`。

2. **`canvas_set_font()` 四舍五入 + 防除零** — `third_party/awtk/src/base/canvas.c:281-315`
   - `canvas_standard_font_size_to_local_size()`：若 `vmetrics.units_per_em == 0`（点阵字体）直接 `return (float_t)font_size;`，防除零得 `Inf/NaN`。
   - `canvas_set_font()`：将 `size = system_info()->font_scale * ...;` 改为：
     ```c
     int32_t scaled = tk_roundi(system_info()->font_scale * (float_t)base_size);
     if (scaled < 1) scaled = 1;
     if (scaled > 0xFFFF) scaled = 0xFFFF;
     size = (font_size_t)scaled;
     ```
     避免截断误差（如 `14 * 1.2 = 16.8` 截成 `16`）和 `uint16_t` 溢出。

3. **`text_edit` 感知运行时 `font_scale` 变化** — `third_party/awtk/src/base/text_edit.c`
   - 在 `text_edit_t` 内部记录 `float_t font_scale;`，`text_edit_is_font_changed()` 中补一项 `impl->font_scale != system_info()->font_scale`，`text_edit_update_font_info()` 同步更新。避免 `Ctrl+=/-` 调 `font_scale` 后 `mledit` 缓存行高不刷新。

---

### 步骤 3：修复 `2ddaa82` 本身的高危 Bug（审核已核实）

#### 3.1 `third_party/awtk/src/base/awtk_backend.c`（4 个 Critical + 2 个 High）

1. **[Critical / UAF] `awtk_backend_gl_probe()`（行 187-213）**
   - `glGetString()` 返回的 `ver` / `rend` / `vend` 指针在 `wglDeleteContext(rc)` 和 `FreeLibrary(gl)` 之后被 `sscanf`/`snprintf` 解引用。
   - **修复**：在 `if (rc != NULL && p_current != NULL && p_current(dc, rc) && p_str != NULL)` 块内（上下文仍 current、DLL 未卸载前）就把 `ver`/`rend`/`vend` 解析到 `major`/`minor` 并 `snprintf` 到 `out`；同时分别判 `major != NULL` 和 `minor != NULL`（不必两个都非空才解析）。

2. **[Critical / 32位栈破坏] WGL/GDI/GL 函数指针缺 `WINAPI`（行 32-37）**
   - 6 个函数指针 typedef（`fn_choosePixelFormat_t` / `fn_setPixelFormat_t` / `fn_glGetString_t` / `fn_wglCreateContext_t` / `fn_wglMakeCurrent_t` / `fn_wglDeleteContext_t`）全部补上 `WINAPI`（仅 `#ifdef WIN32` 内）。

3. **[Critical / 栈溢出] `be_try()` `wcsncat` 传字节数而非元素数（行 255-260）**
   - `wpath` 为 `wchar_t[MAX_PATH * 2 + 2]`，第 259 行传 `sizeof(wpath)`（字节数 = 2 倍元素数）给 `wcsncat`，且第 258 行满长时越界 1 `wchar_t`。
   - **修复**：统一改用 `_snwprintf(wpath, ARRAY_SIZE(wpath), L"%ls\\%ls", dir, wname)` 并检查 `n <= 0 || (size_t)n >= ARRAY_SIZE(wpath)`；当 `wname` 本身已是绝对路径（如 `C:\...` 或 `\\...`）时不要再在前面拼 `dir\`。

4. **[Critical / `.bss` 1 字节越界写] `tk_strncpy` 传满长度（行 313）**
   - `tk_strncpy(s_backend_name, name_utf8_buf, sizeof(s_backend_name));` 会写 `s_backend_name[128] = '\0'` 越界覆盖 `s_error`。
   - **修复**：改为 `sizeof(s_backend_name) - 1`。

5. **[High / 中文路径损坏 & 截断] `getenv()` 喂给 `CP_UTF8` + 128 字节缓冲（行 25, 231, 339-344）**
   - Windows 上 `AWTK_BACKEND_DIR` 和 `AWTK_BACKEND` 改用 `GetEnvironmentVariableW()` 直接拿宽字符串，路径缓冲扩到 `MAX_PATH * 2`。
   - `be_own_dir()` 检查 `GetModuleFileNameW` 返回值 `len == 0 || len >= ARRAY_SIZE(buf)`。
   - `LoadLibraryA("opengl32.dll")` 改为 `LoadLibraryExW(L"opengl32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32)` 防劫持；相对路径不传 `LOAD_WITH_ALTERED_SEARCH_PATH`。

#### 3.2 `third_party/awtk/src/base/awtk_backend.h` & 后端实现

1. **ABI 指纹补全**（`awtk_backend.h:165-194`）：把 `sizeof(vgcanvas_t)`、`sizeof(vgcanvas_vtable_t)`、`sizeof(bitmap_t)` 和 `#ifdef AWTK_SDL3` 纳入 `awtk_backend_abi_fingerprint()`；非 Windows 下 `AWTK_BACKEND_ENTRY_DECLSPEC` 改为 `__attribute__((visibility("default")))`。
2. **GL3 后端修复**（`src/backend/awtk_backend_be_gl3.c`）：
   - `be_gl3_probe()` 要求 OpenGL **3.2+**（与 `be_gl3_pre_window()` 请求的 3.2 Core 对齐，避免 3.0/3.1 机器探过却建不出上下文）。
   - `be_gl3_setup_window()` 补回 `SDL_GL_SetSwapInterval(1)`（恢复 VSync）。
   - 去掉 `be_gl3_begin_frame()` 里的全局 `static bool_t inited`（改为按窗口/上下文初始化，或每次 `setup_window` 时清一次），避免多窗/重建窗口首帧不清屏。
3. **`native_window_sdl.c` 失败路径判空**（`src/native_window/native_window_sdl.c:717-796`）：
   - 检查 `sdl->window == NULL`、`be->setup_window() != RET_OK`、`lcd == NULL`；失败时释放已建资源并返回 `NULL`（不再仅靠 Debug 的 `assert` 或带着 `NULL` 继续跑）。

#### 3.3 CMake 构建修复

1. **软件渲染 32 位 BGRA 修复**（`cmake/awtk_compile_defs.cmake:122-129`）：
   - 在 `AWTK_BACKEND_PLUGINS` 和 `AWTK_SOFT_RENDER` 分支显式加上 `WITH_FB_BGRA8888=1`（目前只删了 `WITH_FB_BGR565`，`lcd_sdl2.c:78` 实际掉进了 16 位 BGR565）。
2. **`CMakeLists.txt` 健壮性**（`CMakeLists.txt:200-255`）：
   - `stdc++` 仅在 MinGW/Linux 下链接（`if(MINGW OR (UNIX AND NOT APPLE))`），不破坏 MSVC/macOS。
   - 把 `awtk_be_${_be}` 加到 `install(TARGETS ...)`。
   - 禁止 `AWTK_BACKEND_PLUGINS=ON` 与 `AWTK_BUILD_SHARED=OFF` 同时开启（`message(FATAL_ERROR ...)`）。

#### 3.4 彩色字模与 FreeType 加载器修复

1. **`third_party/awtk/src/lcd/lcd_mem.inc`（`lcd_mem_draw_glyph_rgba`，行 480-545）**：
   - 入口判空：`return_value_if_fail(glyph != NULL && glyph->data != NULL && src != NULL, RET_BAD_PARAMS);`
   - 还原预乘 alpha 时做 255 钳位，防 `s[k] > a` 溢出变黑点：
     ```c
     uint32_t r = ((uint32_t)s[0] * 255u + (a >> 1)) / a;
     uint32_t g = ((uint32_t)s[1] * 255u + (a >> 1)) / a;
     uint32_t b = ((uint32_t)s[2] * 255u + (a >> 1)) / a;
     c.rgba.r = (uint8_t)(r > 255u ? 255u : r);
     c.rgba.g = (uint8_t)(g > 255u ? 255u : g);
     c.rgba.b = (uint8_t)(b > 255u ? 255u : b);
     ```
2. **`third_party/awtk/src/vgcanvas/vgcanvas_nanovg_plus.inc`（`vgcanvas_nanovg_plus_paint_rgba_glyph` & 贴图缓存）**：
   - 在 `vgcanvas_nanovg_plus_paint_rgba_glyph()` 前后包 `nvgp_save(vg)` / `nvgp_restore(vg)`，防止覆盖当前文本填充画笔；`nvgp_image_pattern` 的 alpha 传入 `(uint8_t)(vgcanvas->global_alpha)` 而不是写死 `0xFF`。
   - `vgcanvas_nanovg_plus_rgba_glyph_texture()` 中把 `if (key == 0) key = 1;` 移到查表循环**之前**；在 `vgcanvas_nanovg_plus_destroy()` 时清理属于当前 `vg` 的缓存项并调 `nvgp_delete_image(vg, it->image)`，避免销毁后复用同地址命中脏纹理句柄。
3. **`font_loader_ft.c` & `font_loader_harfbuzz_freetype.c`**：
   - `font_ft_get_glyph` / `font_hb_ft_get_glyph` 入口先置 `g->data = NULL;`（防止加载失败返回未初始化的栈 `glyph_t`）。
   - `FT_LOAD_NO_BITMAP` 仅在 `!font->mono && FT_IS_SCALABLE(sf->face)` 时启用，不破坏纯点阵字体和单色模式。

---

## 第二部分：`piGui` 侧适配（只撤销 `0fbe6ca` 的 `pt` 接口调用，保留 `f88f8be` + `ba734be`）

> 注意：`src/util.c` 的 `os_window_dpi()` **保留**，用于算系统缩放比 `sys_scale = dpi / 96.0f`。

1. **`src/app.c`**：
   - 删掉 `font_set_dpi(...)` 和 `font_pointf_to_pixel(...)` 调用。
   - 在 `scale_compute()` / `scale_apply_now()` 中改为：
     ```c
     system_info_set_font_scale(system_info(), s_scale);
     ```
     （保留 `PIGUI_FONT_DPI` 环境变量覆盖以便测试，折算到 `s_scale` 或单独缩放即可；菜单字号 `MENU_FS` / `MENU_FS_HINT` / `RAIL_ICON_FONT` 恢复为 100% 基准像素值 `17` / `14` / `20`，菜单量宽按 `SC()` 计算）。
2. **`res/assets/default/raw/styles/default.xml`**：
   - 恢复 100%（96 DPI）基准逻辑像素字号（参照 `git show 0fbe6ca~1:res/assets/default/raw/styles/default.xml` 的 `font_size` 值，注意**保留 `f88f8be` 新增的 `chip` 居中、`plist` 和 `<dragger>` 滚动条滑块样式**！）。
3. **`src/fonts.c` & `src/chat.c`**：
   - 把 `font_get_vmetrics_px` / `font_get_glyph_px` / `font_init_glyphs_px` 改回 `font_get_vmetrics` / `font_get_glyph` / `font_init_glyphs`。
   - `src/chat.c` 若调用了 `canvas_set_fontf` / `widget_set_font_sizef` / `style_get_float`，改回 `canvas_set_font` / `style_get_int`。
4. **`src/style_scale.c` / `src/style_scale.h`**：
   - 保持现状只缩放 `line_gap`（不修改 `STYLE_ID_FONT_SIZE`，字号缩放全权由 `system_info()->font_scale` 处理）。
   - `PIGUI_SCALE_DEBUG` 日志改为打印 `base_px × font_scale -> actual_px`。
5. **`tools/test_font_pt.sh`**：
   - 更新断言逻辑为验证 `system_info()->font_scale`（100% / 150% / 200% 以及 `Ctrl+=/-` 下，实际渲染像素 = `基准像素 × s_scale`）。
6. **文档同步**（可选）：字号说明在 `docs/INTERNALS.md` / `docs/INTERNALS.zh-CN.md` 的「字号单位」，口径是基准逻辑像素 + `system_info()->font_scale` 单点缩放。

---

## 第三部分：编译与验收清单

1. **编译**：
   - 先重编 `third_party/awtk`（生成新的 `awtk.dll`、`awtk_be_gl3.dll`、`awtk_be_soft.dll`），确认无编译告警/报错。
   - 再重编 `piGui`（`build_ft/pigui.exe`）。
2. **双后端验证**：
   - 默认 GPU（`awtk_be_gl3.dll`）：文字清晰、彩色 emoji 正常且不污染后续文字颜色、VSync 正常。
   - 强制软件渲染（`AWTK_BACKEND=soft`）：确认帧缓冲是 32 位 BGRA8888（无 16 位色带）、彩色 emoji 正常无黑点。
3. **缩放与多屏验证**：
   - `PIGUI_SCALE=1.0` / `1.5` / `2.0` 下，字号与控件框比例完全一致；按 `Ctrl+=` / `Ctrl+-` 缩放时 `mledit` 输入框与聊天流同步缩放无错位。
4. **回归脚本**：
   - 运行 `tools/test_sel_align.sh`、`tools/test_del_session.sh`、`tools/test_del_v2.sh`、`tools/test_dlg_fit.sh`、`tools/test_hover.sh`、`tools/test_lang.sh`、`tools/test_new_folder.sh`、`tools/test_side_times.sh` 及更新后的字号缩放测试。
5. **提交**：
   - 先在 `third_party/awtk` 提交补丁，再在主仓库提交 submodule 指针与 `piGui` 适配改动。
