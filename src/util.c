/**
 * \file util.c
 * \brief 小工具实现。
 */
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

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

static void sb_grow(sb_t* s, size_t need) {
  size_t cap = s->cap == 0 ? 64 : s->cap;
  while (cap < s->len + need + 1) cap *= 2;
  if (cap != s->cap) {
    s->p = (char*)TKMEM_REALLOC(s->p, cap);
    s->cap = cap;
  }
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
  sb_grow(s, n);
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
  FILE* f = NULL;
  long size;
  char* buf;
  size_t got;

  if (path == NULL) return NULL;
  f = fopen(path, "rb");
  if (f == NULL) return NULL;
  fseek(f, 0, SEEK_END);
  size = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (size < 0) {
    fclose(f);
    return NULL;
  }
  buf = (char*)TKMEM_ALLOC((size_t)size + 1);
  if (buf == NULL) {
    fclose(f);
    return NULL;
  }
  got = fread(buf, 1, (size_t)size, f);
  fclose(f);
  buf[got] = '\0';
  if (out_len != NULL) *out_len = got;
  return buf;
}

bool_t write_file_all(const char* path, const char* data, size_t len) {
  FILE* f;
  size_t got;
  if (path == NULL || data == NULL) return FALSE;
  f = fopen(path, "wb");
  if (f == NULL) return FALSE;
  got = fwrite(data, 1, len, f);
  fclose(f);
  return got == len;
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
  struct stat st;
  if (path == NULL) return FALSE;
  if (stat(path, &st) != 0) return FALSE;
  return (st.st_mode & S_IFDIR) != 0 ? TRUE : FALSE;
}

char* path_join(const char* a, const char* b) {
  size_t n;
  if (a == NULL) return xstrdup(b);
  if (b == NULL) return xstrdup(a);
  n = strlen(a);
  if (n > 0 && (a[n - 1] == '/' || a[n - 1] == '\\')) return xstrdupf("%s%s", a, b);
  return xstrdupf("%s/%s", a, b);
}

#ifdef _WIN32
void* win_utf8_to_utf16(const char* s) {
  int n;
  wchar_t* w;
  if (s == NULL) return NULL;
  n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
  if (n <= 0) return NULL;
  w = (wchar_t*)TKMEM_ALLOC(sizeof(wchar_t) * (size_t)n);
  if (w == NULL) return NULL;
  MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
  return w;
}

char* win_utf16_to_utf8(const void* wp) {
  const wchar_t* w = (const wchar_t*)wp;
  int len;
  char* out;
  if (w == NULL) return NULL;
  len = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
  if (len <= 0) return NULL;
  out = (char*)TKMEM_ALLOC((size_t)len);
  if (out == NULL) return NULL;
  WideCharToMultiByte(CP_UTF8, 0, w, -1, out, len, NULL, NULL);
  return out;
}

bool_t win_file_exists(const char* path_utf8) {
  void* w = win_utf8_to_utf16(path_utf8);
  bool_t ret = FALSE;
  if (w == NULL) return FALSE;
  {
    DWORD attr = GetFileAttributesW((const wchar_t*)w);
    ret = (attr != INVALID_FILE_ATTRIBUTES) ? TRUE : FALSE;
  }
  TKMEM_FREE(w);
  return ret;
}

char* win_find_in_path(const char* name_utf8) {
  void* wname = win_utf8_to_utf16(name_utf8);
  wchar_t out[1024];
  DWORD n;
  char* result = NULL;
  if (wname == NULL) return NULL;
  n = SearchPathW(NULL, (const wchar_t*)wname, NULL, ARRAY_SIZE(out), out, NULL);
  if (n > 0 && n < ARRAY_SIZE(out)) result = win_utf16_to_utf8(out);
  TKMEM_FREE(wname);
  return result;
}
#endif /*_WIN32*/

char* env_get(const char* name) {
#ifdef _WIN32
  wchar_t buf[1024];
  DWORD n;
  void* wname;
  if (name == NULL) return NULL;
  wname = win_utf8_to_utf16(name);
  if (wname == NULL) return NULL;
  n = GetEnvironmentVariableW((const wchar_t*)wname, buf, ARRAY_SIZE(buf));
  TKMEM_FREE(wname);
  if (n == 0 || n >= ARRAY_SIZE(buf)) return NULL;
  return win_utf16_to_utf8(buf);
#else
  const char* v = getenv(name);
  return v == NULL ? NULL : xstrdup(v);
#endif
}

char* user_profile_dir(void) {
  char* p = env_get("USERPROFILE");
  if (p != NULL) return p;
  p = env_get("HOME");
  return p;
}

char* app_state_dir(void) {
  char* base = env_get("LOCALAPPDATA");
  if (base == NULL) base = user_profile_dir();
  if (base == NULL) return xstrdup(".");
  return path_join(base, "piGui");
}

int64_t now_ms(void) {
  return time_now_ms();
}

void format_relative_time(int64_t epoch_ms, char* out, size_t size) {
  int64_t diff = now_ms() - epoch_ms;
  if (diff < 0) diff = 0;
  if (diff < 60000) {
    tk_snprintf(out, size, "刚刚");
  } else if (diff < 3600000) {
    tk_snprintf(out, size, "%lld 分钟前", (long long)(diff / 60000));
  } else if (diff < 86400000) {
    tk_snprintf(out, size, "%lld 小时前", (long long)(diff / 3600000));
  } else if (diff < 604800000) {
    tk_snprintf(out, size, "%lld 天前", (long long)(diff / 86400000));
  } else {
    SYSTEMTIME st;
#ifdef _WIN32
    FILETIME ft;
    ULARGE_INTEGER ull;
    ull.QuadPart = (ULONGLONG)epoch_ms * 10000ULL;
    ft.dwLowDateTime = (DWORD)(ull.QuadPart & 0xffffffff);
    ft.dwHighDateTime = (DWORD)(ull.QuadPart >> 32);
    FileTimeToSystemTime(&ft, &st);
    tk_snprintf(out, size, "%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
#else
    tk_snprintf(out, size, "%lld d", (long long)(diff / 86400000));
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

/* ---------------- Markdown ---------------- */

void md_doc_init(md_doc_t* d) {
  d->v = NULL;
  d->n = 0;
  d->cap = 0;
}

void md_doc_free(md_doc_t* d) {
  int i;
  if (d == NULL) return;
  for (i = 0; i < d->n; i++) sb_free(&(d->v[i].text));
  TKMEM_FREE(d->v);
  md_doc_init(d);
}

static md_block_t* md_push(md_doc_t* d, md_block_type_t type, int level) {
  if (d->n == d->cap) {
    d->cap = d->cap == 0 ? 8 : d->cap * 2;
    d->v = (md_block_t*)TKMEM_REALLOC(d->v, sizeof(md_block_t) * (size_t)d->cap);
  }
  memset(&(d->v[d->n]), 0, sizeof(md_block_t));
  d->v[d->n].type = type;
  d->v[d->n].level = level;
  sb_init(&(d->v[d->n].text));
  return &(d->v[d->n++]);
}

static int is_blank(const char* s) {
  while (*s == ' ' || *s == '\t') s++;
  return *s == '\0';
}

static void trim_sb(sb_t* s) {
  size_t start = 0;
  size_t end = s->len;
  if (s->p == NULL) return;
  while (start < end && (s->p[start] == ' ' || s->p[start] == '\t' || s->p[start] == '\r')) start++;
  while (end > start &&
         (s->p[end - 1] == ' ' || s->p[end - 1] == '\t' || s->p[end - 1] == '\r' ||
          s->p[end - 1] == '\n')) {
    end--;
  }
  if (start > 0 || end < s->len) {
    memmove(s->p, s->p + start, end - start);
    s->len = end - start;
    s->p[s->len] = '\0';
  }
}

void md_parse(const char* text, md_doc_t* out) {
  const char* p;
  md_block_t* cur = NULL;
  sb_t fence;

  if (text == NULL) return;
  sb_init(&fence);
  p = text;
  while (*p != '\0') {
    const char* eol = strchr(p, '\n');
    size_t len = eol == NULL ? strlen(p) : (size_t)(eol - p);
    sb_t line;
    sb_init(&line);
    sb_set_n(&line, p, len);
    trim_sb(&line);

    if (cur != NULL && cur->type == MD_CODE) {
      if (tk_str_eq(sb_str(&line), "```")) {
        cur = NULL;
      } else {
        sb_append(&(cur->text), sb_str(&line));
        sb_append_char(&(cur->text), '\n');
      }
      sb_free(&line);
      p = eol == NULL ? p + len : eol + 1;
      continue;
    }

    if (len >= 3 &&strncmp(p, "```", 3) == 0) {
      cur = md_push(out, MD_CODE, 0);
      sb_free(&fence);
      sb_free(&line);
      p = eol == NULL ? p + len : eol + 1;
      continue;
    }

    if (is_blank(sb_str(&line))) {
      cur = NULL;
      sb_free(&line);
      p = eol == NULL ? p + len : eol + 1;
      continue;
    }

    {
      const char* t = sb_str(&line);
      int level = 0;
      while (level < 6 && t[level] == '#') level++;
      if (level > 0 && t[level] == ' ') {
        cur = md_push(out, MD_HEADING, level);
        sb_append(&(cur->text), t + level + 1);
      } else if (t[0] == '>' || t[0] == '-' || t[0] == '*' || t[0] == '+' ||
                 (t[0] >= '0' && t[0] <= '9' && t[1] == '.')) {
        if (cur == NULL || (cur->type != MD_LIST && cur->type != MD_QUOTE)) {
          cur = md_push(out, t[0] == '>' ? MD_QUOTE : MD_LIST, 0);
        }
        sb_append(&(cur->text), t);
        sb_append_char(&(cur->text), '\n');
      } else {
        if (cur == NULL || cur->type != MD_PARA) cur = md_push(out, MD_PARA, 0);
        if (cur->text.len > 0) sb_append_char(&(cur->text), ' ');
        sb_append(&(cur->text), t);
      }
    }

    sb_free(&line);
    p = eol == NULL ? p + len : eol + 1;
  }

  trim_sb(&fence);
  sb_free(&fence);
  {
    int i;
    for (i = 0; i < out->n; i++) trim_sb(&(out->v[i].text));
  }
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

bool_t env_get_bool(const char* name) {
  bool_t ret = FALSE;
  char* v = env_get(name);
  if (v == NULL) return FALSE;
  if (tk_str_eq(v, "1") || tk_str_eq(v, "true") || tk_str_eq(v, "yes") || tk_str_eq(v, "on")) {
    ret = TRUE;
  }
  TKMEM_FREE(v);
  return ret;
}

#ifdef _WIN32
static HWND g_my_hwnd = NULL;

static BOOL CALLBACK pigui_enum_window(HWND hwnd, LPARAM lparam) {
  DWORD pid = 0;
  wchar_t title[128] = {0};
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid != (DWORD)(size_t)lparam) return TRUE;
  if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
  if (GetWindowTextW(hwnd, title, ARRAY_SIZE(title)) <= 0) return TRUE;
  g_my_hwnd = hwnd;
  if (lparam == 1) ShowWindow(hwnd, SW_SHOWMAXIMIZED);
  return FALSE;
}

static HWND my_hwnd(void) {
  g_my_hwnd = NULL;
  EnumWindows(pigui_enum_window, (LPARAM)(size_t)GetCurrentProcessId());
  return g_my_hwnd;
}

bool_t os_maximize_window(void) {
  g_my_hwnd = NULL;
  return EnumWindows(pigui_enum_window, (LPARAM)1) == FALSE ? TRUE : FALSE;
}

/* DPI 感知：必须在创建窗口之前调。
 * Per-Monitor V2：跨不同 DPI 屏幕时 Windows 会重发 WM_DPICHANGED，窗口像素尺寸跟着变，
 * 我们再用 GetDpiForWindow 重算字号 —— 而不是假设 96dpi 固定像素。 */
typedef BOOL (*SetProcessDpiAwarenessContext_fn)(void* ctx);

bool_t os_set_dpi_aware(void) {
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (user32 != NULL) {
    SetProcessDpiAwarenessContext_fn fn =
        (SetProcessDpiAwarenessContext_fn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (void*)-4 */
    if (fn != NULL && fn((void*)-4)) return TRUE;
    fn = (SetProcessDpiAwarenessContext_fn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (fn != NULL && fn((void*)-3)) return TRUE; /* PER_MONITOR_AWARE */
  }
  return SetProcessDPIAware();
}

typedef UINT (*GetDpiForWindow_fn)(HWND);

float os_window_dpi_scale(void) {
  HWND hwnd = my_hwnd();
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (hwnd != NULL && user32 != NULL) {
    GetDpiForWindow_fn fn = (GetDpiForWindow_fn)GetProcAddress(user32, "GetDpiForWindow");
    if (fn != NULL) {
      UINT dpi = fn(hwnd);
      if (dpi > 0) return (float)dpi / 96.0f;
    }
  }
  return os_dpi_scale();
}
#else
bool_t os_maximize_window(void) {
  return FALSE;
}

bool_t os_set_dpi_aware(void) {
  return FALSE;
}

float os_window_dpi_scale(void) {
  return 1.0f;
}
#endif

#ifdef _WIN32
float os_dpi_scale(void) {
  HDC dc = GetDC(NULL);
  float s = 1.0f;
  if (dc != NULL) {
    int32_t dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    if (dpi > 0) s = (float)dpi / 96.0f;
  }
  if (s < 1.0f) s = 1.0f;
  return s;
}
#else
float os_dpi_scale(void) {
  return 1.0f;
}
#endif

static const char s_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char* base64_encode(const void* data, int32_t len) {
  const unsigned char* p = (const unsigned char*)data;
  int32_t o = 0;
  int32_t n = 0;
  char* out = NULL;
  if (data == NULL || len < 0) return NULL;
  out = (char*)TKMEM_ALLOC(4 * ((len + 2) / 3) + 1);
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

char* file_read_all(const char* path, int32_t* out_len) {
  FILE* fp = NULL;
  long sz = 0;
  char* buf = NULL;
  if (out_len != NULL) *out_len = 0;
  if (path == NULL) return NULL;
  fp = fopen(path, "rb");
  if (fp == NULL) return NULL;
  fseek(fp, 0, SEEK_END);
  sz = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  if (sz <= 0) {
    fclose(fp);
    return NULL;
  }
  buf = (char*)TKMEM_ALLOC((int32_t)sz + 1);
  if (buf != NULL && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
    TKMEM_FREE(buf);
    buf = NULL;
  }
  if (buf != NULL && out_len != NULL) *out_len = (int32_t)sz;
  fclose(fp);
  return buf;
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

#ifdef _WIN32
bool_t path_ensure_dir(const char* path) {
  bool_t ret = FALSE;
  wchar_t* w = win_utf8_to_utf16(path);
  if (w == NULL) return FALSE;
  ret = (SHCreateDirectoryExW(NULL, w, NULL) == ERROR_SUCCESS) ? TRUE : FALSE;
  TKMEM_FREE(w);
  return ret;
}
#else
bool_t path_ensure_dir(const char* path) {
  return (path_mkdir(path) == RET_OK) ? TRUE : FALSE;
}
#endif

bool_t str_ends_with(const char* text, const char* suffix) {
  size_t tl;
  size_t sl;
  if (text == NULL || suffix == NULL) return FALSE;
  tl = strlen(text);
  sl = strlen(suffix);
  if (sl > tl) return FALSE;
  while (sl > 0) {
    char a = text[tl - sl];
    char b = suffix[sl - 1];
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    if (a != b) return FALSE;
    sl--;
  }
  return TRUE;
}
