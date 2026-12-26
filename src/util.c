/**
 * \file util.c
 * \brief 小工具实现（平台相关部分已迁入 awtk：tkc/platform.h / tkc/log_file.h）。
 */
#include "i18n.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

void sb_init(sb_t* s) {
  if (s == NULL) return;
  s->p = NULL;
  s->len = 0;
  s->cap = 0;
}

void sb_free(sb_t* s) {
  if (s == NULL) return;
  TKMEM_FREE(s->p);
  sb_init(s);
}

static bool_t sb_grow(sb_t* s, size_t need) {
  size_t cap = s->cap == 0 ? 64 : s->cap;
  while (cap < s->len + need + 1) {
    if (cap > (SIZE_MAX / 2)) { cap = SIZE_MAX / 2; break; } /* 防 size_t 翻倍溢出 */
    cap *= 2;
  }
  if (cap < s->len + need + 1) return FALSE; /* 溢出封顶后仍不够：报失败 */
  if (cap != s->cap) {
    char* np = (char*)TKMEM_REALLOC(s->p, cap); /* 先赋临时指针：失败时旧串不能丢 */
    if (np == NULL) return FALSE;
    s->p = np;
    s->cap = cap;
  }
  return TRUE;
}

void sb_clear(sb_t* s) {
  if (s == NULL) return;
  s->len = 0;
  if (s->p != NULL) s->p[0] = '\0';
}

void sb_set_n(sb_t* s, const char* text, size_t n) {
  sb_clear(s);
  sb_append_n(s, text, n);
}

void sb_set(sb_t* s, const char* text) {
  sb_set_n(s, text, text == NULL ? 0 : strlen(text));
}

void sb_append_n(sb_t* s, const char* text, size_t n) {
  if (s == NULL || text == NULL || n == 0) return;
  if (!sb_grow(s, n)) return; /* 扩不上去就整段不追加：否则 memcpy 会越界写 */
  memcpy(s->p + s->len, text, n);
  s->len += n;
  s->p[s->len] = '\0';
}

void sb_append(sb_t* s, const char* text) {
  if (text == NULL) return;
  sb_append_n(s, text, strlen(text));
}

void sb_append_char(sb_t* s, char c) {
  sb_append_n(s, &c, 1);
}

void sb_appendf(sb_t* s, const char* fmt, ...) {
  char buf[512];
  int n;
  va_list ap;
  va_start(ap, fmt);
  n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if ((size_t)n < sizeof(buf)) {
    sb_append_n(s, buf, (size_t)n);
  } else {
    char* big = (char*)TKMEM_ALLOC((size_t)n + 1);
    if (big != NULL) {
      va_start(ap, fmt);
      vsnprintf(big, (size_t)n + 1, fmt, ap);
      va_end(ap);
      sb_append(s, big);
      TKMEM_FREE(big);
    }
  }
}

const char* sb_str(const sb_t* s) {
  if (s == NULL || s->p == NULL) return "";
  return s->p;
}

char* xstrdup(const char* s) {
  size_t n;
  char* p;
  if (s == NULL) return NULL;
  n = strlen(s);
  p = (char*)TKMEM_ALLOC(n + 1);
  if (p != NULL) memcpy(p, s, n + 1);
  return p;
}

char* xstrndup(const char* s, size_t n) {
  char* p;
  if (s == NULL) return NULL;
  p = (char*)TKMEM_ALLOC(n + 1);
  if (p != NULL) {
    memcpy(p, s, n);
    p[n] = '\0';
  }
  return p;
}

char* xstrdupf(const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  int n;
  va_start(ap, fmt);
  n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) return NULL;
  if ((size_t)n < sizeof(buf)) return xstrdup(buf);
  {
    char* big = (char*)TKMEM_ALLOC((size_t)n + 1);
    if (big == NULL) return NULL;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return big;
  }
}

char* read_file_all(const char* path, size_t* out_len) {
  uint32_t size = 0;
  void* data;
  if (out_len != NULL) *out_len = 0;
  if (path == NULL) return NULL;
  data = file_read(path, &size);
  if (data == NULL) {
    if (!file_exist(path)) return NULL;
    data = TKMEM_ALLOC(1);
    if (data == NULL) return NULL;
    ((char*)data)[0] = '\0';
    return (char*)data;
  }
  if (out_len != NULL) *out_len = size;
  return (char*)data;
}

bool_t write_file_all(const char* path, const char* data, size_t len) {
  if (path == NULL || data == NULL) return FALSE;
  return file_write(path, data, (uint32_t)len) == RET_OK ? TRUE : FALSE;
}

const char* dir_basename(const char* path) {
  const char* p = path;
  const char* name = path;
  if (path == NULL) return "";
  for (; *p != '\0'; p++) {
    if (*p == '/' || *p == '\\') name = p + 1;
  }
  return name;
}

char* path_parent(const char* path) {
  const char* last = NULL;
  const char* p;
  if (path == NULL) return NULL;
  for (p = path; *p != '\0'; p++) {
    if (*p == '/' || *p == '\\') last = p;
  }
  if (last == NULL) return xstrdup(".");
  if (last == path) return xstrdup(path);
  return xstrndup(path, (size_t)(last - path));
}

bool_t path_is_dir(const char* path) {
  return dir_exist(path);
}

char* path_join(const char* a, const char* b) {
  size_t n;
  if (a == NULL) return xstrdup(b);
  if (b == NULL) return xstrdup(a);
  n = strlen(a);
  if (n > 0 && (a[n - 1] == '/' || a[n - 1] == '\\')) return xstrdupf("%s%s", a, b);
  return xstrdupf("%s/%s", a, b);
}

void format_relative_time(int64_t epoch_ms, char* out, size_t size) {
  int64_t diff = now_epoch_ms() - epoch_ms;
  if (diff < 0) diff = 0;
  if (diff < 60000) {
    tk_snprintf(out, size, "%s", TR("Just now"));
  } else if (diff < 3600000) {
    tk_snprintf(out, size, TR("%lld min ago"), (long long)(diff / 60000));
  } else if (diff < 86400000) {
    tk_snprintf(out, size, TR("%lld h ago"), (long long)(diff / 3600000));
  } else if (diff < 604800000) {
    /* 单数/复数分两条 key：德、法、西语里有语法（“vor 1 Tag” vs “vor 3 Tagen”），
       只用一条就会打成 “vor 1 Tagen” 这种结巴话。中文/日文/韩文两种一样。 */
    long long n = (long long)(diff / 86400000);
    tk_snprintf(out, size, TR(n == 1 ? "%lld day ago" : "%lld days ago"), n);
  } else {
    int32_t y = 0, mo = 0, d = 0;
#ifdef PIGUI_WEB_CLIENT
    {
      date_time_t dt;
      if (date_time_from_time(&dt, (uint64_t)(epoch_ms / 1000)) != RET_OK) {
        tk_snprintf(out, size, "%lld d", (long long)(diff / 86400000));
      } else {
        tk_snprintf(out, size, "%04d-%02d-%02d", (int)dt.year, (int)dt.month, (int)dt.day);
      }
    }
#else
    if (!platform_get_time_parts(epoch_ms / 1000, TRUE, &y, &mo, &d, NULL, NULL, NULL)) {
      tk_snprintf(out, size, "%lld d", (long long)(diff / 86400000));
    } else {
      tk_snprintf(out, size, "%04d-%02d-%02d", y, mo, d);
    }
#endif
  }
}

void format_duration(int64_t ms, char* out, size_t size) {
  if (ms < 1000) {
    tk_snprintf(out, size, "%lldms", (long long)ms);
  } else if (ms < 60000) {
    tk_snprintf(out, size, "%.1fs", (double)ms / 1000.0);
  } else {
    tk_snprintf(out, size, "%lldm %llds", (long long)(ms / 60000), (long long)((ms % 60000) / 1000));
  }
}

static uint32_t utf8_next_cp(const char* s, int32_t* used) {
  unsigned char b0 = (unsigned char)s[0];
  uint32_t cp = b0;
  *used = 1;
  if (b0 >= 0xF0 && s[1] && s[2] && s[3]) {
    cp = ((uint32_t)(b0 & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
         ((uint32_t)(s[2] & 0x3F) << 6) | (uint32_t)(s[3] & 0x3F);
    *used = 4;
  } else if (b0 >= 0xE0 && s[1] && s[2]) {
    cp = ((uint32_t)(b0 & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
    *used = 3;
  } else if (b0 >= 0xC0 && s[1]) {
    cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
    *used = 2;
  }
  return cp;
}

static bool_t cp_is_wide(uint32_t cp) {
  static const uint32_t ranges[] = {
      0x1100, 0x115F,   0x2E80, 0x303E,   0x3041, 0x33FF,   0x3400, 0x4DBF,
      0x4E00, 0x9FFF,   0xA000, 0xA4CF,   0xAC00, 0xD7A3,   0xF900, 0xFAFF,
      0xFE10, 0xFE19,   0xFE30, 0xFE6F,   0xFF00, 0xFF60,   0xFFE0, 0xFFE6,
      0x1F000,0x1FAFF,  0x20000,0x3FFFD,  0x2600, 0x27BF,   0x2B00, 0x2BFF,
      0x30000,0x3FFFD};
  uint32_t i = 0;
  for (i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i += 2) {
    if (cp >= ranges[i] && cp <= ranges[i + 1]) return TRUE;
  }
  return FALSE;
}

static bool_t cp_is_combining(uint32_t cp) {
  return (cp >= 0x0300 && cp <= 0x036F) || cp == 0xFE0F || cp == 0xFE0E ||
         (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x1F3FB && cp <= 0x1F3FF);
}

int32_t utf8_disp_width(const char* s) {
  int32_t w = 0;
  if (s == NULL) return 0;
  while (*s != '\0') {
    int32_t used = 1;
    uint32_t cp = utf8_next_cp(s, &used);
    if (cp_is_combining(cp)) {
      /* 变体选择符、组合附加符：不占格 */
    } else if (cp_is_wide(cp)) {
      w += 2;
    } else {
      w += 1;
    }
    s += used;
  }
  return w;
}

/* 单个字占的显示格（0=组合符不占格，2=全角）；*used 带出它占几字节。
 * 表格截断这种逐字累计宽度的地方要用它 —— 拿 utf8_disp_width(整串) 会把
 * 剩下的整串宽度算到第一个字头上，截断早一半。 */
int32_t utf8_char_cells(const char* s, int32_t* used) {
  int32_t u = 1;
  uint32_t cp;
  if (s == NULL || *s == '\0') {
    if (used != NULL) *used = 0;
    return 0;
  }
  cp = utf8_next_cp(s, &u);
  if (used != NULL) *used = u;
  if (cp_is_combining(cp)) return 0;
  return cp_is_wide(cp) ? 2 : 1;
}

static void ascii_lower_copy(char* dst, size_t size, const char* src) {
  size_t i = 0;
  if (src == NULL || size == 0) {
    if (size > 0) *dst = '\0';
    return;
  }
  for (; i + 1 < size && src[i] != '\0'; i++) {
    char c = src[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    dst[i] = c;
  }
  dst[i] = '\0';
}

bool_t str_contains_ci(const char* haystack, const char* needle) {
  bool_t ret = FALSE;
  char* h = NULL;
  char* n = NULL;
  size_t hlen;
  size_t nlen;
  if (haystack == NULL || needle == NULL) return FALSE;
  nlen = strlen(needle);
  if (nlen == 0) return TRUE;
  hlen = strlen(haystack);
  if (nlen > hlen) return FALSE;
  h = (char*)TKMEM_ALLOC(hlen + 1);
  n = (char*)TKMEM_ALLOC(nlen + 1);
  if (h == NULL || n == NULL) {
    TKMEM_FREE(h);
    TKMEM_FREE(n);
    return FALSE;
  }
  ascii_lower_copy(h, hlen + 1, haystack);
  ascii_lower_copy(n, nlen + 1, needle);
  ret = (strstr(h, n) != NULL) ? TRUE : FALSE;
  TKMEM_FREE(h);
  TKMEM_FREE(n);
  return ret;
}

static const char s_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char* base64_encode(const void* data, int32_t len) {
  const unsigned char* p = (const unsigned char*)data;
  size_t o = 0;
  int32_t n = 0;
  size_t need;
  char* out = NULL;
  if (data == NULL || len < 0) return NULL;
  /* 用 size_t 算：int32_t 在 len > ~500MB 时 4*((len+2)/3) 会溢出成负数 */
  need = (size_t)4 * (((size_t)len + 2) / 3) + 1;
  out = (char*)TKMEM_ALLOC(need);
  if (out == NULL) return NULL;
  while (n < len) {
    unsigned int v = 0;
    int32_t bytes = 0;
    for (bytes = 0; bytes < 3 && n < len; bytes++) v = (v << 8) | (unsigned int)p[n++];
    v <<= (3 - bytes) * 8;
    out[o++] = s_b64[(v >> 18) & 0x3F];
    out[o++] = s_b64[(v >> 12) & 0x3F];
    out[o++] = bytes >= 2 ? s_b64[(v >> 6) & 0x3F] : '=';
    out[o++] = bytes >= 3 ? s_b64[v & 0x3F] : '=';
  }
  out[o] = '\0';
  return out;
}

size_t utf8_trim_partial(char* s, size_t len) {
  size_t i;
  int back = 0;
  if (s == NULL || len == 0) return len;
  /* 从尾往前最多回看 4 字节，找到最后一个首字节 */
  for (i = len; i > 0 && back < 4; i--, back++) {
    unsigned char c = (unsigned char)s[i - 1];
    int need;
    if (c < 0x80) return len; /* ASCII 边界，安全 */
    if ((c & 0xC0) == 0x80) continue; /* 续字节，继续往前 */
    if ((c & 0xE0) == 0xC0) need = 1;
    else if ((c & 0xF0) == 0xE0) need = 2;
    else if ((c & 0xF8) == 0xF0) need = 3;
    else {
      s[i - 1] = '\0'; /* 非法首字节 */
      return i - 1;
    }
    if ((int32_t)(len - i) < need) { /* 后续不够，半个字 */
      s[i - 1] = '\0';
      return i - 1;
    }
    return len;
  }
  return len;
}

const char* mime_from_ext(const char* path) {
  const char* dot = NULL;
  if (path == NULL) return NULL;
  dot = strrchr(path, '.');
  if (dot == NULL) return NULL;
  if (ascii_ieq(dot + 1, "png")) return "image/png";
  if (ascii_ieq(dot + 1, "jpg") || ascii_ieq(dot + 1, "jpeg")) return "image/jpeg";
  if (ascii_ieq(dot + 1, "gif")) return "image/gif";
  if (ascii_ieq(dot + 1, "webp")) return "image/webp";
  if (ascii_ieq(dot + 1, "bmp")) return "image/bmp";
  return NULL;
}

bool_t ascii_ieq(const char* a, const char* b) {
  if (a == NULL || b == NULL) return FALSE;
  while (*a != '\0' && *b != '\0') {
    char ca = *a;
    char cb = *b;
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
    if (ca != cb) return FALSE;
    a++;
    b++;
  }
  return (*a == '\0' && *b == '\0') ? TRUE : FALSE;
}

bool_t str_ends_with(const char* text, const char* suffix) {
  size_t tl;
  size_t sl;
  if (text == NULL || suffix == NULL) return FALSE;
  tl = strlen(text);
  sl = strlen(suffix);
  if (sl > tl) return FALSE;
  /* 以前把 text 尾部正序读、suffix 倒序读，等于跟“倒过来的后缀”比：
   * str_ends_with(x, ".jsonl") 永远 FALSE，命令行直接开 .jsonl 从来没成功过。 */
  {
    const char* a = text + (tl - sl);
    const char* b = suffix;
    while (*a != '\0' && *b != '\0') {
      char ca = *a, cb = *b;
      if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
      if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
      if (ca != cb) return FALSE;
      a++;
      b++;
    }
  }
  return TRUE;
}

/* ---------------------------------------------------------------- 迁入 awtk 的平台服务薄封装 */

bool_t path_exists(const char* path) {
  return (file_exist(path) || dir_exist(path)) ? TRUE : FALSE;
}

char* app_state_dir(void) {
#ifdef PIGUI_WEB_CLIENT
  return tk_strdup("/");
#else
  char* base = platform_get_appdata_dir();
  char* out;
  if (base == NULL) return tk_strdup(".");
  out = path_join(base, "piGui");
  TKMEM_FREE(base);
  return out;
#endif
}

bool_t path_ensure_dir(const char* path) {
  if (path == NULL || path[0] == '\0') return FALSE;
  fs_create_dir_r(os_fs(), path);
  return dir_exist(path);
}

char* file_read_all(const char* path, int32_t* out_len) {
  size_t n = 0;
  char* data;
  if (out_len != NULL) *out_len = 0;
  if (path == NULL) return NULL;
  {
    uint32_t size = 0;
    void* buf = file_read(path, &size);
    if (buf == NULL) return NULL;
    n = size;
    data = (char*)buf;
  }
  if (out_len != NULL) *out_len = (int32_t)n;
  return data;
}

int64_t now_ms(void) {
  return (int64_t)time_now_ms();
}

int64_t now_epoch_ms(void) {
#ifdef PIGUI_WEB_CLIENT
  return (int64_t)get_time_ms64();
#else
  return (int64_t)platform_get_epoch_ms();
#endif
}
