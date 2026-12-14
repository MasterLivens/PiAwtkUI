/**
 * \file fonts.c
 * \brief 字形覆盖检测（自己解析 TTF/TTC 的 cmap）+ 把系统字体注册进 AWTK font_manager。
 *
 * 为什么需要：AWTK 用 stb_truetype 画字，一个控件只用一种字体，缺字形就是空白/方框
 * （中文界面里表现为“有些字不见了/乱码”）。所以先判断覆盖，再从系统字体里挑覆盖最广的
 * 注册进来（font_stb_create + font_manager_add_font，名字 "sys"），样式里用 font_name="sys"。
 */
#include "awtk.h"
#include "fonts.h"
#include "util.h"
/* 字体引擎看 AWTK 怎么编的：FONT_LOADER=stb 还是 freetype，另外可能开了 HarfBuzz 排版。
 * 不同组合下可用的接口不一样，统一走 font_loader_t.load（都是“从内存数据建字体”）。 */
#ifdef WITH_FT_FONT
#include "font_loader/font_loader_ft.h"
#endif
#if defined(WITH_HARFBUZZ_TEXT_SHAPING) || defined(WITH_HARFBUZZ_DATA_TEXT_SHAPING)
#include "font_loader/font_loader_harfbuzz_freetype.h"
#include "font_loader/font_loader_harfbuzz_stb.h"
#endif
#ifndef WITH_FT_FONT
#include "font_loader/font_loader_stb.h"
#endif
#include "base/bidi.h"
#include "coloremoji.h"
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif

/* ------------------------------------------------------------ cmap 解析 */

static uint16_t be16(const uint8_t* p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* 覆盖区间上限：够 CJK/符号字体用（真超了就退回“当作都能画”） */
#define COV_RANGE_MAX 24000

struct _font_cov {
  uint8_t* data;
  /* 压缩后的覆盖区间（[lo,hi] 成对）。有了它就可以把整个字体文件字节放掉——
   * 否则回退链常驻，等于每张字体在内存里存两遍（FreeType 一份 + 覆盖表一份）。 */
  uint32_t* ranges;
  int32_t nrange;
  int32_t rcap;
  uint32_t size;
  const uint8_t* end;
  const uint8_t* fmt0;
  const uint8_t* fmt2;
  const uint8_t* fmt4;
  const uint8_t* fmt6;
  const uint8_t* fmt12;
  bool_t unknown; /* 没解析出任何 cmap：当作“都能画”，免得把好字删掉 */
  bool_t overflow; /* 区间太多装不下：压缩不可靠 */
  char path[MAX_PATH + 1];
};

/* dir = 表目录起点（TTC 里是某个 face 的开头）；rel = 表偏移的基准（TTC 里是文件开头！） */
static const uint8_t* cov_find_table(const uint8_t* dir, const uint8_t* rel, const uint8_t* end,
                                     uint32_t tag, uint32_t* out_len) {
  uint32_t n;
  uint32_t i;
  if (dir + 12 > end) return NULL;
  n = be16(dir + 4);
  if (n == 0 || n > 4096) return NULL;
  for (i = 0; i < n; i++) {
    const uint8_t* rec = dir + 12 + i * 16;
    uint32_t off;
    uint32_t len;
    if (rec + 16 > end) return NULL;
    if (((uint32_t)rec[0] << 24 | (uint32_t)rec[1] << 16 | (uint32_t)rec[2] << 8 | rec[3]) != tag) {
      continue;
    }
    off = be32(rec + 8);
    len = be32(rec + 12);
    /* 用 uint64 加：uint32 的 rel+off+len 会被恶意大 off 绕回“在界内” */
    if (len == 0 || (uint64_t)off + (uint64_t)len > (uint64_t)(end - rel)) return NULL;
    *out_len = len;
    return rel + off;
  }
  return NULL;
}

static void cov_parse_cmap(font_cov_t* fc, const uint8_t* cmap, uint32_t len) {
  uint32_t n;
  uint32_t i;
  if (cmap + 4 > fc->end) return;
  n = be16(cmap + 2);
  if (n == 0 || n > 64) return;
  for (i = 0; i < n; i++) {
    const uint8_t* rec = cmap + 4 + i * 8;
    uint32_t sub;
    const uint8_t* s;
    uint16_t fmt;
    if (rec + 8 > fc->end) return;
    sub = be32(rec + 4);
    if (sub > len) continue;
    s = cmap + sub;
    if (s + 2 > fc->end) continue;
    fmt = be16(s);
    switch (fmt) {
      case 0:
        if (fc->fmt0 == NULL) fc->fmt0 = s;
        break;
      case 2:
        if (fc->fmt2 == NULL) fc->fmt2 = s;
        break;
      case 4:
        if (fc->fmt4 == NULL) fc->fmt4 = s;
        break;
      case 6:
        if (fc->fmt6 == NULL) fc->fmt6 = s;
        break;
      case 12:
        if (fc->fmt12 == NULL) fc->fmt12 = s;
        break;
      default:
        break;
    }
  }
  fc->unknown =
      (fc->fmt0 == NULL && fc->fmt2 == NULL && fc->fmt4 == NULL && fc->fmt6 == NULL &&
       fc->fmt12 == NULL) ?
          TRUE :
          FALSE;
}

static const uint8_t* cov_sfnt(font_cov_t* fc, const uint8_t* data, uint32_t size) {
  if (size >= 12 && data[0] == 't' && data[1] == 't' && data[2] == 'c' && data[3] == 'f') {
    /* TTC 集合：取第一个字体（stb_truetype 也是取 index 0）。
     * 读偏移 12..15 得先确认 size 至少 16，不然正好 12 字节的假文件会越界读。 */
    uint32_t off;
    if (size < 16) return NULL;
    off = be32(data + 12);
    if (off == 0 || off >= size) return NULL;
    return data + off;
  }
  return data;
}

font_cov_t* font_cov_open(const char* path) {
  int32_t len = 0;
  char* raw = NULL;
  font_cov_t* fc = NULL;
  const uint8_t* sfnt = NULL;
  uint32_t cmap_len = 0;
  const uint8_t* cmap = NULL;

  if (path == NULL) return NULL;
  raw = file_read_all(path, &len);
  if (raw == NULL || len < 16) {
    TKMEM_FREE(raw); /* 读到一半但头不够长：raw 不是 NULL，不能就这么抑掉 */
    return NULL;
  }
  fc = (font_cov_t*)TKMEM_ZALLOC(font_cov_t);
  if (fc == NULL) {
    TKMEM_FREE(raw);
    return NULL;
  }
  fc->data = (uint8_t*)raw;
  fc->size = (uint32_t)len;
  fc->end = fc->data + fc->size;
  tk_strncpy(fc->path, path, MAX_PATH);

  sfnt = cov_sfnt(fc, fc->data, fc->size);
  if (sfnt == NULL) {
    font_cov_close(fc);
    return NULL;
  }
  cmap = cov_find_table(sfnt, fc->data, fc->end, 0x636D6170 /* 'cmap' */, &cmap_len);
  if (cmap != NULL) {
    cov_parse_cmap(fc, cmap, cmap_len);
  } else {
    fc->unknown = TRUE;
  }
  return fc;
}

void font_cov_close(font_cov_t* fc) {
  if (fc == NULL) return;
  TKMEM_FREE(fc->ranges);
  TKMEM_FREE(fc->data);
  TKMEM_FREE(fc);
}

const char* font_cov_path(font_cov_t* fc) {
  return fc == NULL ? "" : fc->path;
}

static bool_t cov_has12(font_cov_t* fc, uint32_t cp) {
  const uint8_t* s = fc->fmt12;
  uint32_t n;
  uint32_t lo = 0;
  uint32_t hi;
  if (s + 16 > fc->end) return TRUE;
  n = be32(s + 12);
  if (n == 0 || n > 0x100000) return TRUE;
  hi = n;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    const uint8_t* g = s + 16 + mid * 12;
    uint32_t start;
    uint32_t endCp;
    uint32_t gid;
    if (g + 12 > fc->end) return TRUE;
    start = be32(g);
    endCp = be32(g + 4);
    gid = be32(g + 8);
    if (cp < start) {
      hi = mid;
    } else if (cp > endCp) {
      lo = mid + 1;
    } else {
      return (gid + (cp - start)) != 0;
    }
  }
  return FALSE;
}

static bool_t cov_has4(font_cov_t* fc, uint32_t cp) {
  const uint8_t* s = fc->fmt4;
  uint32_t segx2;
  const uint8_t* ends;
  const uint8_t* starts;
  const uint8_t* deltas;
  const uint8_t* ranges;
  uint32_t seg;
  uint32_t lo = 0;
  uint32_t hi;
  if (s + 14 > fc->end) return TRUE;
  segx2 = be16(s + 6);
  seg = segx2 / 2;
  if (seg == 0 || seg > 0x10000) return TRUE;
  ends = s + 14;
  starts = ends + segx2 + 2;
  deltas = starts + segx2;
  ranges = deltas + segx2;
  if (ranges + segx2 > fc->end) return TRUE;
  hi = seg;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (be16(ends + mid * 2) < cp) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (lo >= seg) return FALSE;
  {
    uint16_t st = be16(starts + lo * 2);
    uint16_t ro = be16(ranges + lo * 2);
    uint16_t delta = be16(deltas + lo * 2);
    uint32_t glyph = 0;
    if (cp < st) return FALSE;
    if (ro == 0) {
      glyph = (uint32_t)((delta + cp) & 0xFFFF);
    } else {
      const uint8_t* addr = ranges + lo * 2 + ro + (cp - st) * 2;
      uint16_t g;
      if (addr + 2 > fc->end) return TRUE;
      g = be16(addr);
      glyph = (g == 0) ? 0 : (uint32_t)((g + delta) & 0xFFFF);
    }
    return glyph != 0;
  }
}

static bool_t cov_has6(font_cov_t* fc, uint32_t cp) {
  const uint8_t* s = fc->fmt6;
  uint32_t first;
  uint32_t cnt;
  const uint8_t* addr;
  if (s + 10 > fc->end) return TRUE;
  first = be16(s + 6);
  cnt = be16(s + 8);
  if (cp < first || cp >= first + cnt) return FALSE;
  addr = s + 10 + (cp - first) * 2;
  if (addr + 2 > fc->end) return TRUE;
  return be16(addr) != 0;
}

static bool_t cov_has0(font_cov_t* fc, uint32_t cp) {
  const uint8_t* s = fc->fmt0;
  uint32_t len;
  if (s + 6 > fc->end) return TRUE;
  len = be16(s + 2);
  if (cp + 6 >= len || cp > 0xFF) return FALSE;
  if (s + 6 + cp >= fc->end) return TRUE; /* 表被截断：保守当作“有”，不读堆外 */
  return s[6 + cp] != 0;
}

/* 取码点的 glyph id（只支持 format 4 / 12，其余格式不做度量推断） */
static int32_t cov_range_cmp(const void* a, const void* b) {
  const uint32_t* x = (const uint32_t*)a;
  const uint32_t* y = (const uint32_t*)b;
  if (*x != *y) return (int32_t)(*x < *y ? -1 : 1);
  if (x[1] != y[1]) return (int32_t)(x[1] < y[1] ? -1 : 1);
  return 0;
}

static void cov_add_range(font_cov_t* fc, uint32_t lo, uint32_t hi) {
  if (lo > hi || fc == NULL) return;
  if (fc->nrange >= COV_RANGE_MAX) {
    fc->overflow = TRUE; /* 区间太多：压缩不可靠，保持“什么都能画”的判断 */
    return;
  }
  if (fc->nrange + 1 > fc->rcap) {
    int32_t cap = fc->rcap == 0 ? 64 : fc->rcap * 2;
    uint32_t* tmp = NULL;
    if (cap > COV_RANGE_MAX) cap = COV_RANGE_MAX;
    tmp = (uint32_t*)TKMEM_REALLOC(fc->ranges, (size_t)cap * 2 * sizeof(uint32_t));
    if (tmp == NULL) {
      fc->overflow = TRUE;
      return;
    }
    fc->ranges = tmp;
    fc->rcap = cap;
  }
  fc->ranges[fc->nrange * 2] = lo;
  fc->ranges[fc->nrange * 2 + 1] = hi;
  fc->nrange++;
}

/* cmap 格式 12（UTF-32 分组）：分组本身就是区间 */
static void cov_collect12(font_cov_t* fc) {
  const uint8_t* p = fc->fmt12;
  uint32_t n = 0;
  uint32_t i = 0;
  if (p == NULL || p + 16 > fc->end) return;
  n = be32(p + 12);
  for (i = 0; i < n; i++) {
    const uint8_t* g = p + 16 + i * 12;
    if (g + 12 > fc->end) break;
    cov_add_range(fc, be32(g), be32(g + 4));
  }
}

/* 格式 4 / 6 / 0 逐码点问一遍（装一次，几万次判断不算什么），连续的字形并成区间 */
static void cov_collect_scan(font_cov_t* fc, uint32_t lo, uint32_t hi, bool_t (*has)(font_cov_t*, uint32_t)) {
  uint32_t cp = 0;
  int32_t run = -1;
  if (hi > 0xFFFF) hi = 0xFFFF;
  for (cp = lo; cp <= hi; cp++) {
    if (has(fc, cp)) {
      if (run < 0) run = (int32_t)cp;
    } else if (run >= 0) {
      cov_add_range(fc, (uint32_t)run, cp - 1);
      run = -1;
    }
    if (fc->overflow) return;
  }
  if (run >= 0) cov_add_range(fc, (uint32_t)run, hi);
}

static void cov_collect4(font_cov_t* fc) {
  const uint8_t* s = fc->fmt4;
  uint32_t segx2 = 0;
  uint32_t seg = 0;
  uint32_t i = 0;
  if (s == NULL || s + 14 > fc->end) return;
  segx2 = be16(s + 6);
  seg = segx2 / 2;
  if (seg == 0 || seg > 0x10000) return;
  for (i = 0; i < seg; i++) {
    const uint8_t* e = s + 14 + i * 2;
    const uint8_t* st = s + 14 + segx2 + 2 + i * 2;
    uint32_t hi = 0;
    uint32_t lo = 0;
    if (e + 2 > fc->end || st + 2 > fc->end) break;
    hi = be16(e);
    lo = be16(st);
    if (lo == 0xFFFF || lo > hi) continue;
    cov_collect_scan(fc, lo, hi > 0xFFFE ? 0xFFFE : hi, cov_has4);
  }
}

static void cov_collect6(font_cov_t* fc) {
  const uint8_t* s = fc->fmt6;
  uint32_t first = 0;
  uint32_t cnt = 0;
  if (s == NULL || s + 10 > fc->end) return;
  first = be16(s + 6);
  cnt = be16(s + 8);
  if (cnt == 0) return;
  cov_collect_scan(fc, first, first + cnt - 1, cov_has6);
}

static void cov_collect0(font_cov_t* fc) {
  const uint8_t* s = fc->fmt0;
  uint32_t len = 0;
  if (s == NULL || s + 6 > fc->end) return;
  len = be16(s + 2);
  if (len < 6) return;
  len -= 6;
  if (s + 6 + len > fc->end) return;
  if (len > 256) len = 256;
  cov_collect_scan(fc, 0, len - 1, cov_has0);
}

/* 把 cmap 的覆盖情况收成一张小表，然后放掉整个字体文件字节（每张 CJK 字体 18MB 级别） */
void font_cov_shrink(font_cov_t* fc) {
  int32_t i = 0;
  int32_t k = 0;
  if (fc == NULL || fc->ranges != NULL) return;
  if (fc->data == NULL) return;

  if (!fc->unknown) {
    cov_collect12(fc);
    cov_collect4(fc);
    cov_collect6(fc);
    cov_collect0(fc);
  }
  if (fc->unknown || fc->overflow || fc->nrange == 0 || fc->fmt2 != NULL) {
    /* 收不出可靠的区间就别放判断依据：保持“当作都能画”（宁可多画也别把好字删掉） */
    fc->unknown = TRUE;
  }
  if (fc->unknown) {
    TKMEM_FREE(fc->ranges);
    fc->ranges = NULL;
    fc->nrange = 0;
    fc->rcap = 0;
  } else {
    qsort(fc->ranges, (size_t)fc->nrange, 2 * sizeof(uint32_t), cov_range_cmp);
    /* 合并重叠区间 */
    for (i = 1; i < fc->nrange; i++) {
      uint32_t lo = fc->ranges[i * 2];
      uint32_t hi = fc->ranges[i * 2 + 1];
      if (lo <= fc->ranges[k * 2 + 1] + 1) {
        if (hi > fc->ranges[k * 2 + 1]) fc->ranges[k * 2 + 1] = hi;
      } else {
        k++;
        fc->ranges[k * 2] = lo;
        fc->ranges[k * 2 + 1] = hi;
      }
    }
    fc->nrange = k + 1;
  }
  TKMEM_FREE(fc->data);
  fc->data = NULL;
  fc->size = 0;
  fc->end = NULL;
  fc->fmt0 = NULL;
  fc->fmt2 = NULL;
  fc->fmt4 = NULL;
  fc->fmt6 = NULL;
  fc->fmt12 = NULL;
}

static uint32_t cov_gid(font_cov_t* fc, uint32_t cp) {
  if (fc->fmt12 != NULL) {
    const uint8_t* s = fc->fmt12;
    uint32_t n;
    uint32_t lo = 0;
    uint32_t hi;
    if (s + 16 > fc->end) return 0; /* 头都读不了：无边界检查就 be32 越读 */
    n = be32(s + 12);
    if (n > 1000000) n = 1000000; /* 假组数：先把二分区间限住，下面逐组验界 */
    hi = n;
    while (lo < hi) {
      uint32_t mid = lo + (hi - lo) / 2;
      const uint8_t* g = s + 16 + mid * 12;
      uint32_t start;
      uint32_t endCp;
      if (g + 12 > fc->end) return 0; /* 组越出表尾：停，不读堆外 */
      start = be32(g);
      endCp = be32(g + 4);
      if (cp < start) {
        hi = mid;
      } else if (cp > endCp) {
        lo = mid + 1;
      } else {
        return be32(g + 8) + (cp - start);
      }
    }
  }
  if (fc->fmt4 != NULL && cp <= 0xFFFF) {
    const uint8_t* s = fc->fmt4;
    uint32_t segx2;
    uint32_t seg;
    const uint8_t* ends;
    const uint8_t* starts;
    const uint8_t* deltas;
    const uint8_t* ranges;
    uint32_t lo = 0;
    uint32_t hi;
    if (s + 14 > fc->end) return 0;
    segx2 = be16(s + 6);
    if ((segx2 & 1) != 0 || segx2 == 0) return 0;
    seg = segx2 / 2;
    ends = s + 14;
    starts = ends + segx2 + 2;
    deltas = starts + segx2;
    ranges = deltas + segx2;
    if (ranges + segx2 > fc->end) return 0; /* 四张段表总长得超出表尾：假表 */
    hi = seg;
    while (lo < hi) {
      uint32_t mid = lo + (hi - lo) / 2;
      if (be16(ends + mid * 2) < cp) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }
    if (lo < seg) {
      uint16_t st = be16(starts + lo * 2);
      uint16_t ro = be16(ranges + lo * 2);
      uint16_t delta = be16(deltas + lo * 2);
      if (cp >= st) {
        if (ro == 0) return (uint32_t)((delta + cp) & 0xFFFF);
        {
          const uint8_t* addr = ranges + lo * 2 + ro + (cp - st) * 2;
          uint16_t g;
          if (addr + 2 > fc->end) return 0;
          g = be16(addr);
          return (g == 0) ? 0 : (uint32_t)((g + delta) & 0xFFFF);
        }
      }
    }
  }
  return 0;
}

/* 水平 advance（像素单位 em）。取不到返回 -1 */
static int32_t cov_advance(font_cov_t* fc, uint32_t cp) {
  uint32_t hlen = 0;
  uint32_t hhlen = 0;
  const uint8_t* sfnt = cov_sfnt(fc, fc->data, fc->size);
  const uint8_t* hmtx = sfnt != NULL ? cov_find_table(sfnt, fc->data, fc->end, 0x686D7478, &hlen) : NULL;
  const uint8_t* hhea = sfnt != NULL ? cov_find_table(sfnt, fc->data, fc->end, 0x68686561, &hhlen) : NULL;
  uint32_t n_h;
  uint32_t gid;
  if (hmtx == NULL || hhea == NULL || hhlen < 36) return -1;
  n_h = be16(hhea + 34); /* numberOfHMetrics */
  gid = cov_gid(fc, cp);
  if (gid == 0 || n_h == 0) return -1;
  if (gid >= n_h) gid = n_h - 1;
  if (hmtx + gid * 4 + 2 > fc->end) return -1;
  return (int32_t)be16(hmtx + gid * 4);
}

bool_t font_cov_has(font_cov_t* fc, uint32_t cp) {
  if (fc == NULL) return TRUE;
  if (cp == 0) return TRUE;
  if (fc->unknown) return TRUE;
  if (fc->ranges != NULL) {
    int32_t lo = 0;
    int32_t hi = fc->nrange - 1;
    while (lo <= hi) {
      int32_t mid = lo + (hi - lo) / 2;
      uint32_t a = fc->ranges[mid * 2];
      uint32_t b = fc->ranges[mid * 2 + 1];
      if (cp < a) {
        hi = mid - 1;
      } else if (cp > b) {
        lo = mid + 1;
      } else {
        return TRUE;
      }
    }
    return FALSE;
  }
  if (fc->fmt12 != NULL && cov_has12(fc, cp)) return TRUE;
  if (cp <= 0xFFFF) {
    if (fc->fmt4 != NULL && cov_has4(fc, cp)) return TRUE;
    if (fc->fmt6 != NULL && cov_has6(fc, cp)) return TRUE;
    if (fc->fmt2 != NULL) return TRUE; /* 没实现格式 2：不轻易判定为缺字形 */
  }
  if (cp <= 0xFF && fc->fmt0 != NULL && cov_has0(fc, cp)) return TRUE;
  return FALSE;
}

/* 简易 UTF-8 解码：返回码点，*adv 写出字节数 */
static uint32_t next_cp(const char* s, int32_t* adv) {
  unsigned char c = (unsigned char)*s;
  uint32_t cp = 0;
  int32_t n = 1;
  if (c < 0x80) {
    *adv = 1;
    return c;
  } else if ((c & 0xE0) == 0xC0) {
    cp = c & 0x1F;
    n = 2;
  } else if ((c & 0xF0) == 0xE0) {
    cp = c & 0x0F;
    n = 3;
  } else if ((c & 0xF8) == 0xF0) {
    cp = c & 0x07;
    n = 4;
  } else {
    *adv = 1;
    return 0xFFFD;
  }
  {
    int32_t i;
    for (i = 1; i < n; i++) {
      unsigned char b = (unsigned char)s[i];
      if ((b & 0xC0) != 0x80) {
        *adv = 1;
        return 0xFFFD;
      }
      cp = (cp << 6) | (b & 0x3F);
    }
  }
  *adv = n;
  return cp;
}

int32_t font_cov_covered(font_cov_t* fc, const char* utf8) {
  int32_t n = 0;
  const char* p = utf8;
  if (fc == NULL || utf8 == NULL) return 0;
  while (*p != '\0') {
    int32_t adv = 1;
    uint32_t cp = next_cp(p, &adv);
    if (cp != 0xFFFD && font_cov_has(fc, cp)) n++;
    p += adv;
  }
  return n;
}

int32_t font_cov_missing(font_cov_t* fc, const char* utf8) {
  int32_t n = 0;
  const char* p = utf8;
  if (fc == NULL || utf8 == NULL) return 0;
  while (*p != '\0') {
    int32_t adv = 1;
    uint32_t cp = next_cp(p, &adv);
    if (cp != 0 && cp != 0xFFFD && !font_cov_has(fc, cp)) n++;
    p += adv;
  }
  return n;
}

/* ------------------------------------------------------------ 选字体 */

static const char* s_probe_text =
    "的一是了我不人在这个有他上们来到时地对为子中你说生国年着就那和要她出也得里后自以会家可下而过天去能对小多"
    "然于心感么之女提定问力体使更如少位好前向它已最种长不过知从本三"
    "，。、；：？！“”‘’（）〔〕【】〈〉《》—…·§※°℃±×÷≠≈≤≥∞∑√∈"
    "─│┌┐└┘├┤┬┴┼═║╔╗╚╝╠╣╬→←↑↓↔•●○★☆①②③";

static const char* s_probe_sym =
    "•●○★☆✓✔✗✘◆◇□■▲▼◀▶▸▾▴→←↑↓↔─│┌┐└┘├┤┬┴┼═║≠≈≤≥∞∑√±×÷°℃※①②③④⑤©®™♠♣♥♦";

/* emoji 探测串（大多是按非 BMP 走的，只有 emoji 字体能命中） */
static const char* s_probe_emoji = "😀😁😂🤣😃😉😊😍👍👎🙏🎉🔥⭐🐛🚀💡✅❌⚠";

static const char* s_probe_cjk = "的一是了我不人在这个有他上们来到时地对为子中你说生国年";

/* 界面语言还要用的别的文字：探“补缺字体”时必须一起看。
 * 实测教训：正文字体用微软雅黑，它没有谚文（韩文），所以韩语界面整片空白 ——
 * 因为探测串里从来没有韩文，能画韩文的那几张字体一直没被选中。
 * 下面几串就是各门语言里最常见的字（韩 / 俄 / 越 / 欧洲变音符）。 */
static const char* s_probe_more =
    "한국어 세션 삭제 선택 합니다"
    "Сессии Удалить Выбрать"
    "Hội thoại Xoá học phòng tiếng Việt"
    "ÄÖÜäöüßÀÂÇÉÈÑ";

/* 代码块想要“既等宽又能写中文”的字体 */
static const char* s_probe_mono =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 +-*/=(){}[]<>;,.:!?\"'`#$%&@|\\^~"
    "的一是了我不人在这个有他上们来到时地对为子中你说生国年";

/* 字体候选（都是“运行时从系统目录读”，仓库里不分发任何字体文件） */

/* 正文（UI）：优先系统微软雅黑 */
static const char* s_ui_candidates[] = {
  "msyh.ttc", "msyh.ttf", "NotoSansSC-VF.ttf", "NotoSansSC-Regular.otf", "SourceHanSansSC-Regular.otf",
  "Deng.ttf", "simhei.ttf", "msjh.ttc", "simsun.ttc", "PingFangSC-Regular.otf",
  /* Linux 发行版里的叫法（Windows 上没这些文件，不影响那边） */
  "NotoSansCJK-Regular.ttc", "NotoSansCJKsc-Regular.otf", "NotoSansCJKtc-Regular.otf",
  "SourceHanSansCN-Regular.otf", "wqy-microhei.ttc", "wqy-zenhei.ttc",
  "DroidSansFallbackFull.ttf",
};

/* 代码块：等宽 */
static const char* s_mono_candidates[] = {
  "CascadiaCode.ttf", "CascadiaMono.ttf", "consola.ttf", "cour.ttf", "mono.ttf",
  /* Linux 上常见的等宽字体 */
  "DejaVuSansMono.ttf", "LiberationMono-Regular.ttf", "UbuntuMono-R.ttf", "NotoSansMono-Regular.ttf",
};

/* 代码块里出现中日韩时用的“等宽 + 中日韩” */
static const char* s_monocjk_candidates[] = {
  "NotoSansMonoCJKsc-Regular.otf", "NotoSansMonoCJKtc-Regular.otf", "msjh.ttc", "mingliub.ttc",
  "simsun.ttc", "Deng.ttf", "simhei.ttf", "simkai.ttf",
};

/* 符号（✓ ★ ● ▸ 这类）：小文件优先，别把几十 MB 的 CJK 正文集当符号字体 */
static const char* s_sym_candidates[] = {
  "segsym.ttf", "SegoeIcons.ttf", "segmdl2.ttf", "arialuni.ttf", "micross.ttf",
  /* Linux 上带 ✓ ★ ● 这些的是 DejaVu 那一套 */
  "DejaVuSans.ttf", "FreeSans.ttf",
};

/* 再找“补缺”字体用的候选（本机 Noto Sans SC 就有雅黑缺的 ✓） */
/* 真·粗体 face（标题 / **强调** 用）。找不到就用普通链，视觉上没有粗体但不缺字。 */
static const char* s_bold_candidates[] = {
  "msyhbd.ttc", "msyhbd.ttf", "NotoSansSC-Bold.otf", "NotoSansSC-Bold.ttf",
  "SourceHanSansSC-Bold.otf", "Dengb.ttf", "PingFangSC-Semibold.otf", "simhei.ttf",
  /* Linux：Noto CJK 的 .ttc 里就含粗体 face，但 load_font_file 取的是第 0 个 face，
     所以这里还是先找单独的 Bold 文件 */
  "NotoSansCJK-Bold.ttc", "NotoSansCJKsc-Bold.otf", "SourceHanSansCN-Bold.otf",
  "DejaVuSans-Bold.ttf",
};
static const char* s_bold_mono_candidates[] = {
  "consolab.ttf", "CascadiaCode-Bold.ttf", "Cascadia-Bold.ttf", "DejaVuSansMono-Bold.ttf",
  "UbuntuMono-B.ttf", "IBMPlexMono-Bold.ttf", "Cousine-Bold.ttf",
};
static const char s_probe_bold_mono[] = "ABCDEFabcdef0123456789(){}[]|/+-=<>!?_%$#&*,";

static const char* s_more_candidates[] = {
  "NotoSansSC-VF.ttf", "NotoSerifSC-VF.ttf", "NotoSansCJK-Regular.ttc", "Deng.ttf", "simhei.ttf",
  "simkai.ttf", "msyh.ttc", "segoeui.ttf", "Trebuc.ttf", "Code2000.TTF",
  /* 韩文（Malgun Gothic = Windows 自带的韩文字体）和越南文（这几张拉丁字体都有变音符） */
  "malgun.ttf", "malgunbd.ttf", "NotoSansKR-VF.ttf", "NotoSansKR-Regular.otf",
  "gulim.ttc", "batang.ttc", "arialuni.ttf", "tahoma.ttf", "arial.ttf", "calibri.ttf",
  "times.ttf", "timesbd.ttf",
};

/* emoji / 非 BMP 只有这类字体里有 */
static const char* s_emoji_candidates[] = {
  "seguiemj.ttf",  "Segoe UI Emoji.ttf", "seguisym.ttf",  "SegoeIcons.ttf",
  "NotoColorEmoji.ttf", "Notoemoji-Regular.ttf", "OpenSansEmoji.ttf", "EmojiOneColor.otf",
};

static fonts_info_t g_info;
static bool_t g_installed = FALSE;
static font_cov_t* g_cov_ui = NULL;
static font_cov_t* g_cov_sym = NULL;
static font_cov_t* g_cov_mono = NULL;
static font_cov_t* g_mono_cjk = NULL;
static font_cov_t* g_cov_emoji = NULL;

/* 链上所有覆盖表（只用于探测/剔除判定） */
#define COV_MAX 8
static font_cov_t* g_all_cov[COV_MAX];
static int32_t g_all_n = 0;

/* 常驻用的覆盖表：开完立刻压成小区间表，整份字体字节当场放掉 */
static font_cov_t* cov_open_keep(const char* path) {
  font_cov_t* fc = font_cov_open(path);
  if (fc != NULL) font_cov_shrink(fc);
  return fc;
}

static void cov_add(font_cov_t* cov) {
  if (cov == NULL || g_all_n >= COV_MAX) return;
  g_all_cov[g_all_n++] = cov;
}

/* 整条回退链上能不能画这个码点 */
static bool_t cov_union_has(uint32_t cp) {
  int32_t i = 0;
  for (i = 0; i < g_all_n; i++) {
    if (g_all_cov[i] != NULL && font_cov_has(g_all_cov[i], cp)) return TRUE;
  }
  return FALSE;
}

static int32_t cp_count(const char* s) {
  int32_t n = 0;
  const char* p = s;
  while (*p != '\0') {
    int32_t adv = 1;
    next_cp(p, &adv);
    p += adv;
    n++;
  }
  return n;
}

static bool_t file_exists(const char* path) {
  FILE* fp = fopen(path, "rb");
  if (fp == NULL) return FALSE;
  fclose(fp);
  return TRUE;
}

/* 字体搜索目录：按平台搜索系统字体目录 + 用户字体目录 */
static int32_t font_dirs(const char* dirs[4], char* local, int32_t local_size) {
  int32_t n = 0;
#ifdef _WIN32
  const char* env = getenv("LOCALAPPDATA");
  dirs[n++] = "C:/Windows/Fonts";
  if (env != NULL && *env != '\0') {
    tk_snprintf(local, local_size, "%s/Microsoft/Windows/Fonts", env);
    dirs[n++] = local;
  }
#elif defined(__APPLE__)
  const char* home = getenv("HOME");
  dirs[n++] = "/System/Library/Fonts";
  dirs[n++] = "/System/Library/Fonts/Supplemental";
  dirs[n++] = "/Library/Fonts";
  if (home != NULL && *home != '\0') {
    tk_snprintf(local, local_size, "%s/Library/Fonts", home);
    dirs[n++] = local;
  }
#else
  const char* home = getenv("HOME");
  dirs[n++] = "/usr/share/fonts";
  dirs[n++] = "/usr/local/share/fonts";
  if (home != NULL && *home != '\0') {
    tk_snprintf(local, local_size, "%s/.local/share/fonts", home);
    dirs[n++] = local;
  }
#endif
  return n;
}

#ifdef _WIN32
static const char* dir_for(const char* base, const char* file, char* out, int32_t out_size) {
  if (base == NULL || file == NULL) return NULL;
  tk_snprintf(out, out_size, "%s/%s", base, file);
  return file_exists(out) ? out : NULL;
}
#else
/* Linux 的字体不是平铺在一个目录里的，是按类别分子目录：
   /usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc。
   所以这里递归往下找（深度限死，别去遍历整个 /usr/share），文件名不分大小写。 */
static const char* dir_walk(const char* base, const char* file, char* out, int32_t out_size,
                            int32_t depth) {
  DIR* d = opendir(base);
  struct dirent* ent = NULL;

  if (d == NULL) return NULL;
  while ((ent = readdir(d)) != NULL) {
    struct stat st;
    char child[MAX_PATH + 1];
    if (ent->d_name[0] == '.') continue;
    tk_snprintf(child, sizeof(child), "%s/%s", base, ent->d_name);
    if (stat(child, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      if (depth > 0 && dir_walk(child, file, out, out_size, depth - 1) != NULL) {
        closedir(d);
        return out;
      }
    } else if (S_ISREG(st.st_mode) && strcasecmp(ent->d_name, file) == 0) {
      tk_strncpy(out, child, out_size - 1);
      closedir(d);
      return out;
    }
  }
  closedir(d);
  return NULL;
}

static const char* dir_for(const char* base, const char* file, char* out, int32_t out_size) {
  if (base == NULL || file == NULL) return NULL;
  /* 先按平铺目录试一次（自己拷到 ~/.local/share/fonts 的那种），找不到再递归。 */
  tk_snprintf(out, out_size, "%s/%s", base, file);
  if (file_exists(out)) return out;
  return dir_walk(base, file, out, out_size, 3);
}
#endif

/* 按候选顺序找第一个存在的文件 */
static const char* find_first(const char* const* list, uint32_t n, char* out, int32_t out_size) {
  const char* dirs[4];
  char local[MAX_PATH + 1] = {0};
  int32_t ndirs = font_dirs(dirs, local, sizeof(local));
  uint32_t d = 0;
  uint32_t i = 0;
  for (d = 0; d < (uint32_t)ndirs; d++) {
    for (i = 0; i < n; i++) {
      if (dir_for(dirs[d], list[i], out, out_size) != NULL) return out;
    }
  }
  return NULL;
}

/* 是不是等宽：post.isFixedPitch 很多中日韩字体不标（宋体/黑体都是 0），
   所以用度量推：中日韩同宽 + 拉丁 i/W 同宽 */
static bool_t cov_is_mono(font_cov_t* fc) {
  int32_t a = cov_advance(fc, 0x4E2D); /* 中 */
  int32_t b = cov_advance(fc, 0x6587); /* 文 */
  int32_t c = cov_advance(fc, 0x4E00); /* 一 */
  int32_t i = cov_advance(fc, 'i');
  int32_t w = cov_advance(fc, 'W');
  if (a > 0 && b > 0 && c > 0) {
    if (a != b || a != c) return FALSE;
    if (i > 0 && w > 0 && i != w) return FALSE;
    return TRUE;
  }
  /* 没中日韩字形的情冫退而求其次：看 post.isFixedPitch */
  {
    uint32_t len = 0;
    const uint8_t* sfnt = cov_sfnt(fc, fc->data, fc->size);
    const uint8_t* post = sfnt != NULL ? cov_find_table(sfnt, fc->data, fc->end, 0x706F7374, &len) : NULL;
    if (post == NULL || post + 20 > fc->end) return FALSE;
    return be32(post + 12) != 0;
  }
}

/* 选符号字体时只要小的：大字体多半是 CJK 正文集，当符号补兵太浪费内存 */
#define SYM_MAX_BYTES (8 * 1024 * 1024)

static bool_t file_small_enough(const char* path, int32_t max_bytes) {
  FILE* fp = fopen(path, "rb");
  long sz = 0;
  if (fp == NULL) return FALSE;
  fseek(fp, 0, SEEK_END);
  sz = ftell(fp);
  fclose(fp);
  return (sz > 0 && sz <= max_bytes) ? TRUE : FALSE;
}

/* 对“已加入链的字体集合”的补缺计数 */
static int32_t cov_gain_union(font_cov_t* fc, font_cov_t** covs, int32_t n, const char* probe) {
  const char* p = probe;
  int32_t gain = 0;
  int32_t i = 0;
  if (fc == NULL) return 0;
  while (*p != '\0') {
    int32_t adv = 1;
    uint32_t cp = next_cp(p, &adv);
    bool_t have = FALSE;
    p += adv;
    for (i = 0; i < n; i++) {
      if (covs[i] != NULL && font_cov_has(covs[i], cp)) {
        have = TRUE;
        break;
      }
    }
    if (have) continue;
    if (font_cov_has(fc, cp)) gain++;
  }
  return gain;
}

/* “补兵”计数：probe 里 base 画不出来、但 fc 能画出来的码点数 */
static int32_t cov_gain(font_cov_t* fc, font_cov_t* base, const char* probe) {
  const char* p = probe;
  int32_t gain = 0;
  if (fc == NULL) return 0;
  while (*p != '\0') {
    int32_t adv = 1;
    uint32_t cp = next_cp(p, &adv);
    p += adv;
    if (base != NULL && font_cov_has(base, cp)) continue;
    if (font_cov_has(fc, cp)) gain++;
  }
  return gain;
}

/* 候选里挑覆盖 probe 最好的（可选要求等宽）；返回覆盖数，路径写 out_path */
static int32_t pick_best(const char* const* list, uint32_t n, const char* probe,
                         bool_t need_mono, char* out_path, int32_t path_size, int32_t max_bytes) {
  const char* dirs[4];
  char local[MAX_PATH + 1] = {0};
  int32_t ndirs = font_dirs(dirs, local, sizeof(local));
  int32_t best = -1;
  uint32_t d = 0;
  uint32_t i = 0;
  for (d = 0; d < (uint32_t)ndirs; d++) {
    for (i = 0; i < n; i++) {
      char path[MAX_PATH + 1] = {0};
      font_cov_t* fc = NULL;
      int32_t cov = 0;
      if (dir_for(dirs[d], list[i], path, sizeof(path)) == NULL) continue;
      if (max_bytes > 0 && !file_small_enough(path, max_bytes)) continue;
      fc = font_cov_open(path);
      if (fc == NULL) continue;
      if (need_mono && !cov_is_mono(fc)) {
        font_cov_close(fc);
        continue;
      }
      cov = font_cov_covered(fc, probe);
      font_cov_close(fc);
      if (cov > best) {
        best = cov;
        if (out_path != NULL && path_size > 0) tk_strncpy(out_path, path, path_size - 1);
      }
    }
  }
  return best < 0 ? 0 : best;
}

/* ------------------------------------------------------------ 注册进 AWTK */

/* 字体数据必须和 font_t 同生命周期，这里常驻不释放（AWTK 退出时整体回收） */
#define MAX_KEEP 32
static uint64_t s_keep_bytes = 0;
static uint8_t* s_keep[MAX_KEEP];
static int32_t s_keep_n = 0;

static font_t* create_font_from_data(const char* name, uint8_t* data, uint32_t size) {
  font_t* font = NULL;
  font_loader_t* loader = NULL;
  if (name == NULL || data == NULL || size == 0) return NULL;
#if defined(WITH_HARFBUZZ_TEXT_SHAPING) || defined(WITH_HARFBUZZ_DATA_TEXT_SHAPING)
#if defined(WITH_FT_FONT)
  loader = font_loader_hb_ft();
#else
  loader = font_loader_hb_stb();
#endif
#elif defined(WITH_FT_FONT)
  loader = font_loader_ft();
#else
  loader = font_loader_stb();
#endif
  if (loader == NULL || loader->load == NULL) return NULL;
  font = loader->load(loader, name, data, size);
  if (font == NULL) return NULL;
  /* 字体数据要和 font_t 同生命周期 */
  if (s_keep_n < MAX_KEEP) s_keep[s_keep_n++] = data;
  return font;
}

static bool_t sfnt_is_ttc(const uint8_t* data, uint32_t size) {
  return (size >= 8 && be32(data) == 0x74746366 /* 'ttcf' */);
}

/*
 * AWTK 的 stb 不认 TTC（字体集合），所以把 TTC 里某一个 face 抽成独立 sfnt。
 * 只做“表目录 + 表数据”的重排（校验和字段清 0，stb 不校验）。
 */
static uint8_t* sfnt_extract(const uint8_t* data, uint32_t size, uint32_t index,
                             uint32_t* out_size) {
  uint32_t base_off = 0;
  const uint8_t* base = NULL;
  uint32_t num_tables = 0;
  uint32_t dir_size = 0;
  uint32_t total = 0;
  uint32_t wpos = 0;
  uint32_t i = 0;
  uint32_t sr = 16;
  uint32_t es = 0;
  uint8_t* out = NULL;

  if (out_size != NULL) *out_size = 0;
  if (data == NULL || size < 12) return NULL;
  if (sfnt_is_ttc(data, size)) {
    /* ttcf: tag(4) version(4) numFonts(4) offsets[numFonts] */
    uint32_t num = be32(data + 8);
    if (index >= num) index = 0;
    if ((uint64_t)12 + (uint64_t)(index + 1) * 4 > (uint64_t)size) return NULL;
    base_off = be32(data + 12 + index * 4);
  }
  /* uint32 加法会绕：base_off 接近 4G 时 base_off+12 回成小值，下面 be16(base+4) 就跳堆外了 */
  if ((uint64_t)base_off + 12 > (uint64_t)size) return NULL;
  base = data + base_off;
  num_tables = be16(base + 4);
  if (num_tables == 0 || num_tables > 64) return NULL;
  if ((uint64_t)base_off + 12 + (uint64_t)num_tables * 16 > size) return NULL;

  dir_size = 12 + num_tables * 16;
  {
    /* 总长用 uint64 累加再封顶：uint32 会被“每张表都接近 4G”的假表项绕回小值，
     * 分配的 out 比实际要拷的小，后面 memmove 堆溢出。 */
    uint64_t total64 = dir_size;
    for (i = 0; i < num_tables; i++) {
      uint32_t l = be32(base + 12 + i * 16 + 12);
      /* 4 字节对齐用 uint64 算：uint32 下 l 接近 UINT32_MAX 时 l+4-(l&3) 会绕回 0 */
      uint64_t la = ((uint64_t)l + 3) & ~(uint64_t)3;
      total64 += la;
      if (total64 > (uint64_t)UINT32_MAX) total64 = (uint64_t)UINT32_MAX; /* 稍后校验会拒掉 */
    }
    if (total64 > (uint64_t)size + (uint64_t)dir_size + (uint64_t)num_tables * (uint64_t)4 + 64u) {
      /* 表内容不可能比源文件还长：假长度，直接拒 */
      return NULL;
    }
    total = (uint32_t)total64;
  }

  out = (uint8_t*)TKMEM_ALLOC(total);
  if (out == NULL) return NULL;

  while (sr * 2 <= num_tables * 16) {
    sr *= 2;
    es++;
  }
  out[0] = base[0];
  out[1] = base[1];
  out[2] = base[2];
  out[3] = base[3];
  out[4] = (uint8_t)((num_tables >> 8) & 0xFF);
  out[5] = (uint8_t)(num_tables & 0xFF);
  out[6] = (uint8_t)((sr >> 8) & 0xFF);
  out[7] = (uint8_t)(sr & 0xFF);
  out[8] = (uint8_t)((es >> 8) & 0xFF);
  out[9] = (uint8_t)(es & 0xFF);
  {
    uint32_t rs = num_tables * 16 - sr;
    out[10] = (uint8_t)((rs >> 8) & 0xFF);
    out[11] = (uint8_t)(rs & 0xFF);
  }

  wpos = dir_size;
  for (i = 0; i < num_tables; i++) {
    const uint8_t* e = base + 12 + i * 16;
    uint32_t toff = be32(e + 8);
    uint32_t len = be32(e + 12);
    uint8_t* rec = out + 12 + i * 16;
    /* TTC 里表偏移是“相对文件开头”的（不是相对 face），所以拷贝时用 data 做基准。
     * 边界用 uint64 算，防 data+toff 指针算术自身溢出。 */
    if ((uint64_t)toff + (uint64_t)len > (uint64_t)size || (uint64_t)wpos + (uint64_t)len > (uint64_t)total) {
      TKMEM_FREE(out);
      return NULL;
    }
    rec[0] = e[0];
    rec[1] = e[1];
    rec[2] = e[2];
    rec[3] = e[3];
    rec[4] = rec[5] = rec[6] = rec[7] = 0; /* checkSum：stb 不校验 */
    rec[8] = (uint8_t)((wpos >> 24) & 0xFF);
    rec[9] = (uint8_t)((wpos >> 16) & 0xFF);
    rec[10] = (uint8_t)((wpos >> 8) & 0xFF);
    rec[11] = (uint8_t)(wpos & 0xFF);
    rec[12] = (uint8_t)((len >> 24) & 0xFF);
    rec[13] = (uint8_t)((len >> 16) & 0xFF);
    rec[14] = (uint8_t)((len >> 8) & 0xFF);
    rec[15] = (uint8_t)(len & 0xFF);
    memmove(out + wpos, data + toff, len);
    wpos += ((len + 3) / 4) * 4;
  }

  if (out_size != NULL) *out_size = wpos;
  return out;
}

/* 读文件（TTC 会抽 face）并建成 font_t。不注册到 font_manager：
   * 它们只作为回退链的成员存在，避免被 AWTK 的资源缓存逻辑卸掉变成野指针。 */
static font_t* load_font_file(const char* name, const char* path, uint32_t face) {
  uint8_t* buf = NULL;
  uint32_t size = 0;
  uint8_t* sfnt = NULL;
  uint32_t sfnt_size = 0;
  font_t* font = NULL;

  if (name == NULL || path == NULL) return NULL;
  {
    int32_t len = 0;
    char* raw = file_read_all(path, &len);
    if (raw == NULL || len <= 0) {
      if (raw != NULL) TKMEM_FREE(raw);
      return NULL;
    }
    buf = (uint8_t*)raw;
    size = (uint32_t)len;
  }
  if (sfnt_is_ttc(buf, size) || face > 0) {
    sfnt = sfnt_extract(buf, size, face, &sfnt_size);
    TKMEM_FREE(buf);
    if (sfnt == NULL) {
      log_warn("piGui: 抽 TTC face 失败：%s\n", path);
      return NULL;
    }
  } else {
    sfnt = buf;
    sfnt_size = size;
  }
  font = create_font_from_data(name, sfnt, sfnt_size);
  if (font == NULL) TKMEM_FREE(sfnt);
  if (font != NULL) {
    /* PIGUI_MEM=1：一张 face 建成后的常驻字节 + 内存，用来看谁吃内存 */
    s_keep_bytes += sfnt_size;
    log_debug("piGui: 读字体 %s <- %s（%u 字节，累计字体数据 %lluKB）\n", name, path,
              (uint32_t)sfnt_size, (unsigned long long)(s_keep_bytes >> 10));
    {
      char tag[80];
      tk_snprintf(tag, sizeof(tag), "建好 %s", name);
      mem_probe(tag);
    }
  }
  return font;
}

/* -------------------------------------------------- 逐字回退（font fallback） */

/*
 * AWTK 一个 font_t 只对应一张 face，缺字形就是空白。这里做一个“链字体”：
 * 同一个字体名下按顺序排多张 face，逐码点挑第一个有字形的来画
 * （用我们自己解析的 cmap 覆盖表判断，避免命中 .notdef 的方框）。
 * 于是“一行里混排 中文(雅黑) + ASCII(Consolas) + 符号(宋体/Seg UI Symbol)”都正常。
 */
#define FB_MAX 14

typedef struct _fb_font_t {
  font_t base;
  font_t* members[FB_MAX]; /* 没读过的成员先为 NULL（slots >= 0 时可以懒加载） */
  font_cov_t* covs[FB_MAX]; /* 可空：空的成员只当“最后试一次”的兜底 */
  int16_t slots[FB_MAX];    /* s_faces 下标，-1 = 只能用 members 里现成的 */
  uint8_t color[FB_MAX];    /* 彩色 emoji 那张：只接 emoji 码点，别抢 ✓ ★ ─ */
  int32_t n;
} fb_font_t;

/* 常驻 face 的登记表：只记路径，读文件推迟到“真要用这张 face”的时候。
   * 两条链（正文/粗体）引用同一路径时共用同一张，不会各读一份。 */
#define FACE_MAX 24
typedef struct _fb_face_t {
  char name[32];
  char path[MAX_PATH + 1];
  uint32_t face;
  font_t* font;
  bool_t failed;
} fb_face_t;

static fb_face_t s_faces[FACE_MAX];
static int32_t s_face_n = 0;

static int32_t face_slot(const char* name, const char* path, uint32_t face) {
  int32_t i = 0;
  if (path == NULL || path[0] == '\0') return -1;
  for (i = 0; i < s_face_n; i++) {
    if (s_faces[i].face == face && tk_str_eq(s_faces[i].path, path)) return i;
  }
  if (s_face_n >= FACE_MAX) return -1;
  i = s_face_n++;
  tk_strncpy(s_faces[i].name, name == NULL ? "piFace" : name, sizeof(s_faces[i].name) - 1);
  tk_strncpy(s_faces[i].path, path, MAX_PATH);
  s_faces[i].face = face;
  s_faces[i].font = NULL;
  s_faces[i].failed = FALSE;
  return i;
}

/* 用到才读：第一次真需要这张 face 时读文件（几十毫秒），之后一直缓存着 */
static font_t* face_get(int32_t slot) {
  if (slot < 0 || slot >= s_face_n) return NULL;
  if (s_faces[slot].font != NULL) return s_faces[slot].font;
  if (s_faces[slot].failed) return NULL;
  s_faces[slot].font = load_font_file(s_faces[slot].name, s_faces[slot].path, s_faces[slot].face);
  if (s_faces[slot].font == NULL) {
    s_faces[slot].failed = TRUE;
    log_warn("piGui: 懒加载字体失败 %s\n", s_faces[slot].path);
  } else {
    log_warn("piGui: 用到才读字体 %s\n", s_faces[slot].path);
  }
  return s_faces[slot].font;
}

static font_t* fb_member_font(fb_font_t* fb, int32_t i) {
  if (fb == NULL || i < 0 || i >= fb->n) return NULL;
  if (fb->members[i] == NULL && fb->slots[i] >= 0) fb->members[i] = face_get(fb->slots[i]);
  return fb->members[i];
}

static font_t* s_fb_fonts[FB_MAX * 2]; /* 链对象，常驻 */
static int32_t s_fb_n = 0;

static bool_t fb_match(font_t* f, const char* name, font_size_t font_size) {
  (void)font_size;
  return (name != NULL && strcmp(name, f->name) == 0);
}

static font_vmetrics_t fb_get_vmetrics(font_t* f, font_size_t font_size) {
  fb_font_t* fb = (fb_font_t*)f;
  font_vmetrics_t v = {font_size, 0, 0, 0, 0, 0};
  int32_t i = 0;
  if (fb == NULL) return v; /* 以前直接读 fb->n：判空前解引用 */
  /* 按链顺序取第一个能用的（链头就是正文/等宽主字体，通常第一个就中） */
  for (i = 0; i < fb->n; i++) {
    font_t* m = fb_member_font(fb, i);
    /* 链里拿 vmetrics：字号到这里已经是“加载器口径的像素”了，直接往下传，不再换算 */
    if (m != NULL) return font_get_vmetrics(m, font_size);
  }
  return v;
}

/* 这个成员能不能画这个码点。彩色 emoji 那张只接 emoji，
 * 否则连 ✓ ★ ─ 这类普通符号也会被抢走。 */
static bool_t fb_member_covers(fb_font_t* fb, int32_t i, uint32_t cp) {
  if (fb->covs[i] == NULL) return FALSE;
  if (!font_cov_has(fb->covs[i], cp)) return FALSE;
  if (fb->color[i] && !ce_accept(cp)) return FALSE;
  return TRUE;
}

/* 第一个能画这个码点的成员下标；-1 = 都没有 */
static int32_t fb_find(fb_font_t* fb, uint32_t cp) {
  if (cp < 0x20 || cp == 0x7f) return -1; /* 控制字符：换行/制表之类，别让字体用 .notdef 画个框 */
  int32_t i = 0;
  for (i = 0; i < fb->n; i++) {
    if (fb->members[i] == NULL && fb->slots[i] < 0) continue; /* 既没加载也不能加载 */
    if (fb_member_covers(fb, i, cp)) return i;
  }
  for (i = 0; i < fb->n; i++) {
    if ((fb->members[i] != NULL || fb->slots[i] >= 0) && fb->covs[i] == NULL) return i;
  }
  return -1;
}

static ret_t fb_get_glyph(font_t* f, wchar_t chr, font_size_t font_size, glyph_t* g) {
  fb_font_t* fb = (fb_font_t*)f;
  int32_t idx;
  font_t* m = NULL;
  if (fb == NULL || g == NULL) return RET_NOT_FOUND; /* 先判空再 fb_find */
  idx = fb_find(fb, (sizeof(wchar_t) <= 2) ? (uint32_t)(uint16_t)chr : (uint32_t)chr);
  if (idx < 0) return RET_NOT_FOUND;
  m = fb_member_font(fb, idx);
  if (m == NULL || m->get_glyph == NULL) return RET_NOT_FOUND;
  /* font_get_glyph 入口已经把 font_size 乘过一次 device_pixel_ratio，
   * 这里必须直接调成员的 m->get_glyph（与 fb_init_glyphs 一致），否则高分屏会乘两次 DPR！ */
  return m->get_glyph(m, chr, font_size, g);
}

/* 码点解码：Windows 上 wchar_t 为 16 位 UTF-16（emoji 是代理对），
 * Linux/macOS 上 wchar_t 为 32 位 UTF-32（不能强转 uint16_t，否则非 BMP emoji 高 16 位被截断） */
static uint32_t fb_next_cp(const wchar_t* str, uint32_t len, uint32_t i, uint32_t* used) {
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

static uint32_t fb_cp_count(const wchar_t* str, uint32_t len) {
  uint32_t i = 0;
  uint32_t n = 0;
  while (i < len) {
    uint32_t used = 1;
    fb_next_cp(str, len, i, &used);
    i += used;
    n++;
  }
  return n;
}

/* 字模位图字节数（按格式算，pitch 为 0 时退回用宽） */
static uint32_t fb_glyph_bytes(const glyph_t* g) {
  uint32_t pitch = g->pitch != 0 ? (uint32_t)g->pitch : (uint32_t)g->w;
  uint32_t bits = pitch * (uint32_t)g->h;
  switch (g->format) {
    case GLYPH_FMT_RGBA:
      return bits * 4;
    case GLYPH_FMT_MONO:
      return (bits + 7) / 8;
    case GLYPH_FMT_ALPHA2:
      return (bits + 3) / 4;
    case GLYPH_FMT_ALPHA4:
      return (bits + 1) / 2;
    default:
      return bits;
  }
}

/* glyphs_t 的 destroy_glyph：释放本链自己拷出来的那份位图 */
static ret_t fb_destroy_glyph(void* g) {
  glyph_t* gg = (glyph_t*)g;
  if (gg != NULL && gg->data != NULL) {
    void* p = (void*)gg->data;
    TKMEM_FREE(p);
  }
  return RET_OK;
}

typedef struct _fb_run {
  uint32_t str_off;
  uint32_t str_len;
  uint32_t nglyphs;
  int32_t member; /* -1 = 链上没人能画这几个字 */
  glyphs_t g;     /* 成员字体给的字模（整形后的） */
} fb_run_t;

/*
 * 逐字回退的主入口（AWTK 新版 font_t 接口：填好调用方给的 glyphs）。
 * 做法：把字符串按“哪个成员能画”切段，每段整段交给那个成员做整形+光栅
 * （这样 HarfBuzz 照常工作，代理对的 emoji 也能正确出字模），最后把各段结
 * 果拼到一起（坐标累加、字符/字模映射表重算、位图拷一份统一释放）。
 */
static int32_t s_glyph_warn = 0;
static int32_t s_glyph_check = 0;

static ret_t fb_init_glyphs(font_t* f, glyphs_t* glyphs, const wchar_t* str, uint32_t len,
                            font_size_t font_size, font_raster_params_t* params) {
  fb_font_t* fb = (fb_font_t*)f;
  font_raster_params_t local;
  font_vmetrics_t vm;
  fb_run_t* runs = NULL;
  uint32_t nr = 0;
  uint32_t ncap = 0;
  uint32_t total = 0;
  uint32_t gi = 0;
  uint32_t i = 0;
  uint32_t k = 0;

  return_value_if_fail(f != NULL && glyphs != NULL && str != NULL && len > 0, RET_BAD_PARAMS);
  /* 量度得在判空之后取：font_get_vmetrics 会进 fb_get_vmetrics 解引用 f */
  vm = font_get_vmetrics(f, font_size);
  /* glyphs_init 内部用的是 wcslen(str)，字符串里要夹了个 0，它会比 len 短；
   * 我们后面按 len 写映射表就会写越界。这里先跟它对齐。 */
  {
    uint32_t z = 0;
    for (; z < len && str[z] != 0; z++) {
    }
    if (z < len) len = z;
  }
  if (len == 0) return RET_BAD_PARAMS;
  if (params == NULL) {
    font_get_raster_params(f, &local);
    params = &local;
  }

  /* 1) 切段 */
  while (i < len) {
    uint32_t start = i;
    uint32_t used = 1;
    uint32_t cp = fb_next_cp(str, len, i, &used);
    int32_t member = fb_find(fb, cp);
    uint32_t j = i + used;
    while (j < len) {
      uint32_t u2 = 1;
      uint32_t c2 = fb_next_cp(str, len, j, &u2);
      if (fb_find(fb, c2) != member) break;
      j += u2;
    }
    if (nr == ncap) {
      fb_run_t* tmp = NULL;
      ncap = ncap == 0 ? 8 : ncap * 2;
      tmp = (fb_run_t*)TKMEM_REALLOC(runs, ncap * sizeof(fb_run_t));
      if (tmp == NULL) {
        TKMEM_FREE(runs);
        return RET_OOM;
      }
      runs = tmp;
    }
    memset(runs + nr, 0, sizeof(fb_run_t));
    runs[nr].str_off = start;
    runs[nr].str_len = j - start;
    runs[nr].member = member;
    nr++;
    i = j;
  }

  /* 2) 每段交给成员字体整形+光栅 */
  for (k = 0; k < nr; k++) {
    fb_run_t* r = runs + k;
    if (r->member >= 0) {
      font_t* m = fb_member_font(fb, r->member);
      if (m == NULL || m->init_glyphs == NULL ||
          m->init_glyphs(m, &(r->g), str + r->str_off, r->str_len, font_size, params) != RET_OK ||
          !(r->g.valid)) {
        if (r->g.valid) glyphs_deinit(&(r->g));
        memset(&(r->g), 0, sizeof(glyphs_t));
        r->member = -1;
      }
    }
    if (r->member >= 0) {
      r->nglyphs = r->g.length;
      total += r->g.length;
    } else {
      r->nglyphs = 0;
      total += fb_cp_count(str + r->str_off, r->str_len);
    }
  }
  if (total == 0) {
    /* 成员字体可能已 init 出 length==0 的 glyphs_t（合法但空）：不收会泄内部数组 */
    for (k = 0; k < nr; k++) {
      if (runs[k].member >= 0) glyphs_deinit(&(runs[k].g));
    }
    TKMEM_FREE(runs);
    return RET_FAIL;
  }

  /* 3) 拼到一起 */
  if (glyphs_init(glyphs, (wchar_t*)str, total, len, TRUE, font_size, &vm) != RET_OK) {
    for (k = 0; k < nr; k++) {
      if (runs[k].member >= 0) glyphs_deinit(&(runs[k].g));
    }
    TKMEM_FREE(runs);
    return RET_FAIL;
  }
  glyphs->font = f;
  glyphs->destroy_glyph = fb_destroy_glyph;

  for (k = 0; k < nr; k++) {
    fb_run_t* r = runs + k;
    uint32_t base = gi;
    if (r->member >= 0) {
      uint32_t j = 0;
      for (j = 0; j < r->g.length && gi < total; j++, gi++) {
        glyph_t* src = r->g.glyphs + j;
        glyph_t* dst = glyphs->glyphs + gi;
        uint32_t bytes = fb_glyph_bytes(src);
        *dst = *src;
        dst->data = NULL;
        dst->next_glyph = NULL; /* 下面统一重新指向合并后的数组 */
        /* glyph_t.x 是相对当前画笔位置的偏移（AWTK 各 loader 都这样），
         * 渲染端自己按 advance 累加，所以这里**不能**再加已排版宽度，
         * 否则每过一个 run（换行、换字体）就整体右移一档。 */
        dst->x = src->x;
        if (src->data != NULL && bytes > 0 && src->w > 0 && src->h > 0) {
          uint8_t* buf = (uint8_t*)TKMEM_ALLOC(bytes);
          if (buf != NULL) {
            memcpy(buf, src->data, bytes);
            dst->data = buf;
          }
        }
        if (r->g.v2l_maps != NULL && glyphs->v2l_maps != NULL) {
          glyphs->v2l_maps[gi] = (int32_t)(r->str_off + r->g.v2l_maps[j]);
        }
      }
      /* next_glyph 是“一个字符多个字模”的链，指针得换到合并后的数组里 */
      for (j = 0; j < r->g.length && (base + j) < gi; j++) {
        glyph_t* src = r->g.glyphs + j;
        if (src->next_glyph != NULL) {
          int32_t delta = (int32_t)(src->next_glyph - r->g.glyphs);
          if (delta >= 0 && delta < (int32_t)r->g.length) {
            glyphs->glyphs[base + j].next_glyph = glyphs->glyphs + base + delta;
          }
        }
      }
      if (r->g.l2v_maps != NULL && glyphs->l2v_maps != NULL) {
        uint32_t c = 0;
        for (; c < r->str_len; c++) {
          int32_t m = r->g.l2v_maps[c];
          if (m >= 0 && (uint32_t)m < r->g.length) glyphs->l2v_maps[r->str_off + c] = base + m;
        }
      }
      glyphs_deinit(&(r->g));
    } else {
      /* 链上没人能画：留个空位（给个 advance，别让后面的字挤到一起） */
      uint32_t c = 0;
      while (c < r->str_len && gi < total) {
        uint32_t used = 1;
        glyph_t* dst = glyphs->glyphs + gi;
        uint32_t cp = fb_next_cp(str + r->str_off, r->str_len, c, &used);
        int16_t adv = (cp < 0x20 || cp == 0x7f) ? (int16_t)0 : (int16_t)(font_size / 2);
        memset(dst, 0, sizeof(glyph_t));
        dst->chr = str[r->str_off + c];
        dst->x = 0;
        dst->advance = adv;
        dst->str_count = (uint16_t)used;
        dst->glyph_count = 1;
        dst->format = GLYPH_FMT_ALPHA;
        dst->bidi_type = FONT_BIDI_TYPE_LTR;
        if (glyphs->v2l_maps != NULL) glyphs->v2l_maps[gi] = (int32_t)(r->str_off + c);
        if (glyphs->l2v_maps != NULL) {
          uint32_t q = 0;
          for (; q < used && (r->str_off + c + q) < len; q++)
            glyphs->l2v_maps[r->str_off + c + q] = (int32_t)gi;
        }
        gi++;
        c += used;
      }
    }
  }
  glyphs->length = gi;

  /* 4) str_count 和映射表归一化。
   * AWTK 的行解析器是按 str_count 走字符串下标的：Σ str_count 必须正好等于 str_length，
   * 否则它会拿越界的下标去查 l2v_maps（只有 str_length 项）——直接崩。
   * 实测确实有成员字体给出错的 str_count（比如 U+02F5 这种修饰字母给成 2），所以这里
   * 按“每个字模占几个 UTF-16 单元”重算一遍，多余的截掉、少了的挂到最后一个字模上。 */
  {
    uint32_t sp = 0;
    uint32_t sum = 0;
    for (i = 0; i < gi; i++) {
      glyph_t* g = glyphs->glyphs + i;
      uint32_t sc = g->str_count;
      /* str_count == 0 会让 AWTK 的行解析器原地不动（index += 0），一直realloc 行号数组，
       * 内存从几百 MB 涨到几个 G 然后崩——实测就是这个（点开某个历史会话必现）。
       * 只有“同一个字符的后续字模”（next_glyph 链上的）才允许 0，其余一律至少占 1 个单元。 */
      if (sc == 0 && g->next_glyph == NULL) {
        sc = 1;
        g->str_count = (uint16_t)sc; /* 必须同步写回：只改局部 sc，g->str_count 仍是 0，
                                        AWTK 行解析器照样死循环 OOM */
      }
      sum += sc;
      if (sp + sc > glyphs->str_length) {
        sc = sp < glyphs->str_length ? glyphs->str_length - sp : 0;
        g->str_count = (uint16_t)sc;
      }
      if (glyphs->v2l_maps != NULL) glyphs->v2l_maps[i] = (int32_t)sp;
      if (glyphs->l2v_maps != NULL) {
        uint32_t q = 0;
        for (; q < sc; q++) glyphs->l2v_maps[sp + q] = (int32_t)i;
      }
      sp += sc;
    }
    if (sp < glyphs->str_length && gi > 0) {
      uint32_t tail = glyphs->str_length - sp;
      glyphs->glyphs[gi - 1].str_count = (uint16_t)(glyphs->glyphs[gi - 1].str_count + tail);
      if (glyphs->l2v_maps != NULL) {
        uint32_t q = 0;
        for (; q < tail; q++) glyphs->l2v_maps[sp + q] = (int32_t)(gi - 1);
      }
      sum += tail;
    } else if (sp > glyphs->str_length) {
      glyphs->length = gi; /* 上面已经逐个夹过，这里不该再超 */
    }
  }

  /* 4.5) 按 AWTK 行解析器的走法走一遍（PIGUI_GLYPH_CHECK=1）：
   *      它按 l2v_maps[index] 取字模、按 str_count 前进；字模取不到（越界）或 str_count=0
   *      都会让它原地打转，一路 realloc 行号数组直到内存爆掉。 */
  if (s_glyph_check) {
    uint32_t index = 0;
    uint32_t guard = 0;
    while (index < glyphs->str_length && guard <= glyphs->str_length + 4) {
      int32_t ri = glyphs->l2v_maps != NULL ? glyphs->l2v_maps[index] : (int32_t)index;
      const glyph_t* g = (ri >= 0 && (uint32_t)ri < glyphs->length) ? (glyphs->glyphs + ri) : NULL;
      if (g == NULL) {
        log_warn("piGui: 自检 l2v[%u]=%d 取不到字模（length=%d）\n", index, ri, (int32_t)glyphs->length);
        break;
      }
      if (g->str_count == 0) {
        log_warn("piGui: 自检 l2v[%u]=%d 的字模 str_count=0（行解析会卡死）\n", index, ri);
        break;
      }
      index += g->str_count;
      guard++;
    }
    if (guard > glyphs->str_length + 4) log_warn("piGui: 自检走不完 str=%d\n", (int32_t)glyphs->str_length);
  }

  /* 5) 只校验：归一化之后还不对就说明别处有问题 */
  {
    uint32_t sum = 0;
    for (i = 0; i < gi; i++) sum += glyphs->glyphs[i].str_count;
    if (sum != glyphs->str_length && s_glyph_warn < 12) {
      sb_t d;
      sb_init(&d);
      for (i = 0; i < gi && i < 20; i++) {
        sb_appendf(&d, " g%u:%04X/sc%u", i, glyphs->glyphs[i].chr, glyphs->glyphs[i].str_count);
      }
      for (k = 0; k < nr && k < 12; k++) {
        sb_appendf(&d, " |r%u m%d off%u len%u ng%u", k, runs[k].member, runs[k].str_off,
                   runs[k].str_len, runs[k].nglyphs);
      }
      s_glyph_warn++;
      log_warn("piGui: 字模映射对不齐 glyph=%d str=%d sum(str_count)=%d nr=%d%s\n", (int32_t)gi,
               (int32_t)glyphs->str_length, (int32_t)sum, nr, sb_str(&d));
      sb_free(&d);
    }
  }
  TKMEM_FREE(runs);
  return RET_OK;
}

static ret_t fb_shrink_cache(font_t* f, uint32_t cache_nr) {
  fb_font_t* fb = (fb_font_t*)f;
  int32_t i = 0;
  for (i = 0; i < fb->n; i++) {
    if (fb->members[i] != NULL) font_shrink_cache(fb->members[i], cache_nr);
  }
  return RET_OK;
}

static ret_t fb_destroy(font_t* f) {
  /* 成员字体不归这里管（进程级常驻），只释放链对象本身 */
  TKMEM_FREE(f);
  return RET_OK;
}

/* 建一个链字体并注册到 font_manager（name 就是样式里用的字体名） */
/* 链成员描述：face 可以先不读，记着路径，真碰到那个码点才读文件 */
typedef struct _fb_src_t {
  const char* name;
  const char* path; /* 可空：空表示 font 已经现成 */
  uint32_t face;
  font_t* font;
  font_cov_t* cov;
  bool_t color;
} fb_src_t;

static font_t* fb_install(const char* name, const fb_src_t* srcs, int32_t n) {
  fb_font_t* fb = NULL;
  int32_t i = 0;
  int32_t k = 0;
  int32_t lazy = 0;
  if (name == NULL || srcs == NULL || n <= 0) return NULL;
  fb = (fb_font_t*)TKMEM_ZALLOC(fb_font_t);
  if (fb == NULL) return NULL;

  fb->base.match = fb_match;
  fb->base.get_glyph = fb_get_glyph;
  fb->base.get_vmetrics = fb_get_vmetrics;
  fb->base.init_glyphs = fb_init_glyphs;
  fb->base.shrink_cache = fb_shrink_cache;
  fb->base.destroy = fb_destroy;
  fb->base.desc = "fallback chain (piGui)";
  tk_strncpy(fb->base.name, name, MAX_PATH);

  for (i = 0; i < n && k < FB_MAX; i++) {
    const fb_src_t* src = srcs + i;
    if (src->font == NULL && (src->path == NULL || src->cov == NULL)) continue;
    fb->covs[k] = src->cov;
    fb->members[k] = src->font;
    fb->color[k] = src->color ? 1 : 0;
    fb->slots[k] = -1;
    if (src->font == NULL) {
      fb->slots[k] = (int16_t)face_slot(src->name, src->path, src->face);
      if (fb->slots[k] < 0) continue;
      lazy++;
    }
    k++;
  }
  fb->n = k;
  if (fb->n == 0) {
    TKMEM_FREE(fb);
    return NULL;
  }
  if (font_manager_add_font(font_manager(), &(fb->base)) != RET_OK) {
    TKMEM_FREE(fb);
    return NULL;
  }
  if (s_fb_n < (int32_t)(sizeof(s_fb_fonts) / sizeof(s_fb_fonts[0]))) {
    s_fb_fonts[s_fb_n++] = &(fb->base);
  }
  log_debug("piGui: 回退链 %s：%d 张 face（其中 %d 张用到才读）\n", name, fb->n, lazy);
  return &(fb->base);
}

/* 在已有链前面加一张 Bold face 做成新链（成员共用同一张 face，不重复读文件） */
static font_t* fb_chain_with_head(const char* name, const char* head_name, const char* head_path,
                                  font_cov_t* hcov, font_t* base) {
  fb_src_t srcs[FB_MAX];
  int32_t n = 0;
  int32_t i = 0;
  memset(srcs, 0, sizeof(srcs));
  if (head_path != NULL && head_path[0] != '\0' && hcov != NULL) {
    srcs[n].name = head_name;
    srcs[n].path = head_path;
    srcs[n].cov = hcov;
    n++;
  }
  if (base != NULL) {
    fb_font_t* fb = (fb_font_t*)base;
    for (i = 0; i < fb->n && n < FB_MAX; i++) {
      srcs[n].font = fb->members[i];
      srcs[n].cov = fb->covs[i];
      srcs[n].color = fb->color[i] ? TRUE : FALSE;
      if (fb->members[i] == NULL && fb->slots[i] >= 0) {
        srcs[n].name = s_faces[fb->slots[i]].name;
        srcs[n].path = s_faces[fb->slots[i]].path;
        srcs[n].face = s_faces[fb->slots[i]].face;
      }
      n++;
    }
  }
  if (n == 0) return NULL;
  return fb_install(name, srcs, n);
}

static void fb_debug_report(void);

const fonts_info_t* fonts_install(const char* res_root) {
  char bundled[MAX_PATH + 1] = {0};
  char bundled_full[MAX_PATH + 1] = {0};
  char ui_path[MAX_PATH + 1] = {0};
  char mono_path[MAX_PATH + 1] = {0};
  char monocjk_path[MAX_PATH + 1] = {0};
  char sym_path[MAX_PATH + 1] = {0};
  char cemoji_path[MAX_PATH + 1] = {0};
  font_t* ui = NULL;
  font_t* mono = NULL; /* 这两张先读（几乎所有文字都要） */
  font_t* chain_def = NULL;
  font_t* chain_mono = NULL;
  int32_t text_total = cp_count(s_probe_text);
  int64_t t0 = now_ms();
  bool_t no_chain = FALSE;
  {
    /* env_get 返新串：以前只判 NULL 不释放，启动就泄两份 */
    char* e1 = env_get("PIGUI_NO_FALLBACK");
    char* e2 = env_get("PIGUI_GLYPH_CHECK");
    no_chain = (e1 != NULL);
    s_glyph_check = (e2 != NULL) ? 1 : 0;
    if (e1 != NULL) TKMEM_FREE(e1);
    if (e2 != NULL) TKMEM_FREE(e2);
  }

  if (g_installed) return &g_info;
  g_installed = TRUE;

  tk_strncpy(g_info.ui_name, "default", sizeof(g_info.ui_name) - 1);
  tk_strncpy(g_info.mono_name, "mono", sizeof(g_info.mono_name) - 1);
  g_info.sym_name[0] = '\0';
  g_info.mono_cjk_name[0] = '\0';

  if (res_root != NULL) {
    tk_snprintf(bundled, sizeof(bundled), "%s/assets/default/raw/fonts/default.ttf", res_root);
    tk_snprintf(bundled_full, sizeof(bundled_full), "%s/assets/default/raw/fonts/default_full.ttf",
                res_root);
    tk_snprintf(cemoji_path, sizeof(cemoji_path), "%s/assets/default/raw/fonts/twemoji.ttf",
                res_root);
  }

  /* 1) 正文：系统的微软雅黑（找不到就试别的系统 CJK，再不行用 AWTK 内置） */
  if (find_first(s_ui_candidates, (uint32_t)(sizeof(s_ui_candidates) / sizeof(s_ui_candidates[0])),
                 ui_path, sizeof(ui_path)) != NULL) {
    ui = load_font_file("piUi", ui_path, 0);
  }
  if (ui == NULL && file_exists(bundled_full)) {
    ui = load_font_file("piUi", bundled_full, 0);
    tk_strncpy(ui_path, bundled_full, MAX_PATH);
    log_warn("piGui: 没找到可用的系统正文字体，用内置字体\n");
  }
  if (ui != NULL) {
    g_info.ui_installed = TRUE;
    tk_strncpy(g_info.ui_file, ui_path, MAX_PATH);
    log_warn("piGui: 正文字体 %s\n", ui_path);
  }

  /* 2) 等宽（代码块） */
  if (find_first(s_mono_candidates, (uint32_t)(sizeof(s_mono_candidates) / sizeof(s_mono_candidates[0])),
                 mono_path, sizeof(mono_path)) != NULL) {
    mono = load_font_file("piMono", mono_path, 0);
  }
  if (mono == NULL && file_exists(bundled_full)) {
    mono = load_font_file("piMono", bundled_full, 0);
    tk_strncpy(mono_path, bundled_full, MAX_PATH);
  }

  /* 3) 等宽 + 中日韩（代码块里的中文/制表符） */
  {
    int32_t total = cp_count(s_probe_mono);
    int32_t best =
        pick_best(s_monocjk_candidates,
                  (uint32_t)(sizeof(s_monocjk_candidates) / sizeof(s_monocjk_candidates[0])),
                  s_probe_mono, TRUE, monocjk_path, sizeof(monocjk_path), 0);
    if (best >= total && monocjk_path[0] != '\0') {
      /* 代码块里真出现中文/制表符才读（宋体 18MB） */
    } else {
      monocjk_path[0] = '\0';
      log_debug("piGui: 没找到既等宽又含中日韩的字体（最好的覆盖 %d/%d）\n", best, total);
    }
  }

  /* 4) 符号字体：只要它能补上正文字体画不出的符号就要（不要求整体更全） */
  {
    int32_t total = cp_count(s_probe_sym);
    char ui_for_cov[MAX_PATH + 1] = {0};
    font_cov_t* base = NULL;
    int32_t best_gain = 0;
    int32_t mine = 0;

    tk_strncpy(ui_for_cov, ui != NULL ? ui_path : bundled, MAX_PATH);
    base = font_cov_open(ui_for_cov);
    mine = base != NULL ? font_cov_covered(base, s_probe_sym) : 0;

    /* 在候选里按“能补多少个”选 */
    {
      const char* dirs[4];
      char local[MAX_PATH + 1] = {0};
      int32_t ndirs = font_dirs(dirs, local, sizeof(local));
      uint32_t d = 0;
      uint32_t i = 0;
      for (d = 0; d < (uint32_t)ndirs; d++) {
        for (i = 0; i < (uint32_t)(sizeof(s_sym_candidates) / sizeof(s_sym_candidates[0])); i++) {
          char path[MAX_PATH + 1] = {0};
          font_cov_t* fc = NULL;
          int32_t gain = 0;
          if (dir_for(dirs[d], s_sym_candidates[i], path, sizeof(path)) == NULL) continue;
          if (!file_small_enough(path, SYM_MAX_BYTES)) continue;
          fc = font_cov_open(path);
          if (fc == NULL) continue;
          gain = cov_gain(fc, base, s_probe_sym);
          font_cov_close(fc);
          if (gain > best_gain) {
            best_gain = gain;
            tk_strncpy(sym_path, path, MAX_PATH);
          }
        }
      }
      if (base != NULL) font_cov_close(base);
    }

    if (best_gain > 0 && sym_path[0] != '\0') {
      log_warn("piGui: 正文字体缺 %d/%d 个符号，补上符号字体 %s（用到才读）\n", total - mine, total,
               sym_path);
    } else {
      sym_path[0] = '\0';
    }
  }

  /* 覆盖表（成员顺序要和上面一致） */
  g_cov_ui = cov_open_keep(ui != NULL ? ui_path : bundled);
  g_cov_mono = mono != NULL ? cov_open_keep(mono_path) : NULL;
  g_mono_cjk = monocjk_path[0] != '\0' ? cov_open_keep(monocjk_path) : NULL;
  g_cov_sym = sym_path[0] != '\0' ? cov_open_keep(sym_path) : NULL;
  cov_add(g_cov_ui);
  cov_add(g_cov_mono);
  cov_add(g_mono_cjk);
  cov_add(g_cov_sym);

  /* 5) 再补 1~2 个“补缺”字体：能补上整条链都画不出来的字符才要 */
  char extra_path[3][MAX_PATH + 1];
  font_cov_t* extra_cov[3];
  int32_t n_extra = 0;
  char emoji_path[MAX_PATH + 1] = {0};
  font_cov_t* union_covs[FB_MAX];
  int32_t n_union = 0;
  char used[8][MAX_PATH + 1];
  int32_t n_used = 0;
  {
    int32_t k = 0;
    union_covs[n_union++] = g_cov_ui;
    if (g_cov_mono != NULL && n_union < FB_MAX) union_covs[n_union++] = g_cov_mono;
    if (g_mono_cjk != NULL && n_union < FB_MAX) union_covs[n_union++] = g_mono_cjk;
    if (g_cov_sym != NULL && n_union < FB_MAX) union_covs[n_union++] = g_cov_sym;
    if (ui_path[0] != '\0' && n_used < 8) tk_strncpy(used[n_used++], ui_path, MAX_PATH);
    if (mono_path[0] != '\0' && n_used < 8) tk_strncpy(used[n_used++], mono_path, MAX_PATH);
    if (monocjk_path[0] != '\0' && n_used < 8) tk_strncpy(used[n_used++], monocjk_path, MAX_PATH);
    if (sym_path[0] != '\0' && n_used < 8) tk_strncpy(used[n_used++], sym_path, MAX_PATH);

    for (k = 0; k < 3; k++) {
      const char* dirs[4];
      char local[MAX_PATH + 1] = {0};
      int32_t ndirs = font_dirs(dirs, local, sizeof(local));
      int32_t best_gain = 0;
      char best_path[MAX_PATH + 1] = {0};
      uint32_t d = 0;
      uint32_t i = 0;
      int32_t j = 0;
      for (d = 0; d < (uint32_t)ndirs; d++) {
        for (i = 0; i < (uint32_t)(sizeof(s_more_candidates) / sizeof(s_more_candidates[0])); i++) {
          char path[MAX_PATH + 1] = {0};
          font_cov_t* fc = NULL;
          int32_t gain = 0;
          bool_t dup = FALSE;
          if (dir_for(dirs[d], s_more_candidates[i], path, sizeof(path)) == NULL) continue;
          for (j = 0; j < n_used; j++) {
            if (tk_str_eq(path, used[j])) {
              dup = TRUE;
              break;
            }
          }
          if (dup) continue;
          fc = font_cov_open(path);
          if (fc == NULL) continue;
          gain = cov_gain_union(fc, union_covs, n_union, s_probe_text) +
                 cov_gain_union(fc, union_covs, n_union, s_probe_sym) +
                 cov_gain_union(fc, union_covs, n_union, s_probe_more);
          font_cov_close(fc);
          if (gain > best_gain) {
            best_gain = gain;
            tk_strncpy(best_path, path, MAX_PATH);
          }
        }
      }
      if (best_gain < 3 || best_path[0] == '\0') break;
      /* 只补缺字形的那几张（比如 Noto 可变字体 18MB）：真碰到才读 */
      extra_cov[n_extra] = cov_open_keep(best_path);
      tk_strncpy(extra_path[n_extra], best_path, MAX_PATH);
      cov_add(extra_cov[k]);
      if (n_union < FB_MAX && extra_cov[n_extra] != NULL) union_covs[n_union++] = extra_cov[n_extra];
      if (n_used < 8) tk_strncpy(used[n_used++], best_path, MAX_PATH);
      n_extra++;
      log_warn("piGui: 补入回退字体 %s（能补 %d 个字符，用到才读）\n", best_path, best_gain);
    }
  }

  /* 6）emoji：整条链都画不出的非 BMP 字符，靠专门的 emoji 字体
   *    （先求“能黑白画出”，颜色靠 COLR/CPAL 那套后面再说） */
  if (!no_chain) {
    const char* dirs[4];
    char local[MAX_PATH + 1] = {0};
    int32_t ndirs = font_dirs(dirs, local, sizeof(local));
    int32_t best_gain = 0;
    char best_path[MAX_PATH + 1] = {0};
    uint32_t d = 0;
    uint32_t i = 0;
    int32_t j = 0;
    for (d = 0; d < (uint32_t)ndirs && best_gain < 12; d++) {
      for (i = 0; i < (uint32_t)(sizeof(s_emoji_candidates) / sizeof(s_emoji_candidates[0])); i++) {
        char path[MAX_PATH + 1] = {0};
        font_cov_t* fc = NULL;
        int32_t gain = 0;
        bool_t dup = FALSE;
        if (dir_for(dirs[d], s_emoji_candidates[i], path, sizeof(path)) == NULL) continue;
        for (j = 0; j < n_used; j++) {
          if (tk_str_eq(path, used[j])) {
            dup = TRUE;
            break;
          }
        }
        if (dup) continue;
        fc = font_cov_open(path);
        if (fc == NULL) continue;
        gain = cov_gain_union(fc, union_covs, n_union, s_probe_emoji);
        font_cov_close(fc);
        if (gain > best_gain) {
          best_gain = gain;
          tk_strncpy(best_path, path, MAX_PATH);
        }
      }
    }
    if (best_gain >= 3 && best_path[0] != '\0') {
      g_cov_emoji = cov_open_keep(best_path);
      if (g_cov_emoji != NULL) {
        tk_strncpy(emoji_path, best_path, MAX_PATH);
        tk_strncpy(g_info.emoji_file, best_path, MAX_PATH);
        cov_add(g_cov_emoji);
        if (n_union < FB_MAX) union_covs[n_union++] = g_cov_emoji;
        log_warn("piGui: 补上 emoji 字体 %s（能补 %d 个，用到才读）\n", best_path, best_gain);
      }
    }
  }

  /* 6b）彩色 emoji：res 里那张 COLRv0 字体（twemoji）。
   *     要放在第 6 步后面，否则它的 cmap 会先填进并集，导致黑白 emoji
   *     字体“没用了”而不装，非 emoji 的 BMP 外字符就没字形了。 */
  font_t* cemoji = NULL;
  font_cov_t* cemoji_cov = NULL;
  char* e_noemoji = env_get("PIGUI_NO_COLOR_EMOJI");
  bool_t no_emoji = (e_noemoji != NULL);
  if (e_noemoji != NULL) TKMEM_FREE(e_noemoji);
  if (!no_chain && ce_supported() && !no_emoji &&
      ce_init(cemoji_path)) {
    cemoji = ce_font();
    cemoji_cov = ce_cov();
    cov_add(cemoji_cov);
    if (cemoji_cov != NULL && n_union < FB_MAX) union_covs[n_union++] = cemoji_cov;
  }

  if (no_chain) {
    /* A/B 用：不做回退链，直接把成员注册成样式名（老行为） */
    if (ui != NULL) font_manager_add_font(font_manager(), ui);
    if (mono != NULL) font_manager_add_font(font_manager(), mono);
    tk_strncpy(g_info.ui_name, "default", sizeof(g_info.ui_name) - 1);
    log_warn("piGui: 已按 PIGUI_NO_FALLBACK 关闭逐字回退\n");
  } else {
    char extra_nm[3][32] = {{0}};
    int32_t ek = 0;
    for (ek = 0; ek < 3; ek++) tk_snprintf(extra_nm[ek], sizeof(extra_nm[ek]), "piExtra%d", ek);

    /* 正文链：雅黑 -> 符号 -> 等宽中文 -> 等宽（前面的没有才用后面的） */
    {
      fb_src_t srcs[FB_MAX];
      int32_t n = 0;
      int32_t k = 0;
      memset(srcs, 0, sizeof(srcs));
      srcs[n].name = "piUi";
      srcs[n].font = ui;
      srcs[n].cov = g_cov_ui;
      n++;
      if (sym_path[0] != '\0') {
        srcs[n].name = "piSym";
        srcs[n].path = sym_path;
        srcs[n].cov = g_cov_sym;
        n++;
      }
      if (monocjk_path[0] != '\0') {
        srcs[n].name = "piMonoCjk";
        srcs[n].path = monocjk_path;
        srcs[n].cov = g_mono_cjk;
        n++;
      }
      if (mono != NULL) {
        srcs[n].name = "piMono";
        srcs[n].font = mono;
        srcs[n].cov = g_cov_mono;
        n++;
      }
      for (k = 0; k < n_extra && n < FB_MAX; k++) {
        if (extra_cov[k] == NULL) continue;
        srcs[n].name = extra_nm[k];
        srcs[n].path = extra_path[k];
        srcs[n].cov = extra_cov[k];
        n++;
      }
      if (cemoji != NULL && n < FB_MAX) {
        srcs[n].font = cemoji;
        srcs[n].cov = cemoji_cov;
        srcs[n].color = TRUE;
        n++;
      }
      if (g_cov_emoji != NULL && n < FB_MAX) {
        srcs[n].name = "piEmoji";
        srcs[n].path = emoji_path;
        srcs[n].cov = g_cov_emoji;
        n++;
      }
      chain_def = fb_install("default", srcs, n);
      if (chain_def == NULL) {
        if (ui != NULL) font_manager_add_font(font_manager(), ui);
        log_warn("piGui: 正文回退链创建失败，只用正文字体\n");
      }
    }
    /* 代码链：Consolas -> 等宽中文 -> 正文字体 */
    {
      fb_src_t srcs[FB_MAX];
      int32_t n = 0;
      int32_t k = 0;
      memset(srcs, 0, sizeof(srcs));
      srcs[n].name = "piMono";
      srcs[n].font = mono != NULL ? mono : ui;
      srcs[n].cov = mono != NULL ? g_cov_mono : g_cov_ui;
      n++;
      if (monocjk_path[0] != '\0') {
        srcs[n].name = "piMonoCjk";
        srcs[n].path = monocjk_path;
        srcs[n].cov = g_mono_cjk;
        n++;
      }
      if (sym_path[0] != '\0') {
        srcs[n].name = "piSym";
        srcs[n].path = sym_path;
        srcs[n].cov = g_cov_sym;
        n++;
      }
      if (ui != NULL && mono != NULL) {
        srcs[n].name = "piUi";
        srcs[n].font = ui;
        srcs[n].cov = g_cov_ui;
        n++;
      }
      for (k = 0; k < n_extra && n < FB_MAX; k++) {
        if (extra_cov[k] == NULL) continue;
        srcs[n].name = extra_nm[k];
        srcs[n].path = extra_path[k];
        srcs[n].cov = extra_cov[k];
        n++;
      }
      if (cemoji != NULL && n < FB_MAX) {
        srcs[n].font = cemoji;
        srcs[n].cov = cemoji_cov;
        srcs[n].color = TRUE;
        n++;
      }
      if (g_cov_emoji != NULL && n < FB_MAX) {
        srcs[n].name = "piEmoji";
        srcs[n].path = emoji_path;
        srcs[n].cov = g_cov_emoji;
        n++;
      }
      chain_mono = fb_install("mono", srcs, n);
      if (chain_mono == NULL) {
        log_warn("piGui: 代码回退链创建失败\n");
      }
    }

    /* 粗体链：前面挂真 Bold face（雅黑粗体 / Consolas Bold…），后面接同一条链的全部成员，
     * 所以粗体里出现没粗体版的字形（emoji、生僻符号）也不会缺字。
     * 一张 Bold face 都找不到时，链内容和普通链一样 —— 样式里照旧写 default_bold，不会画不出。
     * Bold face 也走懒加载：界面里第一次真画粗体才读（雅黑粗体 17MB）。 */
    {
      char bpath[MAX_PATH + 1] = {0};
      char mbpath[MAX_PATH + 1] = {0};
      font_cov_t* bcov = NULL;
      font_cov_t* bmcov = NULL;
      int32_t total = cp_count(s_probe_text);
      int32_t total_m = cp_count(s_probe_bold_mono);
      int32_t best =
          pick_best(s_bold_candidates, (uint32_t)(sizeof(s_bold_candidates) / sizeof(s_bold_candidates[0])),
                    s_probe_text, FALSE, bpath, sizeof(bpath), 0);
      /* 不用“全覆盖”：粗体 face 少几个生僻字形很正常，缺的交给链上后面的成员 */
      if (best * 100 >= total * 95 && bpath[0] != '\0') {
        bcov = cov_open_keep(bpath);
        if (bcov == NULL) bpath[0] = '\0';
      } else {
        bpath[0] = '\0';
        log_debug("piGui: 没找到正文的 Bold face（%d/%d），粗体只能不加粗\n", best, total);
      }
      best = pick_best(s_bold_mono_candidates,
                       (uint32_t)(sizeof(s_bold_mono_candidates) / sizeof(s_bold_mono_candidates[0])),
                       s_probe_bold_mono, TRUE, mbpath, sizeof(mbpath), 0);
      if (best >= total_m && mbpath[0] != '\0') {
        bmcov = cov_open_keep(mbpath);
        if (bmcov == NULL) mbpath[0] = '\0';
      } else {
        mbpath[0] = '\0';
      }
      if (fb_chain_with_head("default_bold", "piBoldUi", bpath, bcov, chain_def) == NULL &&
          chain_def != NULL) {
        fb_chain_with_head("default_bold", NULL, NULL, NULL, chain_def);
      }
      if (fb_chain_with_head("mono_bold", "piBoldMono", mbpath, bmcov,
                             chain_mono != NULL ? chain_mono : chain_def) == NULL &&
          chain_def != NULL) {
        fb_chain_with_head("mono_bold", NULL, NULL, NULL, chain_def);
      }
      tk_strncpy(g_info.bold_name, "default_bold", sizeof(g_info.bold_name) - 1);
      tk_strncpy(g_info.bold_mono_name, "mono_bold", sizeof(g_info.bold_mono_name) - 1);
      tk_strncpy(g_info.bold_file, bpath, MAX_PATH);
      tk_strncpy(g_info.bold_mono_file, mbpath, MAX_PATH);
      g_info.has_bold = bpath[0] != '\0';
      if (bpath[0] != '\0') log_warn("piGui: 粗体字体 %s（用到才读）\n", bpath);
    }
    tk_strncpy(g_info.ui_name, "default", sizeof(g_info.ui_name) - 1);
    tk_strncpy(g_info.mono_name, "mono", sizeof(g_info.mono_name) - 1);
  }

  if (monocjk_path[0] != '\0')
    tk_strncpy(g_info.mono_cjk_name, "piMonoCjk", sizeof(g_info.mono_cjk_name) - 1);
  if (sym_path[0] != '\0') tk_strncpy(g_info.sym_name, "piSym", sizeof(g_info.sym_name) - 1);
  if (emoji_path[0] != '\0') tk_strncpy(g_info.emoji_name, "piEmoji", sizeof(g_info.emoji_name) - 1);
  if (cemoji != NULL)
    tk_strncpy(g_info.color_name, CE_EMOJI_NAME, sizeof(g_info.color_name) - 1);

  g_info.bundled_cov = g_cov_ui != NULL ? font_cov_covered(g_cov_ui, s_probe_text) : 0;
  /* 常驻的覆盖表压缩成小区间表，放掉整份字体文件字节（一张 CJK 字体 18MB 级别）。
   * 彩色 emoji 那张不压：它还要按 cmap 取字形画彩色图。 */
  {
    int32_t i = 0;
    uint64_t before = 0;
    uint64_t after = 0;
    for (i = 0; i < g_all_n; i++) {
      if (g_all_cov[i] == NULL || g_all_cov[i] == ce_cov()) continue;
      before += g_all_cov[i]->size;
      font_cov_shrink(g_all_cov[i]);
    }
    for (i = 0; i < g_all_n; i++) {
      if (g_all_cov[i] == NULL) continue;
      after += (uint64_t)g_all_cov[i]->nrange * 8;
    }
    log_debug("piGui: 覆盖表压缩 %lluKB -> %lluKB\n", (unsigned long long)(before >> 10),
              (unsigned long long)(after >> 10));
  }
  fb_debug_report();
  g_info.ui_cov = g_info.bundled_cov;
  g_info.ui_total = text_total;

  tk_strncpy(g_info.mono_file, mono != NULL ? mono_path : "", MAX_PATH);
  tk_strncpy(g_info.mono_cjk_file, monocjk_path, MAX_PATH);
  tk_strncpy(g_info.sym_file, sym_path, MAX_PATH);

  log_debug("piGui: 字体就绪（用时 %lldms）正文=%s 等宽=%s 等宽CJK=%s 符号=%s emoji=%s 彩色=%s 回退=%s\n",
            (long long)(now_ms() - t0), ui != NULL ? ui_path : "-",
            mono != NULL ? mono_path : "-", monocjk_path[0] != '\0' ? monocjk_path : "-",
            sym_path[0] != '\0' ? sym_path : "-", emoji_path[0] != '\0' ? emoji_path : "-",
            cemoji != NULL ? ce_file() : "-", no_chain ? "关" : "开");

  return &g_info;
}

const fonts_info_t* fonts_info(void) {
  return &g_info;
}

const char* fonts_ui_font(void) {
  return g_info.ui_name[0] != '\0' ? g_info.ui_name : "default";
}

const char* fonts_sym_font(void) {
  return g_info.sym_name[0] != '\0' ? g_info.sym_name : NULL;
}

const char* fonts_mono_cjk_font(void) {
  return g_info.mono_cjk_name[0] != '\0' ? g_info.mono_cjk_name : NULL;
}

bool_t fonts_ui_covers(const char* utf8) {
  if (g_cov_ui == NULL) return TRUE;
  return font_cov_missing(g_cov_ui, utf8) == 0 ? TRUE : FALSE;
}

bool_t fonts_sym_covers(const char* utf8) {
  if (g_cov_sym == NULL) return FALSE;
  return font_cov_missing(g_cov_sym, utf8) == 0 ? TRUE : FALSE;
}

bool_t fonts_mono_covers(const char* utf8) {
  if (g_cov_mono == NULL) return TRUE;
  return font_cov_missing(g_cov_mono, utf8) == 0 ? TRUE : FALSE;
}

bool_t fonts_text_covers(const char* utf8) {
  if (utf8 == NULL) return TRUE;
  if (g_cov_ui == NULL && g_cov_sym == NULL && g_cov_mono == NULL) return TRUE;
  {
    const char* p = utf8;
    while (*p != '\0') {
      int32_t adv = 1;
      uint32_t cp = next_cp(p, &adv);
      p += adv;
      if (cp == 0 || cp == 0xFFFD) continue;
      if (cp < 0x20) continue;
      if (cp == 0xFE0F || cp == 0xFE0E || cp == 0x200D) continue; /* 变体选择符/零宽连接符 */
      if ((g_cov_ui != NULL && font_cov_has(g_cov_ui, cp)) || (g_cov_mono != NULL && font_cov_has(g_cov_mono, cp)) ||
          (g_cov_sym != NULL && font_cov_has(g_cov_sym, cp))) {
        continue;
      }
      return FALSE;
    }
  }
  return TRUE;
}

/* 开发用：把每条链对几个代表码点选中哪张 face 打出来，证明逐字回退真的在走 */
static void fb_debug_report(void) {
  /* 一条混排样本，跑完整的“切段 -> 成员整形 -> 合并”流程，看每个字模是不是真出了位图。
   * 注意：这会真的把链上每张 face 读进来，所以只在 PIGUI_FONT_DEBUG=1 时跑，
   * 否则“用到才读”就白做了（启动就把所有字体读光）。 */
  {
    char* e = env_get("PIGUI_FONT_DEBUG");
    bool_t on = (e != NULL);
    if (e != NULL) TKMEM_FREE(e);
    if (!on) return;
  }
  static const wchar_t s_w[] = {0x4E2D, L' ',  0x2713, L' ',  0x2605, L' ',
                                0x2500, L' ',  0x2460, L' ',  0xD83D, 0xDE00, 0}; /* 中 ✓ ★ ─ ① 😀 */
  int32_t c = 0;
  for (c = 0; c < s_fb_n; c++) {
    fb_font_t* fb = (fb_font_t*)s_fb_fonts[c];
    glyphs_t* gl = NULL;
    uint32_t i = 0;
    if (fb == NULL) continue;
    gl = font_create_glyphs(&(fb->base), s_w, (uint32_t)wcslen(s_w), TK_DEFAULT_FONT_SIZE, NULL);
    if (gl == NULL) {
      log_debug("piGui: 链 %s 出字模失败\n", fb->base.name);
      continue;
    }
    log_debug("piGui: 链 %s 整形出 %u 个字模：", fb->base.name, gl->length);
    for (i = 0; i < gl->length; i++) {
      const glyph_t* g = glyphs_get(gl, i);
      if (g == NULL) continue;
      log_debug(" U+%04X %dx%d adv=%d fmt=%d pitch=%d %s", (uint32_t)(uint16_t)g->chr, g->w, g->h,
                (int32_t)g->advance, (int)g->format, (int)g->pitch, g->data != NULL ? "有位图" : "空");
    }
    log_debug("\n 宽=%dpx ascent=%d descent=%d\n", (int32_t)glyphs_measure(gl, 0, gl->length),
              glyphs_get_font_ascent(gl), gl->descent); /* AWTK 没 physical_font_descent，直接读字段 */
    glyphs_destroy(gl);
  }
}
void fonts_probe(const char* text) {
  const char* p = NULL;
  if (text == NULL || text[0] == '\0') return;
  log_warn("piGui: 字体覆盖探测（chain = 整条回退链）：\n");
  p = text;
  while (*p != '\0') {
    int32_t adv = 1;
    int32_t i = 0;
    int32_t any = 0;
    uint32_t cp = next_cp(p, &adv);
    for (i = 0; i < g_all_n; i++) {
      if (g_all_cov[i] != NULL && font_cov_has(g_all_cov[i], cp)) any = 1;
    }
    log_warn("  U+%04X '%.*s' ui=%d mono=%d sym=%d monoCJK=%d chain=%d\n", cp, adv, p,
             g_cov_ui != NULL ? (int32_t)font_cov_has(g_cov_ui, cp) : -1,
             g_cov_mono != NULL ? (int32_t)font_cov_has(g_cov_mono, cp) : -1,
             g_cov_sym != NULL ? (int32_t)font_cov_has(g_cov_sym, cp) : -1,
             g_mono_cjk != NULL ? (int32_t)font_cov_has(g_mono_cjk, cp) : -1, any);
    p += adv;
  }
}

void fonts_sanitize(const char* in, sb_t* out) {
  const char* p = in;
  int32_t dropped = 0;
  int32_t bad_utf8 = 0;
  uint32_t first_drop = 0;
  int32_t off = 0;
  int32_t first_off = -1;
  if (in == NULL || out == NULL) return;
  while (*p != '\0') {
    int32_t adv = 1;
    uint32_t cp = next_cp(p, &adv);
    if (cp == 0xFFFD) {
      p += adv;
      off += adv;
      dropped++;
      bad_utf8++;
      if (first_off < 0) first_off = off;
      continue;
    }
    if (cp == 0xFE0F || cp == 0xFE0E || cp == 0x200D) {
      p += adv;
      off += adv;
      continue;
    }
    if (cp < 0x20 || cov_union_has(cp)) {
      sb_append_n(out, p, (size_t)adv);
      p += adv;
      off += adv;
      continue;
    }
    if (first_drop == 0) first_drop = cp;
    if (first_off < 0) first_off = off;
    dropped++;
    p += adv;
    off += adv;
  }
  if (dropped > 0) {
    /* 带上下文方便定位：是哪段文字里有脏东西 */
    char ctx[120];
    int32_t i = 0;
    int32_t start = first_off < 0 ? 0 : first_off; /* 以前恒为 0：上下文永远从串头打，定位不到出事那段 */
    const char* q = in;
    int32_t pos = 0;
    ctx[0] = '\0';
    while (*q != '\0' && pos < start) {
      q++;
      pos++;
    }
    /* 手写转义，方便定位 */
    {
      char* w = ctx;
      while (*q != '\0' && w < ctx + (int32_t)sizeof(ctx) - 6) {
        unsigned char c = (unsigned char)*q;
        if (c >= 0x20 && c < 0x7F) {
          *w++ = (char)c;
        } else {
          static const char* hex = "0123456789abcdef";
          *w++ = '\\';
          *w++ = 'x';
          *w++ = hex[(c >> 4) & 0xF];
          *w++ = hex[c & 0xF];
        }
        q++;
      }
      *w = '\0';
    }
    log_debug("piGui: 隐藏了 %d 个字符（非法 UTF8=%d 首个缺字=U+%04X 位置=%d）上下文=[%s]\n", dropped,
              bad_utf8, first_drop, first_off, ctx);
  }
}
