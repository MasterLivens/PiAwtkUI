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

static const uint8_t* cov_find_table(const uint8_t* sfnt, const uint8_t* end, uint32_t tag,
                                     uint32_t* out_len) {
  uint32_t n;
  uint32_t i;
  if (sfnt + 12 > end) return NULL;
  n = be16(sfnt + 4);
  if (n == 0 || n > 4096) return NULL;
  for (i = 0; i < n; i++) {
    const uint8_t* rec = sfnt + 12 + i * 16;
    uint32_t off;
    uint32_t len;
    if (rec + 16 > end) return NULL;
    if (((uint32_t)rec[0] << 24 | (uint32_t)rec[1] << 16 | (uint32_t)rec[2] << 8 | rec[3]) != tag) {
      continue;
    }
    off = be32(rec + 8);
    len = be32(rec + 12);
    if (sfnt + off + len > end || len == 0) return NULL;
    *out_len = len;
    return sfnt + off;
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
  cmap = cov_find_table(sfnt, fc->end, 0x636D6170 /* 'cmap' */, &cmap_len);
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

/* ------------------------------------------------------------ 注册到 font_manager */

/* 字体数据必须和 font_t 同生命周期，这里常驻不释放（AWTK 退出时整体回收） */
#define MAX_KEEP 8
static uint8_t* s_keep[MAX_KEEP];
static int32_t s_keep_n = 0;

static bool_t register_font_data(const char* name, uint8_t* data, uint32_t size) {
  font_t* font = NULL;
  if (name == NULL || data == NULL || size == 0) return FALSE;
  font = font_stb_create(name, data, size);
  if (font == NULL) return FALSE;
  if (font_manager_add_font(font_manager(), font) != RET_OK) return FALSE;
  if (s_keep_n < MAX_KEEP) s_keep[s_keep_n++] = data;
  return TRUE;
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

static const char* s_candidates[] = {
  "NotoSansSC-VF.ttf", "NotoSerifSC-VF.ttf", "msyh.ttc",  "Deng.ttf",    "simhei.ttf",
  "simkai.ttf",        "simfang.ttf",        "simsun.ttc", "mingliub.ttc", "malgun.ttf",
  "msjh.ttc",          "YuGothR.ttc",        "segsym.ttf", "segmdl2.ttf",  "SegoeIcons.ttf",
  "seguiemj.ttf",      "micross.ttf",        "arialuni.ttf", "CascadiaCode.ttf", "CascadiaMono.ttf",
  "consola.ttf",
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

static const char* dir_for(const char* base, const char* file, char* out, int32_t out_size) {
  if (base == NULL || file == NULL) return NULL;
  tk_snprintf(out, out_size, "%s/%s", base, file);
  return file_exists(out) ? out : NULL;
}

static const char* find_candidate(char* out, int32_t out_size) {
  char local[MAX_PATH + 1] = {0};
  const char* env = getenv("LOCALAPPDATA");
  const char* dirs[3];
  int32_t ndirs = 0;
  uint32_t i = 0;
  uint32_t d = 0;

  dirs[ndirs++] = "C:/Windows/Fonts";
  if (env != NULL && *env != '\0') {
    tk_snprintf(local, sizeof(local), "%s/Microsoft/Windows/Fonts", env);
    dirs[ndirs++] = local;
  }

  for (d = 0; d < (uint32_t)ndirs; d++) {
    for (i = 0; i < (uint32_t)(sizeof(s_candidates) / sizeof(s_candidates[0])); i++) {
      if (dir_for(dirs[d], s_candidates[i], out, out_size) != NULL) return out;
    }
  }
  return NULL;
}

/* post 表的 isFixedPitch：这个字体是不是等宽 */
static bool_t cov_is_mono(font_cov_t* fc) {
  uint32_t len = 0;
  const uint8_t* post = NULL;
  const uint8_t* sfnt = cov_sfnt(fc, fc->data, fc->size);
  if (sfnt == NULL) return FALSE;
  post = cov_find_table(sfnt, fc->end, 0x706F7374 /* 'post' */, &len);
  if (post == NULL || post + 20 > fc->end) return FALSE;
  /* post 表：version(4) italicAngle(4) underlinePosition(2) underlineThickness(2) isFixedPitch(4) */
  return be32(post + 12) != 0;
}

/* 在所有候选里挑覆盖 probe 最好的；返回分数，路径写到 out_path */
static int32_t pick_best(const char* probe, char* out_path, int32_t path_size) {
  char local[MAX_PATH + 1] = {0};
  const char* env = getenv("LOCALAPPDATA");
  const char* dirs[3];
  int32_t ndirs = 0;
  int32_t best = -1;
  int32_t total = cp_count(probe);
  uint32_t i = 0;
  uint32_t d = 0;

  dirs[ndirs++] = "C:/Windows/Fonts";
  if (env != NULL && *env != '\0') {
    tk_snprintf(local, sizeof(local), "%s/Microsoft/Windows/Fonts", env);
    dirs[ndirs++] = local;
  }

  for (d = 0; d < (uint32_t)ndirs; d++) {
    for (i = 0; i < (uint32_t)(sizeof(s_candidates) / sizeof(s_candidates[0])); i++) {
      char path[MAX_PATH + 1] = {0};
      font_cov_t* fc = NULL;
      int32_t cov = 0;
      if (dir_for(dirs[d], s_candidates[i], path, sizeof(path)) == NULL) continue;
      fc = font_cov_open(path);
      if (fc == NULL) continue;
      cov = font_cov_covered(fc, probe);
      if (cov > best) {
        best = cov;
        if (out_path != NULL && path_size > 0) tk_strncpy(out_path, path, path_size - 1);
      }
      font_cov_close(fc);
    }
  }
  (void)total;
  return best < 0 ? 0 : best;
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

static int32_t pick_sym(const char* probe, const char* skip_path, char* out_path,
                        int32_t path_size) {
  char local[MAX_PATH + 1] = {0};
  const char* env = getenv("LOCALAPPDATA");
  const char* dirs[3];
  int32_t ndirs = 0;
  int32_t best = -1;
  uint32_t i = 0;
  uint32_t d = 0;

  dirs[ndirs++] = "C:/Windows/Fonts";
  if (env != NULL && *env != '\0') {
    tk_snprintf(local, sizeof(local), "%s/Microsoft/Windows/Fonts", env);
    dirs[ndirs++] = local;
  }
  for (d = 0; d < (uint32_t)ndirs; d++) {
    for (i = 0; i < (uint32_t)(sizeof(s_candidates) / sizeof(s_candidates[0])); i++) {
      char path[MAX_PATH + 1] = {0};
      font_cov_t* fc = NULL;
      int32_t cov = 0;
      if (dir_for(dirs[d], s_candidates[i], path, sizeof(path)) == NULL) continue;
      if (skip_path != NULL && tk_str_eq(path, skip_path)) continue;
      if (!file_small_enough(path, SYM_MAX_BYTES)) continue;
      fc = font_cov_open(path);
      if (fc == NULL) continue;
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

const fonts_info_t* fonts_install(const char* res_root) {
  char bundled[MAX_PATH + 1] = {0};
  char mono[MAX_PATH + 1] = {0};
  int32_t bundled_cov = 0;
  int32_t text_total = cp_count(s_probe_text);
  int64_t t0 = now_ms();

  if (g_installed) return &g_info;
  g_installed = TRUE;

  tk_strncpy(g_info.ui_name, "default", sizeof(g_info.ui_name) - 1);
  tk_strncpy(g_info.mono_name, "mono", sizeof(g_info.mono_name) - 1);
  g_info.sym_name[0] = '\0';

  if (res_root != NULL) {
    tk_snprintf(bundled, sizeof(bundled), "%s/assets/default/raw/fonts/default.ttf", res_root);
    tk_snprintf(mono, sizeof(mono), "%s/assets/default/raw/fonts/mono.ttf", res_root);
  }

  g_cov_ui = font_cov_open(bundled);
  if (g_cov_ui != NULL) bundled_cov = font_cov_covered(g_cov_ui, s_probe_text);
  g_info.bundled_cov = bundled_cov;
  g_cov_mono = file_exists(mono) ? font_cov_open(mono) : NULL;

  g_info.ui_total = text_total;
  g_info.ui_cov = bundled_cov;

  /* 内置字体已经覆盖全部探针字符就不用换（省内存、也不动资源） */
  if (g_cov_ui != NULL && bundled_cov >= text_total) {
    log_debug("piGui: 内置字体覆盖 %d/%d，无需注册系统字体\n", bundled_cov, text_total);
    return &g_info;
  }

  {
    char best_path[MAX_PATH + 1] = {0};
    int32_t best = pick_best(s_probe_text, best_path, sizeof(best_path));
    if (best > bundled_cov && best_path[0] != '\0') {
      font_cov_t* fc = font_cov_open(best_path);
      if (fc != NULL) {
        /* cmap 检测确认它确实更全 → 注册进 font_manager，名字 "sys" */
        uint8_t* data = fc->data;
        uint32_t size = fc->size;
        if (register_font_data("sys", data, size)) {
          fc->data = NULL; /* 归 font_manager 用，别再释放 */
          if (g_cov_ui != NULL) font_cov_close(g_cov_ui);
          g_cov_ui = fc;
          tk_strncpy(g_info.ui_name, "sys", sizeof(g_info.ui_name) - 1);
          tk_strncpy(g_info.ui_file, best_path, MAX_PATH);
          g_info.ui_installed = TRUE;
          g_info.ui_cov = best;
          log_warn("piGui: 内置字体缺字形 %d/%d，已注册系统字体 sys=%s（覆盖 %d/%d）\n",
                   text_total - bundled_cov, text_total, best_path, best, text_total);
        } else {
          font_cov_close(fc);
        }
      }
    }
  }

  /* 符号字体（✓ ● ▸ ★ → 这类）：能补上正文字体缺的符号就注册成 "syms" */
  {
    char best_path[MAX_PATH + 1] = {0};
    int32_t best = pick_sym(s_probe_sym, g_info.ui_installed ? g_info.ui_file : NULL, best_path,
                            sizeof(best_path));
    int32_t mine = g_cov_ui != NULL ? font_cov_covered(g_cov_ui, s_probe_sym) : 0;
    int32_t sym_total = cp_count(s_probe_sym);
    if (best > mine && best_path[0] != '\0') {
      font_cov_t* fc = font_cov_open(best_path);
      if (fc != NULL) {
        uint8_t* data = fc->data;
        uint32_t size = fc->size;
        if (register_font_data("syms", data, size)) {
          fc->data = NULL;
          g_cov_sym = fc;
          tk_strncpy(g_info.sym_name, "syms", sizeof(g_info.sym_name) - 1);
          log_warn("piGui: 正文字体缺 %d 个符号（共 %d），已注册符号字体 syms=%s\n",
                   sym_total - mine, sym_total, best_path);
        } else {
          font_cov_close(fc);
        }
      }
    }
  }

  /* 等宽且含中文的字体（代码块用）：有就注册成 "monocjk" */
  {
    char local[MAX_PATH + 1] = {0};
    const char* env2 = getenv("LOCALAPPDATA");
    const char* dirs[3];
    int32_t ndirs = 0;
    int32_t mono_total = cp_count(s_probe_mono);
    int32_t best = -1;
    char best_path[MAX_PATH + 1] = {0};
    uint32_t d = 0;
    uint32_t i = 0;

    dirs[ndirs++] = "C:/Windows/Fonts";
    if (env2 != NULL && *env2 != '\0') {
      tk_snprintf(local, sizeof(local), "%s/Microsoft/Windows/Fonts", env2);
      dirs[ndirs++] = local;
    }
    for (d = 0; d < (uint32_t)ndirs; d++) {
      for (i = 0; i < (uint32_t)(sizeof(s_candidates) / sizeof(s_candidates[0])); i++) {
        char path[MAX_PATH + 1] = {0};
        font_cov_t* fc = NULL;
        int32_t cov = 0;
        if (dir_for(dirs[d], s_candidates[i], path, sizeof(path)) == NULL) continue;
        fc = font_cov_open(path);
        if (fc == NULL) continue;
        if (cov_is_mono(fc)) cov = font_cov_covered(fc, s_probe_mono);
        font_cov_close(fc);
        if (cov > best) {
          best = cov;
          tk_strncpy(best_path, path, MAX_PATH);
        }
      }
    }
    if (best >= mono_total && best_path[0] != '\0') {
      font_cov_t* fc = font_cov_open(best_path);
      if (fc != NULL) {
        uint8_t* data = fc->data;
        uint32_t size = fc->size;
        if (register_font_data("monocjk", data, size)) {
          fc->data = NULL;
          g_mono_cjk = fc;
          tk_strncpy(g_info.mono_cjk_name, "monocjk", sizeof(g_info.mono_cjk_name) - 1);
          log_warn("piGui: 已注册等宽中文字体 monocjk=%s\n", best_path);
        } else {
          font_cov_close(fc);
        }
      }
    } else {
      log_debug("piGui: 没找到既等宽又含中文的字体（最好的覆盖 %d/%d）\n", best < 0 ? 0 : best,
                mono_total);
    }
  }

  log_debug("piGui: 字体扫描/注册完成，用时 %lldms（正文=%s 等宽=%s 符号=%s）\n",
            (long long)(now_ms() - t0), g_info.ui_name, g_info.mono_name,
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
  uint32_t first_drop = 0;
  if (in == NULL || out == NULL) return;
  while (*p != '\0') {
    int32_t adv = 1;
    uint32_t cp = next_cp(p, &adv);
    if (cp == 0xFFFD) {
      p += adv;
      dropped++;
      continue;
    }
    if (cp == 0xFE0F || cp == 0xFE0E || cp == 0x200D) {
      p += adv;
      continue;
    }
    if (cp < 0x20 || (g_cov_ui != NULL && font_cov_has(g_cov_ui, cp)) ||
        (g_cov_mono != NULL && font_cov_has(g_cov_mono, cp)) ||
        (g_cov_sym != NULL && font_cov_has(g_cov_sym, cp))) {
      sb_append_n(out, p, (size_t)adv);
      p += adv;
      continue;
    }
    if (first_drop == 0) first_drop = cp;
    dropped++;
    p += adv;
  }
  if (dropped > 0) {
    log_debug("piGui: 隐藏了 %d 个缺字形字符（首个 U+%04X）\n", dropped, first_drop);
  }
}
