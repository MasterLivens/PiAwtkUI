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
#include "font_loader/font_loader_stb.h"
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ cmap 解析 */

static uint16_t be16(const uint8_t* p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

struct _font_cov {
  uint8_t* data;
  uint32_t size;
  const uint8_t* end;
  const uint8_t* fmt0;
  const uint8_t* fmt2;
  const uint8_t* fmt4;
  const uint8_t* fmt6;
  const uint8_t* fmt12;
  bool_t unknown; /* 没解析出任何 cmap：当作“都能画”，免得把好字删掉 */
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
    if (rel + off + len > end || len == 0) return NULL;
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
    /* TTC 集合：取第一个字体（stb_truetype 也是取 index 0） */
    uint32_t off = be32(data + 12);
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
  if (raw == NULL || len < 16) return NULL;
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
  return s[6 + cp] != 0;
}

/* 取码点的 glyph id（只支持 format 4 / 12，其余格式不做度量推断） */
static uint32_t cov_gid(font_cov_t* fc, uint32_t cp) {
  if (fc->fmt12 != NULL) {
    const uint8_t* s = fc->fmt12;
    uint32_t n = be32(s + 12);
    uint32_t lo = 0;
    uint32_t hi = n;
    while (lo < hi) {
      uint32_t mid = lo + (hi - lo) / 2;
      const uint8_t* g = s + 16 + mid * 12;
      uint32_t start = be32(g);
      uint32_t endCp = be32(g + 4);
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
    uint32_t segx2 = be16(s + 6);
    uint32_t seg = segx2 / 2;
    const uint8_t* ends = s + 14;
    const uint8_t* starts = ends + segx2 + 2;
    const uint8_t* deltas = starts + segx2;
    const uint8_t* ranges = deltas + segx2;
    uint32_t lo = 0;
    uint32_t hi = seg;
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

static const char* s_probe_cjk = "的一是了我不人在这个有他上们来到时地对为子中你说生国年";

/* 代码块想要“既等宽又能写中文”的字体 */
static const char* s_probe_mono =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 +-*/=(){}[]<>;,.:!?\"'`#$%&@|\\^~"
    "的一是了我不人在这个有他上们来到时地对为子中你说生国年";

/* 字体候选（都是“运行时从系统目录读”，仓库里不分发任何字体文件） */

/* 正文（UI）：优先系统微软雅黑 */
static const char* s_ui_candidates[] = {
  "msyh.ttc", "msyh.ttf", "NotoSansSC-VF.ttf", "NotoSansSC-Regular.otf", "SourceHanSansSC-Regular.otf",
  "Deng.ttf", "simhei.ttf", "msjh.ttc", "simsun.ttc", "PingFangSC-Regular.otf",
};

/* 代码块：等宽 */
static const char* s_mono_candidates[] = {
  "CascadiaCode.ttf", "CascadiaMono.ttf", "consola.ttf", "cour.ttf", "mono.ttf",
};

/* 代码块里出现中日韩时用的“等宽 + 中日韩” */
static const char* s_monocjk_candidates[] = {
  "NotoSansMonoCJKsc-Regular.otf", "NotoSansMonoCJKtc-Regular.otf", "msjh.ttc", "mingliub.ttc",
  "simsun.ttc", "Deng.ttf", "simhei.ttf", "simkai.ttf",
};

/* 符号（✓ ★ ● ▸ 这类）：小文件优先，别把几十 MB 的 CJK 正文集当符号字体 */
static const char* s_sym_candidates[] = {
  "segsym.ttf", "SegoeIcons.ttf", "segmdl2.ttf", "arialuni.ttf", "micross.ttf",
};

static fonts_info_t g_info;
static bool_t g_installed = FALSE;
static font_cov_t* g_cov_ui = NULL;
static font_cov_t* g_cov_sym = NULL;
static font_cov_t* g_cov_mono = NULL;
static font_cov_t* g_mono_cjk = NULL;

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

/* 字体搜索目录：C:/Windows/Fonts + 用户字体目录 */
static int32_t font_dirs(const char* dirs[3], char* local, int32_t local_size) {
  const char* env = getenv("LOCALAPPDATA");
  int32_t n = 0;
  dirs[n++] = "C:/Windows/Fonts";
  if (env != NULL && *env != '\0') {
    tk_snprintf(local, local_size, "%s/Microsoft/Windows/Fonts", env);
    dirs[n++] = local;
  }
  return n;
}

static const char* dir_for(const char* base, const char* file, char* out, int32_t out_size) {
  if (base == NULL || file == NULL) return NULL;
  tk_snprintf(out, out_size, "%s/%s", base, file);
  return file_exists(out) ? out : NULL;
}

/* 按候选顺序找第一个存在的文件 */
static const char* find_first(const char* const* list, uint32_t n, char* out, int32_t out_size) {
  const char* dirs[3];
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

/* 候选里挑覆盖 probe 最好的（可选要求等宽）；返回覆盖数，路径写 out_path */
static int32_t pick_best(const char* const* list, uint32_t n, const char* probe,
                         bool_t need_mono, char* out_path, int32_t path_size, int32_t max_bytes) {
  const char* dirs[3];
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
#define MAX_KEEP 12
static uint8_t* s_keep[MAX_KEEP];
static int32_t s_keep_n = 0;

static bool_t register_font_data(const char* name, uint8_t* data, uint32_t size) {
  font_t* font = NULL;
  if (name == NULL || data == NULL || size == 0) return FALSE;
  font = font_stb_create(name, data, size);
  if (font == NULL) return FALSE;
  if (font_manager_add_font(font_manager(), font) != RET_OK) {
    font_destroy(font);
    return FALSE;
  }
  if (s_keep_n < MAX_KEEP) s_keep[s_keep_n++] = data;
  return TRUE;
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
    if (12 + (index + 1) * 4 > size) return NULL;
    base_off = be32(data + 12 + index * 4);
  }
  if (base_off + 12 > size) return NULL;
  base = data + base_off;
  num_tables = be16(base + 4);
  if (num_tables == 0 || num_tables > 64) return NULL;
  if (base_off + 12 + num_tables * 16 > size) return NULL;

  dir_size = 12 + num_tables * 16;
  total = dir_size;
  for (i = 0; i < num_tables; i++) {
    total += ((be32(base + 12 + i * 16 + 12) + 3) / 4) * 4;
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
    /* TTC 里表偏移是“相对文件开头”的（不是相对 face），所以拷贝时用 data 做基准 */
    if (data + toff + len > data + size || wpos + len > total) {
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

/* 读文件（TTC 会抽 face）并注册进 font_manager。name 就是样式里用的字体名 */
static bool_t register_font_file(const char* name, const char* path, uint32_t face) {
  uint8_t* buf = NULL;
  uint32_t size = 0;
  uint8_t* sfnt = NULL;
  uint32_t sfnt_size = 0;
  bool_t ok = FALSE;

  if (name == NULL || path == NULL) return FALSE;
  {
    int32_t len = 0;
    char* raw = file_read_all(path, &len);
    if (raw == NULL || len <= 0) {
      if (raw != NULL) TKMEM_FREE(raw);
      return FALSE;
    }
    buf = (uint8_t*)raw;
    size = (uint32_t)len;
  }
  if (sfnt_is_ttc(buf, size) || face > 0) {
    sfnt = sfnt_extract(buf, size, face, &sfnt_size);
    TKMEM_FREE(buf);
    if (sfnt == NULL) {
      log_warn("piGui: 抽 TTC face 失败：%s\n", path);
      return FALSE;
    }
  } else {
    sfnt = buf;
    sfnt_size = size;
  }
  ok = register_font_data(name, sfnt, sfnt_size);
  if (!ok) TKMEM_FREE(sfnt);
  if (ok) log_debug("piGui: 注册字体 %s <- %s（%u 字节）\n", name, path, (uint32_t)sfnt_size);
  return ok;
}

const fonts_info_t* fonts_install(const char* res_root) {
  char bundled[MAX_PATH + 1] = {0};
  char bundled_full[MAX_PATH + 1] = {0};
  char ui_path[MAX_PATH + 1] = {0};
  char mono_path[MAX_PATH + 1] = {0};
  int32_t text_total = cp_count(s_probe_text);
  int64_t t0 = now_ms();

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
  }

  /* 1) 正文：把系统的微软雅黑注册成 "default"。
     AWTK 找不到同名 font_t 才会去资源里加载 default.ttf，所以先注册就能盖掉内置字体，
     而仓库里只带 AWTK 官方字体文件（避免分发微软字体）。 */
  if (find_first(s_ui_candidates, (uint32_t)(sizeof(s_ui_candidates) / sizeof(s_ui_candidates[0])),
                 ui_path, sizeof(ui_path)) != NULL &&
      register_font_file("default", ui_path, 0)) {
    g_info.ui_installed = TRUE;
    tk_strncpy(g_info.ui_file, ui_path, MAX_PATH);
    log_warn("piGui: 正文用系统字体 default=%s\n", ui_path);
  } else {
    log_warn("piGui: 没找到可用的系统正文字体，退回内置字体 %s\n", bundled);
  }

  /* 2) 代码块：等宽字体注册成 "mono"（同样不分发，运行时读系统的） */
  if (find_first(s_mono_candidates, (uint32_t)(sizeof(s_mono_candidates) / sizeof(s_mono_candidates[0])),
                 mono_path, sizeof(mono_path)) == NULL ||
      !register_font_file("mono", mono_path, 0)) {
    mono_path[0] = '\0';
    if (file_exists(bundled_full) && register_font_file("mono", bundled_full, 0)) {
      tk_strncpy(mono_path, bundled_full, MAX_PATH);
      log_warn("piGui: 没找到系统等宽字体，代码用内置字体\n");
    }
  }

  /* 3) 等宽 + 中日韩：代码块里出现中文时用（"monocjk"） */
  {
    char best_path[MAX_PATH + 1] = {0};
    int32_t total = cp_count(s_probe_mono);
    int32_t best =
        pick_best(s_monocjk_candidates,
                  (uint32_t)(sizeof(s_monocjk_candidates) / sizeof(s_monocjk_candidates[0])),
                  s_probe_mono, TRUE, best_path, sizeof(best_path), 0);
    if (best >= total && best_path[0] != '\0' && register_font_file("monocjk", best_path, 0)) {
      g_mono_cjk = font_cov_open(best_path);
      tk_strncpy(g_info.mono_cjk_name, "monocjk", sizeof(g_info.mono_cjk_name) - 1);
      log_warn("piGui: 等宽中文字体 monocjk=%s\n", best_path);
    } else {
      log_debug("piGui: 没找到既等宽又含中日韩的字体（最好的覆盖 %d/%d）\n", best, total);
    }
  }

  /* 4) 符号字体：正文里画不出的符号（✓ ★ ● ▸）交给 "syms" */
  {
    char best_path[MAX_PATH + 1] = {0};
    int32_t mine = 0;
    int32_t total = cp_count(s_probe_sym);
    int32_t best =
        pick_best(s_sym_candidates, (uint32_t)(sizeof(s_sym_candidates) / sizeof(s_sym_candidates[0])),
                  s_probe_sym, FALSE, best_path, sizeof(best_path), SYM_MAX_BYTES);
    font_cov_t* tmp = font_cov_open(g_info.ui_installed ? g_info.ui_file : bundled);
    mine = tmp != NULL ? font_cov_covered(tmp, s_probe_sym) : 0;
    if (tmp != NULL) font_cov_close(tmp);
    if (best > mine && best >= 16 && best_path[0] != '\0' && register_font_file("syms", best_path, 0)) {
      g_cov_sym = font_cov_open(best_path);
      tk_strncpy(g_info.sym_name, "syms", sizeof(g_info.sym_name) - 1);
      log_warn("piGui: 正文字体缺 %d/%d 个符号，已注册符号字体 syms=%s\n", total - mine, total,
               best_path);
    }
  }

  /* 覆盖率数据：用于“代码块换字体”“剔除画不出的字符”这些判定 */
  g_cov_ui = font_cov_open(g_info.ui_installed ? g_info.ui_file : bundled);
  g_cov_mono = mono_path[0] != '\0' ? font_cov_open(mono_path) : NULL;
  g_info.bundled_cov = g_cov_ui != NULL ? font_cov_covered(g_cov_ui, s_probe_text) : 0;
  g_info.ui_cov = g_info.bundled_cov;
  g_info.ui_total = text_total;

  log_debug("piGui: 字体就绪（用时 %lldms）正文=%s 等宽=%s 等宽CJK=%s 符号=%s\n",
            (long long)(now_ms() - t0), g_info.ui_name, g_info.mono_name,
            g_info.mono_cjk_name[0] != '\0' ? g_info.mono_cjk_name : "-",
            g_info.sym_name[0] != '\0' ? g_info.sym_name : "-");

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

/* 开发用：PIGUI_PROBE="要测的文本" —— 把每个码点对各字体的覆盖情况打日得出来 */
void fonts_probe(const char* text) {
  const char* p = NULL;
  if (text == NULL || text[0] == '\0') return;
  log_warn("piGui: 字体覆盖探测：\n");
  p = text;
  while (*p != '\0') {
    int32_t adv = 1;
    uint32_t cp = next_cp(p, &adv);
    log_warn("  U+%04X '%.*s' ui=%d mono=%d sym=%d monoCJK=%d\n", cp, adv, p,
             g_cov_ui != NULL ? (int32_t)font_cov_has(g_cov_ui, cp) : -1,
             g_cov_mono != NULL ? (int32_t)font_cov_has(g_cov_mono, cp) : -1,
             g_cov_sym != NULL ? (int32_t)font_cov_has(g_cov_sym, cp) : -1,
             g_mono_cjk != NULL ? (int32_t)font_cov_has(g_mono_cjk, cp) : -1);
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
    if (cp < 0x20 || (g_cov_ui != NULL && font_cov_has(g_cov_ui, cp)) ||
        (g_cov_mono != NULL && font_cov_has(g_cov_mono, cp)) ||
        (g_cov_sym != NULL && font_cov_has(g_cov_sym, cp))) {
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
    int32_t start = 0;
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
