/**
 * \file coloremoji.c
 * \brief 彩色 emoji：COLRv0 图层轮廓 + CPAL 调色板 → 预乘 alpha 的 RGBA 位图字模。
 *
 * 流程（一个 emoji）：
 *   1. FT_Get_Char_Index 找到基字形（基字形只有宽度，负责 advance）
 *   2. FT_Get_Color_Glyph_Layer 逐个取图层：图层字形 + 调色板色号
 *   3. 每个图层字形用 FreeType 光栅成 8bit 覆盖图，按色号上色，按覆盖做
 *      “over”合成（累加的是预乘 alpha），得到一张 RGBA 位图
 *   4. 结果按 (码点, 字号) 缓存，字模格式 GLYPH_FMT_RGBA
 *
 * 注意：AWTK 自带的 FreeType 2.4.11 没有这些接口，所以这里编译时用的是
 * third_party/freetype（2.13.3），见 third_party/awtk-cmake-*.patch。
 */
#include "coloremoji.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_COLOR_H

#define CE_CACHE_MAX 700  /* 缓存多少个（码点,字号）组合 */
#define CE_MAX_LAYER 40   /* 单个 emoji 最多合成多少个图层 */
/* 合成位图边长上限，防病态字体。上限必须是 255：
 * glyph_t.pitch 是 uint8_t，宽度 ≥ 256 会截断回绕（257→1），缓冲区算小了必越界。 */
#define CE_MAX_SIDE 255

typedef struct _ce_layer {
  uint8_t* buf; /* 覆盖位图（8bit，256 级灰度） */
  int32_t pitch;
  int32_t w, h;
  int32_t left, top; /* 相对基线：left=左边距，top=基线以上多少像素 */
  FT_Color c;        /* 该图层的颜色 */
} ce_layer_t;

typedef struct _ce_item {
  uint32_t cp;
  int32_t size; /* 物理字号 */
  uint8_t* rgba;
  int32_t w, h;
  int32_t x, y; /* 和 AWTK 字模一致：y = -top */
  int32_t advance;
  uint32_t used;
} ce_item_t;

/* 只在这些 BMP 码点上抢过来画成彩色（Unicode 里 Emoji_Presentation=Yes 的 BMP 部分）。
 * 其余 BMP 符号（✓ ★ ─ ① ← ° © ® 等）留给正文字体画，保持界面一致。 */
static const uint32_t s_bmp[][2] = {
  {0x203C, 0x203C}, {0x2049, 0x2049}, {0x2122, 0x2122}, {0x2139, 0x2139}, {0x2194, 0x2199},
  {0x21A9, 0x21AA}, {0x231A, 0x231B}, {0x2328, 0x2328}, {0x23CF, 0x23CF}, {0x23E9, 0x23F3},
  {0x23F8, 0x23FA}, {0x24C2, 0x24C2}, {0x25AA, 0x25AB}, {0x25B6, 0x25B6}, {0x25C0, 0x25C0},
  {0x25FB, 0x25FE}, {0x2600, 0x2604}, {0x260E, 0x260E}, {0x2611, 0x2611}, {0x2614, 0x2615},
  {0x2618, 0x2618}, {0x261D, 0x261D}, {0x2620, 0x2620}, {0x2622, 0x2623}, {0x2626, 0x2626},
  {0x262A, 0x262A}, {0x262E, 0x262F}, {0x2638, 0x263A}, {0x2640, 0x2640}, {0x2642, 0x2642},
  {0x2648, 0x2653}, {0x265F, 0x2660}, {0x2663, 0x2663}, {0x2665, 0x2666}, {0x2668, 0x2668},
  {0x267B, 0x267B}, {0x267E, 0x267F}, {0x2692, 0x2697}, {0x2699, 0x2699}, {0x269B, 0x269C},
  {0x26A0, 0x26A1}, {0x26A7, 0x26A7}, {0x26AA, 0x26AB}, {0x26B0, 0x26B1}, {0x26BD, 0x26BE},
  {0x26C4, 0x26C5}, {0x26C8, 0x26C8}, {0x26CE, 0x26CF}, {0x26D1, 0x26D1}, {0x26D3, 0x26D4},
  {0x26E9, 0x26EA}, {0x26F0, 0x26F5}, {0x26F7, 0x26FA}, {0x26FD, 0x26FD}, {0x2702, 0x2702},
  {0x2705, 0x2705}, {0x2708, 0x270D}, {0x270F, 0x270F}, {0x2712, 0x2712}, {0x2714, 0x2714},
  {0x2716, 0x2716}, {0x271D, 0x271D}, {0x2721, 0x2721}, {0x2728, 0x2728}, {0x2733, 0x2734},
  {0x2744, 0x2744}, {0x2747, 0x2747}, {0x274C, 0x274C}, {0x274E, 0x274E}, {0x2753, 0x2755},
  {0x2757, 0x2757}, {0x2763, 0x2764}, {0x2795, 0x2797}, {0x27A1, 0x27A1}, {0x27B0, 0x27B0},
  {0x27BF, 0x27BF}, {0x2934, 0x2935}, {0x2B05, 0x2B07}, {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50},
  {0x2B55, 0x2B55},
};

static FT_Library s_lib = NULL;
static FT_Face s_face = NULL;
static char* s_data = NULL;
static uint32_t s_data_len = 0;
static FT_Color* s_pal = NULL;
static uint32_t s_pal_n = 0;
static font_cov_t* s_cov = NULL;
static bool_t s_ready = FALSE;
static bool_t s_tried = FALSE;
static ce_item_t s_items[CE_CACHE_MAX];
static int32_t s_n = 0;
static uint32_t s_tick = 0;
static char s_file[MAX_PATH + 1] = {0};
static font_t s_font;

bool_t ce_supported(void) {
  /* GPU（nanovg_plus 的 GLYPH_FMT_RGBA 贴图）和软件渲染（AGGE 的 NVG_TEXTURE_RGBA）
     两条路都能画彩色字模了，所以这里不再有编译期的差别。 */
  return TRUE;
}

bool_t ce_ready(void) {
  return s_ready;
}

font_t* ce_font(void) {
  return s_ready ? &s_font : NULL;
}

font_cov_t* ce_cov(void) {
  return s_cov;
}

const char* ce_file(void) {
  return s_file;
}

int32_t ce_cached(void) {
  return s_n;
}

bool_t ce_accept(uint32_t cp) {
  uint32_t i = 0;
  if (cp >= 0x11000) return TRUE; /* 全在 emoji 块里（含区码旗帜） */
  for (i = 0; i < (uint32_t)(sizeof(s_bmp) / sizeof(s_bmp[0])); i++) {
    if (cp < s_bmp[i][0]) continue;
    if (cp <= s_bmp[i][1]) return TRUE;
  }
  return FALSE;
}

/* 码点解码：Windows 上 wchar_t 为 16 位 UTF-16（emoji 是代理对），
 * Linux/macOS 上 wchar_t 为 32 位 UTF-32（不能强转 uint16_t，否则非 BMP emoji 高 16 位被截断） */
static uint32_t ce_next_cp(const wchar_t* str, uint32_t len, uint32_t i, uint32_t* used) {
  *used = 1;
#if defined(_WIN32)
  {
    uint32_t c = (uint32_t)(uint16_t)str[i];
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len) {
      uint32_t d = (uint32_t)(uint16_t)str[i + 1];
      if (d >= 0xDC00 && d <= 0xDFFF) {
        c = 0x10000 + (((c - 0xD800) << 10) | (d - 0xDC00));
        *used = 2;
      }
    }
    return c;
  }
#else
  (void)len;
  return (uint32_t)str[i];
#endif
}

static uint32_t ce_cp_count(const wchar_t* str, uint32_t len) {
  uint32_t i = 0;
  uint32_t n = 0;
  while (i < len) {
    uint32_t used = 1;
    ce_next_cp(str, len, i, &used);
    i += used;
    n++;
  }
  return n;
}

/* AWTK 把 font_size 当“ascent-descent 的像素高”，这里换算成同样的 EM 像素，
 * 保证 emoji 和旁边的文字一样大（算法跟 AWTK 的 freetype 加载器一致）。 */
static int32_t ce_em_pixels(int32_t font_size) {
  long fh = s_face != NULL ? (s_face->ascender - s_face->descender) : 0;
  if (s_face == NULL || s_face->units_per_EM <= 0 || fh <= 0) return font_size;
  return (int32_t)(((float_t)font_size * (float_t)s_face->units_per_EM) / (float_t)fh + 0.5f);
}

static void ce_layers_free(ce_layer_t* layers, int32_t n) {
  int32_t i = 0;
  for (i = 0; i < n; i++) TKMEM_FREE(layers[i].buf);
}

/* 渲染一个图层字形：8bit 覆盖图 + 相对基线的位置 */
static bool_t ce_layer_render(uint32_t gid, FT_Color color, ce_layer_t* out) {
  FT_GlyphSlot glyf = NULL;
  FT_Bitmap* bm = NULL;
  int32_t rows = 0, pitch = 0, size = 0;
  uint8_t* buf = NULL;

  if (FT_Load_Glyph(s_face, (FT_UInt)gid,
                    FT_LOAD_RENDER | FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT) !=
      0) {
    return FALSE;
  }
  glyf = s_face->glyph;
  bm = &(glyf->bitmap);
  if (bm->buffer == NULL || bm->rows <= 0 || bm->width <= 0) return FALSE;
  if (bm->pixel_mode != FT_PIXEL_MODE_GRAY || bm->num_grays != 256) return FALSE;

  rows = (int32_t)bm->rows;
  pitch = (int32_t)bm->pitch;
  if ((uint32_t)(pitch < 0 ? -pitch : pitch) * (uint32_t)rows > (uint32_t)CE_MAX_SIDE * (uint32_t)CE_MAX_SIDE) return FALSE;
  size = (pitch < 0 ? -pitch : pitch) * rows;
  buf = (uint8_t*)TKMEM_ALLOC((uint32_t)size);
  if (buf == NULL) return FALSE;
  if (pitch < 0) {
    /* 负 pitch：bm->buffer 指的是最低地址那一行（底行），行从高处往低排。
     * 以前 src += (rows-1)*pitch 把指针推到缓冲区头之前，逐行越界读堆。
     * 正确做法：从 bm->buffer 按 -pitch 逐行倒序拷贝。 */
    int32_t r = 0;
    int32_t stride = -pitch;
    for (r = 0; r < rows; r++) {
      memcpy(buf + (size_t)r * (size_t)stride,
             bm->buffer + (size_t)(rows - 1 - r) * (size_t)stride, (size_t)stride);
    }
    pitch = stride;
  } else {
    memcpy(buf, bm->buffer, (uint32_t)size);
  }

  out->buf = buf;
  out->pitch = pitch;
  out->w = (int32_t)bm->width;
  out->h = rows;
  out->left = (int32_t)glyf->bitmap_left;
  out->top = (int32_t)glyf->bitmap_top;
  out->c = color;
  return TRUE;
}

/* 颜色：CPAL 里是 8bit（blue/green/red/alpha）；色号 0xFFFF = 文字前景色 */
static FT_Color ce_color(uint32_t index) {
  FT_Color c;
  c.blue = 0xE6;
  c.green = 0xE6;
  c.red = 0xE6;
  c.alpha = 0xFF;
  if (index == 0xFFFF) return c; /* 深底 UI 的浅灰前景 */
  if (s_pal != NULL && index < s_pal_n) return s_pal[index];
  return c;
}

/* 合成一张 RGBA（预乘 alpha）。失败返回 NULL。 */
static uint8_t* ce_compose(uint32_t cp, int32_t* io_w, int32_t* io_h, int32_t* io_x, int32_t* io_y,
                           int32_t* io_advance) {
  ce_layer_t layers[CE_MAX_LAYER];
  int32_t nl = 0;
  int32_t i = 0;
  int32_t minx = 0x7FFFFFFF, maxx = -0x7FFFFFFF;
  int32_t maxup = -0x7FFFFFFF, minup = 0x7FFFFFFF;
  int32_t w = 0, h = 0;
  uint32_t gid = 0;
  FT_LayerIterator it;
  FT_UInt layer_gid = 0, color_idx = 0;
  uint8_t* rgba = NULL;

  gid = FT_Get_Char_Index(s_face, (FT_Long)cp);
  if (gid == 0) return NULL;

  /* advance 用基字形（COLR 的基字形一般只有宽度没有轮廓） */
  {
    int32_t adv = 0;
    if (FT_Load_Glyph(s_face, gid, FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP) == 0) {
      adv = (int32_t)(s_face->glyph->metrics.horiAdvance >> 6);
    }
    *io_advance = adv;
  }

  memset(&it, 0, sizeof(it));
  while (nl < CE_MAX_LAYER &&
         FT_Get_Color_Glyph_Layer(s_face, gid, &layer_gid, &color_idx, &it) != 0) {
    ce_layer_t one;
    memset(&one, 0, sizeof(one));
    if (ce_layer_render((uint32_t)layer_gid, ce_color((uint32_t)color_idx), &one)) {
      layers[nl++] = one;
    }
  }
  if (nl == 0) return NULL;

  for (i = 0; i < nl; i++) {
    if (layers[i].left < minx) minx = layers[i].left;
    if (layers[i].left + layers[i].w > maxx) maxx = layers[i].left + layers[i].w;
    if (layers[i].top > maxup) maxup = layers[i].top;
    if (layers[i].top - layers[i].h < minup) minup = layers[i].top - layers[i].h;
  }
  w = maxx - minx;
  h = maxup - minup;
  if (w <= 0 || h <= 0 || w > CE_MAX_SIDE || h > CE_MAX_SIDE) {
    ce_layers_free(layers, nl);
    return NULL;
  }

  rgba = (uint8_t*)TKMEM_CALLOC(1, (size_t)(w * h * 4));
  if (rgba == NULL) {
    ce_layers_free(layers, nl);
    return NULL;
  }

  /* 图层按 COLR 里的顺序叠（后面的盖前面的），累加预乘 alpha */
  for (i = 0; i < nl; i++) {
    int32_t r = 0;
    int32_t row0 = maxup - layers[i].top; /* 该图层第 0 行在合成图里的行号 */
    int32_t col0 = layers[i].left - minx;
    uint8_t cr = layers[i].c.red, cg = layers[i].c.green, cb = layers[i].c.blue;
    uint8_t ca = layers[i].c.alpha;
    for (r = 0; r < layers[i].h; r++) {
      int32_t y = row0 + r;
      int32_t c = 0;
      const uint8_t* src = layers[i].buf + (size_t)r * (size_t)layers[i].pitch;
      uint8_t* dst = rgba + (size_t)y * (size_t)w * 4 + (size_t)col0 * 4;
      if (y < 0 || y >= h) continue;
      for (c = 0; c < layers[i].w; c++) {
        uint32_t a = (uint32_t)src[c];
        uint32_t na = 0;
        uint8_t* p = dst + (size_t)c * 4;
        if (a == 0) continue;
        if (ca != 0xFF) a = (a * (uint32_t)ca) / 255u;
        na = a + ((uint32_t)p[3] * (255u - a)) / 255u;
        p[0] = (uint8_t)(((uint32_t)cr * a + (uint32_t)p[0] * (255u - a)) / 255u);
        p[1] = (uint8_t)(((uint32_t)cg * a + (uint32_t)p[1] * (255u - a)) / 255u);
        p[2] = (uint8_t)(((uint32_t)cb * a + (uint32_t)p[2] * (255u - a)) / 255u);
        p[3] = (uint8_t)na;
      }
    }
  }
  ce_layers_free(layers, nl);

  *io_w = w;
  *io_h = h;
  *io_x = minx;
  *io_y = -maxup; /* AWTK 字模：y = -基线以上高度 */
  return rgba;
}

/* 开发用：把合成的 RGBA 存成 BMP（PIGUI_CE_DUMP=<目录>），用来看合成对不对 */
static void ce_dump(const ce_item_t* it, uint32_t cp) {
  char path[MAX_PATH + 1] = {0};
  char* dir = env_get("PIGUI_CE_DUMP");
  FILE* fp = NULL;
  uint8_t* row = NULL;
  int32_t y = 0, x = 0;
  int32_t rowbytes = it->w * 3;
  int32_t stride = (rowbytes + 3) / 4 * 4;
  int32_t imgsize = stride * it->h;
  uint8_t hdr[14] = {'B', 'M', 0, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0};
  uint8_t info[40];
  if (dir == NULL || dir[0] == '\0' || it->rgba == NULL) {
    if (dir != NULL) TKMEM_FREE(dir); /* env_get 返新串：不开开关也要释放 */
    return;
  }
  tk_snprintf(path, sizeof(path), "%s/ce_dump_%04X_%d.bmp", dir, (unsigned)cp, (int)it->size);
  TKMEM_FREE(dir);
  row = (uint8_t*)TKMEM_ALLOC((uint32_t)stride);
  if (row == NULL) return;
  fp = fopen(path, "wb");
  if (fp == NULL) {
    TKMEM_FREE(row);
    return;
  }
  memset(info, 0, sizeof(info));
  info[0] = 40;
  /* BITMAPINFOHEADER 的宽高是 4 字节小端：以前只写了最低一字节，
   * 宽或高 >= 256 时导出来的 BMP 尺寸不对（打不开或显示成花图）。 */
  info[4] = (uint8_t)(it->w & 0xFF);
  info[5] = (uint8_t)((it->w >> 8) & 0xFF);
  info[6] = (uint8_t)((it->w >> 16) & 0xFF);
  info[7] = (uint8_t)((it->w >> 24) & 0xFF);
  info[8] = (uint8_t)(it->h & 0xFF);
  info[9] = (uint8_t)((it->h >> 8) & 0xFF);
  info[10] = (uint8_t)((it->h >> 16) & 0xFF);
  info[11] = (uint8_t)((it->h >> 24) & 0xFF);
  info[12] = 1; /* planes */
  info[14] = 24; /* bpp */
  {
    uint32_t fsz = (uint32_t)(14 + 40 + imgsize);
    uint32_t off = 54;
    hdr[2] = (uint8_t)fsz; hdr[3] = (uint8_t)(fsz >> 8);
    hdr[4] = (uint8_t)(fsz >> 16); hdr[5] = (uint8_t)(fsz >> 24);
    hdr[10] = (uint8_t)off; hdr[11] = (uint8_t)(off >> 8);
  }
  fwrite(hdr, 1, 14, fp);
  fwrite(info, 1, 40, fp);
  for (y = it->h - 1; y >= 0; y--) { /* BMP 行从下往上 */
    const uint8_t* src = it->rgba + (size_t)y * (size_t)it->w * 4;
    memset(row, 0, (uint32_t)stride);
    for (x = 0; x < it->w; x++) {
      /* 预乘 alpha，叠到黑底上看 */
      row[x * 3 + 0] = src[x * 4 + 2];
      row[x * 3 + 1] = src[x * 4 + 1];
      row[x * 3 + 2] = src[x * 4 + 0];
    }
    fwrite(row, 1, (size_t)stride, fp);
  }
  fclose(fp);
  TKMEM_FREE(row);
  log_debug("piGui: 存了合成位图 %s\n", path);
}

static ce_item_t* ce_find_or_build(uint32_t cp, int32_t font_size) {
  int32_t i = 0;
  ce_item_t* slot = NULL;
  for (i = 0; i < s_n; i++) {
    if (s_items[i].cp == cp && s_items[i].size == font_size) {
      s_items[i].used = ++s_tick;
      return s_items[i].rgba != NULL ? &(s_items[i]) : NULL;
    }
  }
  if (s_n >= CE_CACHE_MAX) { /* 满了就淘汰最久没用的那个 */
    uint32_t best = 0xFFFFFFFFu;
    for (i = 0; i < s_n; i++) {
      if (s_items[i].used < best) {
        best = s_items[i].used;
        slot = &(s_items[i]);
      }
    }
    if (slot == NULL) return NULL;
    TKMEM_FREE(slot->rgba);
    memset(slot, 0, sizeof(ce_item_t));
  } else {
    slot = &(s_items[s_n++]);
    memset(slot, 0, sizeof(ce_item_t));
  }
  slot->cp = cp;
  slot->size = font_size;
  FT_Set_Char_Size(s_face, 0, (FT_F26Dot6)ce_em_pixels(font_size) * 64, 72, 72);
  slot->rgba = ce_compose(cp, &(slot->w), &(slot->h), &(slot->x), &(slot->y), &(slot->advance));
  slot->used = ++s_tick;
  ce_dump(slot, cp);
  log_debug("piGui: 彩色 emoji U+%04X 字号%d → %dx%d adv=%d x=%d y=%d\n", (unsigned)cp,
            (int)font_size, slot->w, slot->h, slot->advance, slot->x, slot->y);
  return slot->rgba != NULL ? slot : NULL;
}

static void ce_fill_glyph(glyph_t* g, ce_item_t* it, uint32_t cp, wchar_t first_unit,
                          uint16_t str_count, uint32_t gid) {
  memset(g, 0, sizeof(glyph_t));
  g->glyph_index = gid;
  g->chr = first_unit;
  if (it != NULL) {
    g->w = (uint16_t)it->w;
    g->h = (uint16_t)it->h;
    g->pitch = (uint8_t)it->w; /* RGBA：pitch 按像素算，字节数 = pitch*h*4 */
    g->x = (int16_t)it->x;
    g->y = (int16_t)it->y;
    g->advance = (int16_t)it->advance;
    g->data = it->rgba;
  } else {
    g->data = NULL;
    g->w = g->h = 0;
    g->pitch = 0;
  }
  g->format = GLYPH_FMT_RGBA;
  g->str_count = str_count;
  g->glyph_count = 1;
  g->bidi_type = FONT_BIDI_TYPE_LTR;
  (void)cp;
}

static font_vmetrics_t ce_get_vmetrics(font_t* f, font_size_t font_size) {
  font_vmetrics_t v;
  int32_t height = 0;
  (void)f;
  memset(&v, 0, sizeof(v));
  v.ascent = (int16_t)font_size;
  if (s_face == NULL) return v;
  FT_Set_Char_Size(s_face, 0, (FT_F26Dot6)ce_em_pixels((int32_t)font_size) * 64, 72, 72);
  height = FT_MulFix(s_face->height, s_face->size->metrics.y_scale);
  v.ascent = (int16_t)(FT_MulFix(s_face->ascender, s_face->size->metrics.y_scale) >> 6);
  v.descent = (int16_t)(FT_MulFix(s_face->descender, s_face->size->metrics.y_scale) >> 6);
  /* height 是 26.6 定点数，ascent/descent 已经 >>6 化成像素：以前直接相减再 >>6，
   * line_gap 会虚高一大截。先各自化到像素再相减。 */
  v.line_gap = (int16_t)((height >> 6) - (v.ascent - v.descent));
  v.font_ascender = (int16_t)s_face->ascender;
  v.font_descender = (int16_t)s_face->descender;
  v.units_per_em = (uint16_t)s_face->units_per_EM;
  return v;
}

static bool_t ce_match(font_t* f, const char* name, font_size_t font_size) {
  (void)font_size;
  return (f != NULL && name != NULL && strcmp(name, f->name) == 0);
}

static ret_t ce_get_glyph(font_t* f, wchar_t chr, font_size_t font_size, glyph_t* g) {
  ce_item_t* it = NULL;
  uint32_t cp = (sizeof(wchar_t) <= 2) ? (uint32_t)(uint16_t)chr : (uint32_t)chr;
  return_value_if_fail(f != NULL && g != NULL, RET_BAD_PARAMS);
  it = ce_find_or_build(cp, (int32_t)font_size);
  if (it == NULL) return RET_NOT_FOUND;
  ce_fill_glyph(g, it, cp, chr, 1, FT_Get_Char_Index(s_face, (FT_Long)cp));
  return RET_OK;
}

/* glyphs_t 的 destroy_glyph：释放字模自己拷的那份位图（见 ce_init_glyphs） */
static ret_t ce_destroy_glyph(void* g) {
  glyph_t* gg = (glyph_t*)g;
  if (gg != NULL && gg->data != NULL) {
    void* p = (void*)gg->data;
    TKMEM_FREE(p);
    gg->data = NULL;
  }
  return RET_OK;
}

static ret_t ce_init_glyphs(font_t* f, glyphs_t* glyphs, const wchar_t* str, uint32_t len,
                            font_size_t font_size, font_raster_params_t* params) {
  font_vmetrics_t vm = ce_get_vmetrics(f, font_size);
  uint32_t ncp = 0;
  uint32_t i = 0;
  uint32_t gi = 0;

  return_value_if_fail(f != NULL && glyphs != NULL && str != NULL && len > 0, RET_BAD_PARAMS);
  (void)params;
  ncp = ce_cp_count(str, len);
  if (ncp == 0) return RET_FAIL;
  if (glyphs_init(glyphs, (wchar_t*)str, ncp, len, TRUE, font_size, &vm) != RET_OK) return RET_FAIL;
  glyphs->font = f;
  /* 位图不能直接借缓存的 it->rgba：缓达到 CE_CACHE_MAX 后 LRU 淘汰会 TKMEM_FREE 掉它，
   * 正在排版/渲染里的 glyph_t 就指向已释放内存（UAF）。这里给每个字模拷一份，
   * 配套 destroy_glyph 释放。 */
  glyphs->destroy_glyph = ce_destroy_glyph;

  i = 0;
  while (i < len && gi < ncp) {
    uint32_t used = 1;
    uint32_t cp = ce_next_cp(str, len, i, &used);
    ce_item_t* it = ce_find_or_build(cp, (int32_t)font_size);
    glyph_t* g = glyphs->glyphs + gi;
    uint32_t q = 0;
    ce_fill_glyph(g, it, cp, str[i], (uint16_t)used,
                  FT_Get_Char_Index(s_face, (FT_Long)cp));
    if (it != NULL && g->data != NULL) {
      size_t bytes = (size_t)it->w * (size_t)it->h * 4;
      uint8_t* own = (size_t)bytes > 0 ? (uint8_t*)TKMEM_ALLOC(bytes) : NULL;
      if (own != NULL) {
        memcpy(own, it->rgba, bytes);
        g->data = own;
      } else {
        /* 拷不成就不能再指向缓存：ce_fill_glyph 已经把 g->data 指到 it->rgba，
         * 现在挂的是 destroy_glyph，glyphs_deinit 会拿它去 TKMEM_FREE —— 直接释放活缓存（UAF/double-free）。 */
        g->data = NULL;
        g->w = 0;
        g->h = 0;
        g->pitch = 0;
      }
    }
    if (it == NULL) g->advance = (int16_t)(font_size / 2);
    if (glyphs->v2l_maps != NULL) glyphs->v2l_maps[gi] = (int32_t)i;
    if (glyphs->l2v_maps != NULL) {
      for (q = 0; q < used && (i + q) < len; q++) glyphs->l2v_maps[i + q] = (int32_t)gi;
    }
    gi++;
    i += used;
  }
  glyphs->length = gi;
  return gi > 0 ? RET_OK : RET_FAIL;
}

static ret_t ce_shrink_cache(font_t* f, uint32_t cache_nr) {
  (void)f;
  (void)cache_nr;
  return RET_OK;
}

static ret_t ce_destroy(font_t* f) {
  (void)f; /* 常驻，不销毁 */
  return RET_OK;
}

bool_t ce_init(const char* font_path) {
  int32_t len = 0;
  FT_Palette_Data pd;
  FT_LayerIterator it;
  FT_UInt gid = 0, layer_gid = 0, color_idx = 0;
  FT_UInt probe = 0;

  if (s_tried) return s_ready;
  s_tried = TRUE;
  if (font_path == NULL || font_path[0] == '\0') return FALSE;

  s_data = file_read_all(font_path, &len);
  if (s_data == NULL || len <= 0) {
    log_debug("piGui: 读不到彩色 emoji 字体 %s\n", font_path);
    return FALSE;
  }
  s_data_len = (uint32_t)len;

  if (FT_Init_FreeType(&s_lib) != 0) {
    log_warn("piGui: FreeType 初始化失败（彩色 emoji 关闭）\n");
    goto fail;
  }
  if (FT_New_Memory_Face(s_lib, (const FT_Byte*)s_data, (FT_Long)len, 0, &s_face) != 0) {
    log_warn("piGui: 打不开彩色 emoji 字体 %s\n", font_path);
    goto fail;
  }
  if (FT_Select_Charmap(s_face, FT_ENCODING_UNICODE) != 0) {
    log_warn("piGui: 彩色 emoji 字体没有 unicode cmap\n");
    goto fail;
  }
  if (FT_Palette_Data_Get(s_face, &pd) != 0 || pd.num_palette_entries == 0 ||
      FT_Palette_Select(s_face, 0, &s_pal) != 0 || s_pal == NULL) {
    log_warn("piGui: 彩色 emoji 字体没有 CPAL 调色板\n");
    goto fail;
  }
  s_pal_n = (uint32_t)pd.num_palette_entries;

  /* 确认它真是 COLRv0：随便找个 emoji 看有没有图层 */
  probe = FT_Get_Char_Index(s_face, 0x1F600);
  if (probe == 0) probe = FT_Get_Char_Index(s_face, 0x1F604);
  memset(&it, 0, sizeof(it));
  if (probe == 0 ||
      FT_Get_Color_Glyph_Layer(s_face, probe, &layer_gid, &color_idx, &it) == 0) {
    log_warn("piGui: %s 里没有 COLRv0 图层（彩色 emoji 关闭）\n", font_path);
    goto fail;
  }
  gid = probe;

  memset(&s_font, 0, sizeof(s_font));
  s_font.match = ce_match;
  s_font.get_glyph = ce_get_glyph;
  s_font.get_vmetrics = ce_get_vmetrics;
  s_font.init_glyphs = ce_init_glyphs;
  s_font.shrink_cache = ce_shrink_cache;
  s_font.destroy = ce_destroy;
  s_font.desc = "color emoji (COLRv0)";
  tk_strncpy(s_font.name, CE_EMOJI_NAME, MAX_PATH);

  s_cov = font_cov_open(font_path);
  s_ready = TRUE;
  tk_strncpy(s_file, font_path, MAX_PATH);
  log_warn("piGui: 彩色 emoji 字体 %s（调色板 %u 色，样例字形 gid=%u）\n", font_path,
           (unsigned)s_pal_n, (unsigned)gid);
  return TRUE;

fail:
  /* 半途而废就得全收干：face 指着 s_data，s_data 一放 face 就是悬空指针，
   * 所以三个一起放，并且把状态归零，下次不会误用。 */
  if (s_face != NULL) {
    FT_Done_Face(s_face);
    s_face = NULL;
  }
  if (s_lib != NULL) {
    FT_Done_FreeType(s_lib);
    s_lib = NULL;
  }
  TKMEM_FREE(s_data);
  s_data = NULL;
  s_data_len = 0;
  s_pal = NULL;
  s_pal_n = 0;
  s_ready = FALSE;
  return FALSE;
}
