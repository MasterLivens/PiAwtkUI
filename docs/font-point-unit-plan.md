# 把字号单位改成 point（磅）：改动清单

> 这份是给**另一个会话**看的施工单。所有行号是写这份文档时（commit `8367948`）的实际行号，动手前先 `grep` 复核一遍。
> 目标一句话：**AWTK 里凡是名字里不带 `pixel` 的字号，单位都是 point（磅）；真正的像素换算只在底层做一次，递给 FreeType / HarfBuzz 的是整数像素。**

---

## 0. 约束（用户明确要求的，不许改）

1. **不许写死 96 DPI。** 本机是 96dpi，换台机器就不一样，DPI 必须从系统取（`GetDpiForWindow`）。代码里出现 `96` 只允许在两处：① 查不到 DPI 时的兜底；② 换算表（写 XML 时的一次性算术，写在注释/文档里，不进运行路径）。
2. **默认字号按“现在再放大 120%”换算成 point** → `TK_DEFAULT_FONT_SIZE 18 → 16`（算式见 §3）。
3. **用代价最小的改动**：`font_size_t` 保持 `uint16_t`，不做 float 化大手术。
4. **在应用层多加一个浮点字号 API**（`widget_set_font_sizef(w, 13.5f)` 这种），只要最后落到整数像素是对的就行 —— 关键是**小数要一路带到“point→pixel”那一步再取整**，不能先把 point 截成整数。
5. 改的是 awtk **fork**（`third_party/awtk`，remote `https://github.com/MasterLivens/awtk`，分支 master，已有我们自己的提交）。fork 提交并推送，父仓库 bump submodule 指针。**不发版**。

---

## 1. 口径先钉死

| 量 | 含义 | 谁负责 |
|---|---|---|
| `point` | 样式里、公开 API 里的字号数值。物理含义沿用 AWTK 现在的口径：**这个字体的 `ascent − descent` 框高等于 N 磅**（AWTK 为兼容 stb 就是这么算的，见 `src/font_loader/font_loader_harfbuzz_freetype.c:134-145`）。**不要改成 em 口径**，否则所有现存字号会莫名大 20~30%。要 em 口径就用现成开关 `font_manager_set_standard_font_size(TRUE)`（它是纯比例换算，point 语义下照样成立） | 样式 / 上层 API |
| `dpi` | 真·设备 DPI（本机 96）。默认 `TK_FONT_DEFAULT_DPI = 72`（＝`1pt == 1px`＝老行为），所以**不调 `font_set_dpi()` 的 AWTK 程序（demo、测试）行为一字不变** | `font_set_dpi()` |
| `pixel` | 设备像素。**只有名字里带 `pixel` 的 API 收/给像素**；`canvas->font_size`、`glyphs->font_size`、`lcd->font_size`、FreeType 那一侧全是像素 | 底层 |

换算（只在两个地方做）：

```c
px = round(point × dpi / 72)          /* 唯一的一处，在 base/font.c 的 wrapper 里 */
```

`dpi` 里可以打包用户放大倍数（见 §4.1），这样 XML 里的磅数是**固定值**，换屏幕 / `Ctrl+=` 只改一个 `dpi`。

---

## 2. AWTK fork 改动

### 2.1 `src/base/font.h` + `src/base/font.c` —— 单位与换算都放这儿

新增（`font.h` 声明 + `font.c` 实现）：

```c
#define TK_FONT_DEFAULT_DPI 72.0f   /* 不设置就是 1pt==1px，等于老行为 */

ret_t   font_set_dpi(float_t dpi);              /* 应用启动、换屏、Ctrl+= 时调 */
float_t font_get_dpi(void);
uint32_t font_point_to_pixel(font_size_t point);      /* 整数磅 → 像素 */
uint32_t font_pointf_to_pixel(float_t point);         /* 带小数的磅 → 像素（小数带到取整前）*/
font_size_t font_pixel_to_point(uint32_t pixel);      /* 反算，日志/调试用 */
```

```c
/* font.c 里 */
static float_t s_font_dpi = TK_FONT_DEFAULT_DPI;

ret_t font_set_dpi(float_t dpi) {
  return_value_if_fail(dpi >= 1 && dpi <= 1000, RET_BAD_PARAMS);
  s_font_dpi = dpi;
  return RET_OK;                       /* 字模缓存键是 (码点, 像素字号)，换 dpi 不会读到旧字模 */
}
float_t font_get_dpi(void) { return s_font_dpi; }

uint32_t font_pointf_to_pixel(float_t point) {
  return (uint32_t)tk_roundi(point * s_font_dpi / TK_FONT_DEFAULT_DPI);
}
uint32_t font_point_to_pixel(font_size_t point) { return font_pointf_to_pixel((float_t)point); }
font_size_t font_pixel_to_point(uint32_t pixel) {
  return (font_size_t)tk_roundi((float_t)pixel * TK_FONT_DEFAULT_DPI / s_font_dpi);
}
```

**把现有 5 个公开 API 拆成 point 版 + pixel 版**（`font.c:51/59/86/121/130`）：

```c
/* point 版：只换算，不干活 */
ret_t font_get_glyph(font_t* f, wchar_t chr, font_size_t point, glyph_t* g) {
  return font_get_glyph_px(f, chr, font_point_to_pixel(point), g);
}
/* pixel 版：原函数体整块搬过来，签名里的 font_size 改叫 pixel_size */
ret_t font_get_glyph_px(font_t* f, wchar_t chr, font_size_t pixel_size, glyph_t* g) {
  ...原 body（含 #ifdef WITH_GPU 那个 device_pixel_ratio 乘法，位置就在这儿）...
}
```

要拆的 5 组：`font_get_glyph` / `font_init_glyphs` / `font_create_glyphs` / `font_get_vmetrics` / `font_match`。
（AWTK 原来就在 `font_get_glyph`、`font_init_glyphs` 里有 `#ifdef WITH_GPU font_size *= device_pixel_ratio` —— 和我们要插的换算是同一个位置，路子一致。）

注意 `font.c:191 glyphs->font_size = font_size` 在 **pixel 版**里（保持像素），`glyphs_get_font_size()`（`font.c:344-352`）语义不变。

### 2.2 `src/base/canvas.c` —— 唯一入口

`canvas_set_font(canvas_t* c, const char* name, font_size_t size)`（`:300`）：参数从此是 **point**；`c->font_size` 字段从此是 **pixel**（在 `canvas.h:65-69` 的注释里写死这句话）。改成：

```c
ret_t canvas_set_font(canvas_t* c, const char* name, font_size_t point) {
  return canvas_set_fontf(c, name, (float_t)point);
}

ret_t canvas_set_fontf(canvas_t* c, const char* name, float_t point) {
  ...
  name = system_info_fix_font_name(name);
  if (font_manager_get_standard_font_size(c->font_manager) == TRUE) {
    point = canvas_standard_font_size_to_local_size(c, name, point);  /* 纯比例，point 语义下仍成立 */
  }
  pixel = font_pointf_to_pixel(point * system_info()->font_scale);     /* ← 唯一的 point→pixel */
  if (c->font_size != pixel || c->lcd->font_size != pixel) { c->font_size = pixel; c->last_text_length = 0; }
  ...
  lcd_set_font_size(c->lcd, pixel);                                    /* 像素 ✓ */
  c->font = font_manager_get_font(c->font_manager, c->font_name, pixel);/* 像素 ✓（位图字体按 size 找）*/
}
```

`canvas_standard_font_size_to_local_size()`（`:281`）里那句 `font_get_vmetrics(font, px)` 改成 `font_get_vmetrics_px(...)`，参数/返回都当 point 传（它是比例换算，跟单位无关）。

`canvas.c` 里这 10 处把 `c->font_size`（已是像素）喂给公开 API 的，全部换成 `_px` 版：
`:293 :363 :760 :761 :842 :2014 :2063 :2083 :2137 :2268`

### 2.3 4 个字体加载器 —— 只改一行，防**双重换算**

vtable 实现里收到的已经是像素，但它们内部调的是**公开** wrapper：

| 文件 | 行 | 改法 |
|---|---|---|
| `font_loader/font_loader_harfbuzz_freetype.c`（**我们在用的这个**：CMakeCache 里 `AWTK_FONT_LOADER=freetype` + `AWTK_TEXT_SHAPING=harfbuzz`，选路见 `font_loader_truetype.h`） | `:261` | `font_get_vmetrics(f, font_size)` → `font_get_vmetrics_px(f, font_size)` |
| `font_loader/font_loader_ft.c` | `:199` | 同上 |
| `font_loader/font_loader_stb.c` | `:203` | 同上 |
| `font_loader/font_loader_harfbuzz_stb.c` | `:256` | 同上 |

FreeType / HarfBuzz **本身一行不用改**，这就是要的效果：
- `FT_Set_Char_Size(face, 0, get_char_size(face, px), 0, 72)`（`hb_freetype:176/:370`、`ft:128/:250`）收到的是像素；
- HarfBuzz 的 `scale = font_size/(asc-desc)`（`hb_freetype:263`）也是像素 → kerning/偏移不会偏；
- 字模缓存键 `(码点, font_size)`（`:212/:240`）里的 size 是像素 → **换 DPI 不需要清缓存**。

### 2.4 其它把像素喂给公开 API 的地方 → `_px`

| 文件 | 行 | 说明 |
|---|---|---|
| `base/widget.c` | `5567 5661 5679` | 传的是 `c->font_size`（像素） |
| `base/text_edit.c` | `353` | `:343 font_size = c->font_size` 已是像素；旁边 `font_manager_get_font(fm, name, font_size)` 也要像素 ✓ 别动 |
| `ext_widgets/rich_text/rich_text.c` | `133` | `c->font_size` |
| `ext_widgets/rich_text/rich_text_render_node.c` | `259 274` | 同上 |
| `vgcanvas/vgcanvas_cairo.c` | `102 109 834` | `canvas->awtk_font_size` 是像素。**cairo 后端我们没编，但照样改，改完单独编一次确认不报错** |

**不用改**（传的就是样式里的 point）：`ext_widgets/keyboard/candidates.c:170-178`、`ext_widgets/text_selector/text_selector.c:142`、`base/widget.c:4174`（见下一条）。

### 2.5 浮点字号 API（最小代价）

三个小改动 + 一个新 API：

1. **让可变样式能存浮点**（现在会被截成整数）——`base/style_mutable.c:39-51`，在 `style_item_set_value` 里：
   ```c
   } else if (value->type == VALUE_TYPE_FLOAT || value->type == VALUE_TYPE_FLOAT32 ||
              value->type == VALUE_TYPE_DOUBLE) {
     value_deep_copy(v, value);      /* 字号要带小数，别在这截断 */
   } else {
     value_set_int(v, value_int(value));
   }
   ```
2. **`style_get_float`**：`base/style.c:64` 的 `style_get_int` 旁边加一份走 `value_float()` 的（`value_float` 对 int 类型也返回正确的浮点值，见 `tkc/value.c:314-345`，所以 int/float 存取都兼容）。
3. **读字号的地方优先读浮点**：`base/widget.c:4168-4186`（`widget_prepare_text_style_ex`）：
   ```c
   float_t pt = style_get_float(style, STYLE_ID_FONT_SIZE, (float_t)default_font_size);
   canvas_set_fontf(c, font_name, pt);
   ```
4. **新 API**（`base/widget.h` / `base/widget.c`，先 grep 确认没同名）：
   ```c
   /* 设字号，单位 point，可带小数。写进控件的可变样式，状态（over/focused）各自一份。 */
   ret_t widget_set_font_sizef(widget_t* widget, float_t point);
   ```
   实现就是 `widget_set_style(w, STYLE_ID_FONT_SIZE, value_set_float(&v, point))`（`widget_set_style` 会把样式换成可变副本，和现有 `widget_set_style_int` 一样）。

可选（想 XML 也写小数）：`base/style.c:244-246` 的数字分支加一句：
```c
if (tk_isdigit(*value)) {
  if (strchr(value, '.') != NULL) value_set_float(v, (float_t)tk_atof(value));  /* 13.5 这种 */
  else value_set_uint32(v, tk_atoi(value));
}
```
不做也行：XML 写整数磅，小数只从 API 来。

### 2.6 默认字号 + 文档 + 导出

- `src/base/types_def.h:295`：`#define TK_DEFAULT_FONT_SIZE 18` → **16**（见 §3）。
- `src/base/lcd.h:415-422`（`lcd_set_font_size`）注释写 **pixels**；`canvas.h:65-69`（`canvas->font_size`）注释写 **设备像素**。
- `src/base/font.h` 每个带字号的 API 注释加一行「单位：point」，`_px` 版加「单位：设备像素」。
- `src/dllexports.def`：加 `font_set_dpi` `font_get_dpi` `font_point_to_pixel` `font_pointf_to_pixel` `font_pixel_to_point` `font_get_*_px` `canvas_set_fontf` `style_get_float` `widget_set_font_sizef`。

---

## 3. 默认字号（120% 那条）怎么算的

```
现在 AWTK 默认 18（在 96dpi 机器上就是 18px 的框高）
再放大 120% → 18 × 1.2 = 21.6 px
换成磅（设计时这台机器 96dpi）→ 21.6 × 72 / 96 = 16.2 → 取 16
```

→ `TK_DEFAULT_FONT_SIZE 16`。校验：`16 × 96 / 72 = 21.3px` ✓ 就是要的“现在再放大 120%”。

> 注意：用户放大倍数是**运行时**打包进 `dpi` 的（§4.1）。本机 `%LOCALAPPDATA%\piGui\scale.txt` 现在是 **180**。如果 120% 是要“烤进字号”，那放大档位应回到 100%；如果 180% 是日常设置，就别烤（默认写 13 = 今天的 18px）。**动手前问一句**，两个数就一行常量差别，字号梯度表（§4.3）不受影响。

---

## 4. piGui 侧改动

### 4.1 DPI 从系统取（不许写死 96）

`src/util.c` 新增（紧挨 `os_window_dpi_scale()`（`:1198`）放）：

```c
/* 真 DPI（不是比例）。全项目要 DPI 一律调这个，别自己算 96×比例。 */
float os_window_dpi(void);
```
实现：优先 `GetDpiForWindow(my_hwnd())`（函数指针动态取，跟 `:1202` 一样），否则 `GetDeviceCaps(GetDC(NULL), LOGPIXELSX)`（跟 `:1239` 一样），都失败才 `96.0f` 兜底。非 Windows 桩：暂时 `96.0f`，注释标 TODO（真要跨平台就查 SDL 的 DPI）。

`src/app.c` 接线（`scale_compute()` `:5180`、`scale_init()` `:5188`、`scale_zoom()` `:5474`、`scale_reset()` `:5487`）：

```c
/* scale_compute() 末尾加 */
font_set_dpi(os_window_dpi() * s_user_zoom);
log_debug("piGui: 字号单位=point DPI=%.1f 用户放大=%.2f → 13pt=%upx\n",
          os_window_dpi(), s_user_zoom, (unsigned)font_point_to_pixel(13));
```
`s_scale`（= DPI 比例 × 用户倍数）**继续管几何** `SC()`，别动。
顺带支持一个调试环境变量 `PIGUI_FONT_DPI=144`（只覆盖 `os_window_dpi()` 的返回值，给测试用）。

### 4.2 `src/style_scale.c`：删掉字号那条链（这是本次的主要收益）

删：`SS_FS0`（`pigui_fs0`）相关的 `ss_apply(w, SS_FS0, STYLE_ID_FONT_SIZE)`（`:74`、`:87`）、dump 里的字号项（`:110`）。
留：`line_gap` 那条（`:75`、`:88`）—— 行距是像素，仍要 ×`s_scale`。
收益：不用再遍历控件树刷字号、不用 `EVT_WIDGET_UPDATE_STYLE` 补状态、后建的对话框/动态行自动跟。

### 4.3 `res/assets/default/raw/styles/default.xml`：54 处按表换算

全仓只有这一个文件有字号（`res/assets/default/raw/ui/*.xml` 里没有）。
换算基准 = 设计时这台 96dpi 机器：`pt = px × 72/96`（= ×0.75），取整后校验 `px = pt × 96/72`：

| 现在(px) | 新(point) | @96dpi 实际 px | 偏差 |
|---|---|---|---|
| 14 | 10 | 13.3 | −4.8% |
| 15 | 11 | 14.7 | −2.2% |
| 16 | 12 | 16.0 | 0 |
| 17 | 13 | 17.3 | +2.0% |
| 18 | 14 | 18.7 | +3.7% |
| 20 | 15 | 20.0 | 0 |

一次性 sed（跑完人工 diff 一遍，注释里写「单位：point」）：
```bash
cd res/assets/default/raw/styles
sed -i 's/font_size="14"/font_size="10"/g; s/font_size="15"/font_size="11"/g; s/font_size="16"/font_size="12"/g; s/font_size="17"/font_size="13"/g; s/font_size="18"/font_size="14"/g; s/font_size="20"/font_size="15"/g' default.xml
```

### 4.4 `src/app.c` 里的字号常量与“拿字号算几何”的地方

| 位置 | 现在 | 改成 |
|---|---|---|
| `:564` | `#define RAIL_ICON_FONT 20` | `15`（15pt = 20px @96dpi ✓）。想用更细的：`widget_set_font_sizef(w, 15.5f)`（`:580` 那句） |
| `:580` | `widget_set_style_int(w, "font_size", RAIL_ICON_FONT)` | 保持，或换 `widget_set_font_sizef` |
| `:3345-3346` | `MENU_FS 17` / `MENU_FS_HINT 14` | `13` / `10`（注释：单位 point） |
| `:3557-3558` | `per_col = SC((int32_t)(MENU_FS * 0.6f));` `per_hint = SC((int32_t)(MENU_FS_HINT * 0.62f));` | **去掉 `SC()`**：`per_col = (int32_t)(font_pointf_to_pixel(MENU_FS) * 0.6f);` 同理 hint。理由：`font_pointf_to_pixel()` 里已经含 DPI+用户放大 |

再 grep 一遍 `font_size` / `STYLE_ID_FONT_SIZE` / `MENU_FS` / `RAIL_ICON_FONT`，把其它“拿字号当像素做几何”的地方（行高、图标基线、气泡内边距）也换成 `font_point_to_pixel()`。

### 4.5 `src/fonts.c`：回退字体链是**自己实现的 vtable**，和加载器一样要小心

| 位置 | 问题 | 改法 |
|---|---|---|
| `:1147`（在 `fb_get_vmetrics`（`:1140`）里）`font_get_vmetrics(m, font_size)` | 它是 vtable 实现，收到的 size 是**像素**，调的却是公开 wrapper → 会二次换算 | `font_get_vmetrics_px(m, font_size)` |
| `:1182`（在 `fb_get_glyph`（`:1175`）里）`font_get_glyph(m, chr, font_size, g)` | 同上 | `font_get_glyph_px(...)` |
| `:1260`（在 `fb_init_glyphs`（`:1255`）里）`font_get_vmetrics(f, font_size)` | 同上（`f` 就是回退链自己，绕自己的 vtable） | `font_get_vmetrics_px(f, font_size)` |
| `:2156` 自检 `font_create_glyphs(&(fb->base), ..., 18, NULL)` | 这里是上层调用，18 现在是磅 | 改 `13` 或 `TK_DEFAULT_FONT_SIZE`（保持公开 API ✓ 不用 `_px`） |

（`fb_match`（`:1135`）不调 `font_match`，不用改。）

---

## 5. 陷阱清单（自检逐条过）

1. **双重换算** = 最容易的错。凡是“我手里这个数已经是像素”的地方（`canvas->font_size`、`glyphs->font_size`、加载器/回退链的 vtable 实现内部）必须走 `_px` 版。
2. `canvas->font_size`、`glyphs->font_size`、`lcd->font_size` 语义 = 像素（注释里写死）。
3. 样式每个状态（`normal/over/pressed/focused/checked…`）可以有各自的 `font_size` —— 读的时候是 `widget->astyle` 当前状态那份，`_px` 改动别把状态读错。
4. `font_manager_get_font(fm, name, size)` 要**像素**（位图字体按 size 取；见 `base/font_manager.c:182-199`）。
5. `font_match(font, name, size)` 也算公开 API → 参数当 point；bitmap 加载器里用它按 size 匹配，注意它拿到的换算值要和上面一致（都用 `_px` 或都用 point，别混）。
6. 换 DPI 后：字模缓存不用清（键含像素字号），但**已经画过的控件要重画**：piGui 现在 `scale_zoom()` 里已有 `relayout_window()` + `style_scale_apply_tree()` + invalidate，保留；确认 `canvas->last_text_length` 那个内部缓存在 DPI 变了之后会被 `canvas_set_font` 的 `c->font_size != pixel` 分支清掉（所以 `font_set_dpi()` 之后要重新走一次设字体，别只 invalidate）。
7. 别的地方出现 `96` 就 review：`util.c` 里 `os_dpi_scale()/os_window_dpi_scale()` 的 `/96.0f` 是把 DPI 变比例（AWTK/SDL 那边需要比例），那是合法的；新代码要 DPI 就调 `os_window_dpi()`。
8. `WITH_GPU` 那两处 `device_pixel_ratio` 乘法（`base/font.c:55/76` 附近）不动，但要确认我们的 build 没开 `WITH_GPU`（`build_be/CMakeCache.txt` 里查）。
9. `font_size_t` 是 `uint16_t` → 像素字号上限 65535，磅数上限约 `65535×72/dpi`，够用，但 `font_pointf_to_pixel` 返回值超过 65535 时要夹一下（防超大 zoom）。
10. 改完 fork 要**重编 awtk.dll** 才生效（`cmake --build third_party/awtk/build_be -j8`），piGui 的 `pigui_runtime` 目标会把 dll 拷到 `build_ft`。

---

## 6. 实施顺序

```bash
# 1) fork 改动（§2），提交到 submodule
cd third_party/awtk && git status --short          # 应是干净的 master
#   ...改文件...
cmake --build build_be -j8                          # 重编 awtk.dll + 后端 dll
git add -A && git commit -m "字号单位改成 point：DPI 由应用给，底层一次换算成像素（+ font_set_dpi/…_px/canvas_set_fontf/widget_set_font_sizef）"
git push origin master

# 2) piGui 接线 + XML 换算（§4）
cmake --build build_ft -j 8
python tools/gen_i18n.py --check                    # 没动文案，应该只报那两条信息性未用键

# 3) 回归
bash tools/test_dlg_fit.sh        # 德语 + 缩放下菜单/关于框/M02 都还在窗里（字号一变最容易破）
bash tools/test_del_v2.sh
bash tools/test_del_session.sh
bash tools/test_hover.sh
bash tools/test_side_times.sh
bash tools/test_lang.sh
bash tools/test_new_folder.sh

# 4) 截图核视觉（字号梯变了，至少核这 4 张）
bash tools/shot_langs.sh          # zh/en/de/ja/ko/fr/es/ru/vi 主界面 + 关于框
# 再手拍：右键菜单、M02 确认框、侧栏、聊天正文；Ctrl+= 三次看是否整体一致放大

# 5) 父仓库提交：bump submodule + 代码 + 本文件；不发版不打包
git add third_party/awtk src res docs && git commit -m "字号单位改成 point（磅）：DPI 从系统取，样式数值按 96dpi 换算"
git push origin master
```

---

## 7. 验收标准

1. `PIGUI_FONT_DPI=72` / `96` / `144` 三档跑，日志里 `13pt → 13 / 17 / 26 px`（`round(13*dpi/72)`）。
2. 本机（96dpi）不放大时，界面视觉和改前逐块对比只差 ≤5%（§4.3 的表）；`PIGUI_SCALE=1.8`（本机现在的设置）下和改前 `17px×1.8=30.6px` 对得上（`13pt × (96×1.8)/72 = 31.2px` ✓）。
3. 换 DPI 不用改任何 XML：把 `PIGUI_FONT_DPI=144` 截一张图，字和框同步变大、不出框、不省略号（`test_dlg_fit.sh` 那三条断言）。
4. 没有一处 C 代码/新代码把 96 当 DPI 用（grep `96` 人工过一遍）。
5. 浮点 API 有效：`widget_set_font_sizef(w, 13.5f)` 在 96dpi 下渲染成 18px（`round(13.5×96/72)=18`），日志能证明小数没在中间被截。

---

## 8. 明确不做

- 不把 `font_size_t` 改成 float（代价太大，约 200 处），1pt 粒度够用；要更细就走浮点 API。
- 不改成 em 口径（CSS 那种），保持 AWTK 的 `ascent−descent` 框高口径。
- 不动 `system_info()->font_scale`（AWTK 自带字号倍数，夹在 0.5~2，实测传 2.5 返回 RET_FAIL）——用户放大打包进 `font_set_dpi()`。
- 不动 FreeType / HarfBuzz 调用本身。
- 不发版、不打包、不打 tag。
