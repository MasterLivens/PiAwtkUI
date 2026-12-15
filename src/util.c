/**
 * \file util.c
 * \brief 小工具实现。
 */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
/* dl_iterate_phdr / dladdr 这类在 glibc 里要 _GNU_SOURCE 才声明（崩溃现场查模块要用）。 */
#define _GNU_SOURCE
#endif
#include "i18n.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <signal.h>
#include <time.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shobjidl.h> /* IFileOpenDialog：选文件夹 */
#else /*_WIN32*/
#include <errno.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <dlfcn.h>
#if defined(__linux__)
#include <link.h>
#include <ucontext.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#if defined(__GLIBC__)
#include <execinfo.h>
#define PIGUI_HAVE_BACKTRACE 1
#endif
#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#define PIGUI_HAVE_UNISTD 1
#endif
#endif /*_WIN32*/


#ifdef _WIN32
/* mingw 的头里 PSAPI 结构体有一堆 _WIN32_WINNT 门槛，这里自己声明，
 * 然后从 kernel32 取 K32GetProcessMemoryInfo（Vista 起就在 kernel32 里，不用额外链接）。 */
typedef struct {
  DWORD cb;
  SIZE_T WorkingSetSize;
  SIZE_T QuotaPeakPagedPoolUsage;
  SIZE_T QuotaPagedPoolUsage;
  SIZE_T QuotaPeakNonPagedPoolUsage;
  SIZE_T QuotaNonPagedPoolUsage;
  SIZE_T PagefileUsage;
  SIZE_T PeakPagefileUsage;
  SIZE_T PrivateUsage;
} pigui_pmc;

typedef BOOL(WINAPI* pigui_mem_fn)(HANDLE, void*, DWORD);
#endif

void mem_probe(const char* tag) {
#ifdef _WIN32
  static pigui_mem_fn fn = NULL;
  static int probed = 0;
  pigui_pmc pmc;

  if (!env_get_bool("PIGUI_MEM")) return; /* 没开 PIGUI_MEM 就不采样（以前取反写丢了，变成默认采样） */
  if (fn == NULL && !probed) {
    probed = 1;
    fn = (pigui_mem_fn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
  }
  if (fn == NULL) return;
  memset(&pmc, 0, sizeof(pmc));
  pmc.cb = sizeof(pmc);
  if (fn(GetCurrentProcess(), &pmc, (DWORD)sizeof(pmc))) {
    log_warn("piGui: 内存[%s] 工作集=%lluMB 私有页=%lluMB\n", tag == NULL ? "?" : tag,
             (unsigned long long)(pmc.WorkingSetSize >> 20),
             (unsigned long long)(pmc.PrivateUsage >> 20));
  }
#elif defined(PIGUI_HAVE_UNISTD)
  struct rusage ru;
  if (!env_get_bool("PIGUI_MEM")) return;
  if (getrusage(RUSAGE_SELF, &ru) == 0) {
    /* maxrss 单位是 KB（Linux）；这是峰值常驻，跟 Windows 的工作集不是同一个口径，
       但用来定位“启动/渲染哪个阶段吃内存”够了。 */
    log_warn("piGui: 内存[%s] 峰值常驻=%ldMB\n", tag == NULL ? "?" : tag,
             (long)(ru.ru_maxrss >> 10));
  }
#else
  (void)tag;
#endif
}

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
  FILE* f = NULL;
  long size;
  char* buf;
  size_t got;

  if (path == NULL) return NULL;
#ifdef _WIN32
  /* ANSI fopen 只认系统码页：中文用户名/非 ASCII 路径直接打不开。走 UTF-16。 */
  {
    wchar_t* wp = (wchar_t*)win_utf8_to_utf16(path);
    if (wp == NULL) return NULL;
    f = _wfopen(wp, L"rb");
    TKMEM_FREE(wp);
  }
#else
  f = fopen(path, "rb");
#endif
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
#ifdef _WIN32
  {
    wchar_t* wp = (wchar_t*)win_utf8_to_utf16(path);
    if (wp == NULL) return FALSE;
    f = _wfopen(wp, L"wb");
    TKMEM_FREE(wp);
  }
#else
  f = fopen(path, "wb");
#endif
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
#ifdef _WIN32
  struct _stat64 st;
  wchar_t* wp;
  int rc;
  if (path == NULL) return FALSE;
  wp = (wchar_t*)win_utf8_to_utf16(path);
  if (wp == NULL) return FALSE;
  rc = _wstat64(wp, &st);
  TKMEM_FREE(wp);
  if (rc != 0) return FALSE;
  return (st.st_mode & S_IFDIR) != 0 ? TRUE : FALSE;
#else
  struct stat st;
  if (path == NULL) return FALSE;
  if (stat(path, &st) != 0) return FALSE;
  return (st.st_mode & S_IFDIR) != 0 ? TRUE : FALSE;
#endif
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

/* 文件存在与否：界面到处在用（会话还在不在、附件还在不在）。
 * Windows 走宽字符接口，其它平台路径本来就是 UTF-8 字节串，直接 stat。 */
bool_t os_file_exists(const char* path_utf8) {
#ifdef _WIN32
  return win_file_exists(path_utf8);
#else
  struct stat st;
  if (path_utf8 == NULL) return FALSE;
  return stat(path_utf8, &st) == 0 ? TRUE : FALSE;
#endif
}

char* os_find_in_path(const char* name_utf8) {
#ifdef _WIN32
  return win_find_in_path(name_utf8);
#else
  const char* path;
  const char* p;
  if (name_utf8 == NULL) return NULL;
  /* 已经给了路径（含 '/'）：能执行就用它，不需要查 PATH。 */
  if (strchr(name_utf8, '/') != NULL) {
    return access(name_utf8, X_OK) == 0 ? xstrdup(name_utf8) : NULL;
  }
  path = getenv("PATH");
  if (path == NULL || path[0] == '\0') return NULL;
  p = path;
  while (*p != '\0') {
    const char* e = strchr(p, ':');
    size_t len = (e == NULL) ? strlen(p) : (size_t)(e - p);
    char* cand;
    if (len == 0) len = 1; /* 空段 = 当前目录（PATH 的老约定） */
    if (len > 1024) len = 1024;
    {
      char dir[1025];
      memcpy(dir, p, len);
      dir[len] = '\0';
      if (dir[0] == '\0') dir[0] = '.';
      cand = path_join(dir, name_utf8);
    }
    if (cand != NULL) {
      if (access(cand, X_OK) == 0) return cand;
      TKMEM_FREE(cand);
    }
    if (e == NULL) break;
    p = e + 1;
  }
  return NULL;
#endif
}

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
  char* out;
  if (base == NULL) base = user_profile_dir();
  if (base == NULL) return xstrdup(".");
  out = path_join(base, "piGui");
  TKMEM_FREE(base); /* 以前 base 没人释放：每次调用泄一份 */
  return out;
}

/* ==================== 启动日志（每次都写；崩了也留现场） ==================== */
/*
 * 没装 pi 的机器、DPI 不一样的机器、显卡驱动不一样的机器……出问题光看屏幕上一闪而过没用，
 * 所以每次启动都写一个日志文件：
 *   1) 钩住 AWTK 的 log_debug/log_info/log_warn/log_error（AWTK 内部打的也进来）；
 *   2) 自己这边用 app_logf 记关键步骤（资源目录、字体、pi 找没找到、窗口、会话扫描）；
 *   3) 崩了记下异常代码 + 指令地址 + 所在模块和偏移 + 栈上扫出来的返回地址偏移，
 *      回来用 addr2line 就能定位到源码行。
 * 路径：优先 exe 旁边 pigui.log，其次 %LOCALAPPDATA%\piGui\pigui.log，再次 %TEMP%\piGui\pigui.log。
 * PIGUI_LOG=<路径> 可以指定；PIGUI_NOLOG=1 不写文件。
 */
#ifndef PIGUI_VERSION
#define PIGUI_VERSION "0.0.0-dev"
#endif

#define LOG_PATH_MAX (MAX_PATH * 3)
#define LOG_LINE_MAX 4096

static char s_log_path[LOG_PATH_MAX];
#ifdef _WIN32
static HANDLE s_logf = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION s_log_lock;
#define LOGF_INVALID INVALID_HANDLE_VALUE
#else /*_WIN32*/
static FILE* s_logf = NULL;
static pthread_mutex_t s_log_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOGF_INVALID NULL
#endif /*_WIN32*/
static bool_t s_log_lock_ok = FALSE;

static bool_t log_lock(void) {
  if (!s_log_lock_ok) return FALSE;
#ifdef _WIN32
  /* 崩溃现场里可能正拿着这把锁的就是出事线程：用 Try，拿不到就直接裸写，
   * 绝不能在这里等死（等锁 = 崩的时候日志一条都留不下）。 */
  if (!TryEnterCriticalSection(&s_log_lock)) return FALSE;
#else
  if (pthread_mutex_trylock(&s_log_lock) != 0) return FALSE;
#endif
  return TRUE;
}

static void log_unlock(bool_t locked) {
  if (!locked) return;
#ifdef _WIN32
  LeaveCriticalSection(&s_log_lock);
#else
  pthread_mutex_unlock(&s_log_lock);
#endif
}

static void log_write_raw(const char* s, int32_t n) {
#ifdef _WIN32
  DWORD wr = 0;
  if (s_logf == LOGF_INVALID || s == NULL || n <= 0) return;
  /* 同步句柄不能传 NULL 的 lpNumberOfBytesWritten（Win32 约定） */
  WriteFile(s_logf, s, (DWORD)n, &wr, NULL);
  FlushFileBuffers(s_logf);
#else
  if (s_logf == LOGF_INVALID || s == NULL || n <= 0) return;
  fwrite(s, 1, (size_t)n, s_logf);
  fflush(s_logf);
#endif
}

static void log_stamp(char* out, int32_t cap) {
  /* 不能用 AWTK 的 time_now_ms()：日志在 tk_init 之前就开，那时它的计时模块还没装好，
     调用会打空指针（实测就是双击闪退的那个原因）。所以时间戳自己拿。 */
#ifdef _WIN32
  SYSTEMTIME st;
  GetLocalTime(&st);
  snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d.%03d", (int)st.wYear, (int)st.wMonth,
           (int)st.wDay, (int)st.wHour, (int)st.wMinute, (int)st.wSecond, (int)st.wMilliseconds);
#else
  time_t t = time(NULL);
  struct tm tmv;
  tmv = *localtime(&t);
  snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d.000", tmv.tm_year + 1900, tmv.tm_mon + 1,
           tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
#endif
}

static const char* log_level_name(tk_log_level_t level) {
  switch (level) {
    case LOG_LEVEL_DEBUG:
      return "DEBUG";
    case LOG_LEVEL_INFO:
      return "INFO";
    case LOG_LEVEL_WARN:
      return "WARN";
    case LOG_LEVEL_ERROR:
      return "ERROR";
    default:
      return "OTHER";
  }
}

/* AWTK 的宏里是 log_notify(...) 然后 printf(...)，所以钩子只负责写文件，屏幕上照旧。 */
static ret_t log_hook(void* ctx, tk_log_level_t level, const char* format, va_list ap) {
  char stamp[40];
  char msg[LOG_LINE_MAX];
  char line[LOG_LINE_MAX + 64];
  va_list ap2;
  int32_t n, m, total;
  (void)ctx;
  va_copy(ap2, ap);
  n = vsnprintf(msg, sizeof(msg), format, ap2);
  va_end(ap2);
  if (n < 0) return RET_OK;
  n = (int32_t)strlen(msg);
  while (n > 0 && (msg[n - 1] == '\n' || msg[n - 1] == '\r')) msg[--n] = '\0';
  log_stamp(stamp, sizeof(stamp));
  m = (int32_t)snprintf(line, sizeof(line), "%s [%-5s] %s\r\n", stamp, log_level_name(level), msg);
  if (m < 0 || m >= (int32_t)sizeof(line)) m = (int32_t)strlen(line);
  total = m;
  {
    bool_t lk = log_lock();
    log_write_raw(line, total);
    log_unlock(lk);
  }
  return RET_OK;
}

const char* app_log_path(void) {
  return s_log_path[0] == '\0' ? "(没写成文件)" : s_log_path;
}

static bool_t log_try_open(const char* path) {
#ifdef _WIN32
  wchar_t* w;
  HANDLE h;
  if (path == NULL || path[0] == '\0') return FALSE;
  w = win_utf8_to_utf16(path);
  if (w == NULL) return FALSE;
  /* FILE_APPEND_DATA：写永远落在文件尾（系统保证）。GPU 版转交给软件渲染版时两个进程会
     同时写同一个日志文件，用 GENERIC_WRITE 各自的文件指针会互相盖掉对方的行。 */
  h = CreateFileW(w, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                  FILE_ATTRIBUTE_NORMAL, NULL);
  TKMEM_FREE(w);
  if (h == INVALID_HANDLE_VALUE) {
    fprintf(stderr, "piGui: 日志写不了 %s（错误 %lu）\n", path, (unsigned long)GetLastError());
    return FALSE;
  }
  SetFilePointer(h, 0, NULL, FILE_END);
  s_logf = h;
  snprintf(s_log_path, sizeof(s_log_path), "%s", path);
  return TRUE;
#else
  FILE* f;
  if (path == NULL || path[0] == '\0') return FALSE;
  /* "ab"：追加写（跟 Windows 那边用 FILE_APPEND_DATA 同一个意思）。
     打开后不用 Seek：追加模式由系统保证写到尾部。 */
  f = fopen(path, "ab");
  if (f == NULL) {
    fprintf(stderr, "piGui: 日志写不了 %s（%s）\n", path, strerror(errno));
    return FALSE;
  }
  s_logf = f;
  snprintf(s_log_path, sizeof(s_log_path), "%s", path);
  return TRUE;
#endif
}

/* 本 exe 的完整路径（UTF-8）。Windows 必须走 GetModuleFileNameW（中文目录里 A 接口会乱码）。 */
static bool_t log_exe_path(char* exe, int32_t cap) {
  if (exe == NULL || cap <= 0) return FALSE;
  exe[0] = '\0';
#ifdef _WIN32
  {
    wchar_t wexe[MAX_PATH * 2];
    DWORD wn = GetModuleFileNameW(NULL, wexe, (DWORD)(cap - 1));
    if (wn > 0 && wn < (DWORD)(cap - 1)) {
      char* u8 = win_utf16_to_utf8(wexe);
      if (u8 != NULL) {
        tk_strncpy(exe, u8, (size_t)cap - 1);
        TKMEM_FREE(u8);
      }
    }
  }
#else
  /* Linux：AWTK 的 path_exe 走 /proc/self/exe（软链接已解析）。 */
  if (path_exe(exe) != RET_OK) return FALSE;
#endif
  return exe[0] != '\0' ? TRUE : FALSE;
}

/* 日志目录的最后一档退路：Windows 是 %TEMP%\piGui，其仙平台是 $TMPDIR（没有就 /tmp）。 */
static char* log_tmp_base(void) {
#ifdef _WIN32
  char* tmp = env_get("TEMP"); /* ANSI getenv 对非 ASCII 路径会坏 */
  if (tmp == NULL || tmp[0] == '\0') {
    if (tmp != NULL) TKMEM_FREE(tmp);
    tmp = env_get("TMP");
  }
  return tmp;
#else
  char* tmp = env_get("TMPDIR");
  if (tmp == NULL || tmp[0] == '\0') {
    if (tmp != NULL) TKMEM_FREE(tmp);
    tmp = xstrdup("/tmp");
  }
  return tmp;
#endif
}

static void log_puts_raw(const char* s) {
  bool_t lk = log_lock();
  log_write_raw(s, (int32_t)strlen(s));
  log_unlock(lk);
}

void app_log_open(const char* argv0) {
  char exe[MAX_PATH * 2];
  size_t n;
  (void)argv0;
  if (s_logf != LOGF_INVALID) return;
#ifdef _WIN32
  InitializeCriticalSection(&s_log_lock);
#endif
  s_log_lock_ok = TRUE;
  if (env_get_bool("PIGUI_NOLOG")) return;

  {
    char* env = env_get("PIGUI_LOG");
    bool_t opened = FALSE;
    if (env != NULL && env[0] != '\0') opened = log_try_open(env);
    if (env != NULL) TKMEM_FREE(env);
    if (opened) goto ok;
  }
  /* 模块路径要走宽字接口：exe 放在中文目录里时 GetModuleFileNameA 会乱码，
   * 日志就写错了地方。 */
  log_exe_path(exe, (int32_t)sizeof(exe));
  n = strlen(exe);
  if (n > 0 && n < sizeof(exe) - 1) {
    char* slash = strrchr(exe, '\\');
    if (slash == NULL) slash = strrchr(exe, '/');
    if (slash != NULL) {
      char* dir;
      *slash = '\0';
      dir = path_join(exe, "pigui.log");
      if (log_try_open(dir)) {
        TKMEM_FREE(dir);
        goto ok;
      }
      TKMEM_FREE(dir);
    }
  }
  {
    char* base = app_state_dir();
    if (base != NULL) {
      char* p = path_join(base, "pigui.log");
      path_ensure_dir(base);
      if (log_try_open(p)) {
        TKMEM_FREE(p);
        TKMEM_FREE(base);
        goto ok;
      }
      TKMEM_FREE(p);
      TKMEM_FREE(base);
    }
  }
  {
    char* tmp = log_tmp_base();
    if (tmp != NULL) {
      char* p = path_join(tmp, "piGui");
      char* q = path_join(p, "pigui.log");
      path_ensure_dir(p);
      if (log_try_open(q)) {
        TKMEM_FREE(q);
        TKMEM_FREE(p);
        TKMEM_FREE(tmp);
        goto ok;
      }
      TKMEM_FREE(q);
      TKMEM_FREE(p);
      TKMEM_FREE(tmp);
    }
  }
  fprintf(stderr, "piGui: 日志文件写不了，只能往屏幕上打\n");
  return;

ok: {
  char stamp[40];
  char line[256];
  log_stamp(stamp, sizeof(stamp));
  snprintf(line, sizeof(line), "\n%s [STEP ] ===== piGui %s 启动 =====\r\n", stamp, PIGUI_VERSION);
  log_puts_raw(line);
  log_info("piGui: 日志文件 %s\n", app_log_path());
}
}

void app_logf(const char* fmt, ...) {
  char stamp[40];
  char msg[LOG_LINE_MAX];
  char line[LOG_LINE_MAX + 64];
  va_list ap;
  int32_t n, m;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  log_stamp(stamp, sizeof(stamp));
  n = (int32_t)strlen(msg);
  while (n > 0 && (msg[n - 1] == '\n' || msg[n - 1] == '\r')) msg[--n] = '\0';
  m = (int32_t)snprintf(line, sizeof(line), "%s [STEP ] %s\r\n", stamp, msg);
  if (m < 0 || m >= (int32_t)sizeof(line)) m = (int32_t)strlen(line);
  {
    bool_t lk = log_lock();
    log_write_raw(line, m);
    log_unlock(lk);
  }
  printf("%s\n", msg);
  fflush(stdout);
}

void app_log_flush(void) {
  if (s_logf == LOGF_INVALID) return;
#ifdef _WIN32
  FlushFileBuffers(s_logf);
#else
  fflush(s_logf);
#endif
}

/* ---------- 这台机器到底有没有 OpenGL（没显卡驱动时 Windows 只给 GDI Generic 1.1） ---------- */
/* 不靠 SDL/AWTK，直接用 WGL 探一下：这样在 tk_init 之前就能知道，能好好报错，
   而不是让 AWTK 的 GPU 渲染器去调一个空函数指针（那个崩法完全看不出原因）。
   都是现场取函数地址，不用多链接 opengl32/gdi32。 */
#ifdef _WIN32
#define GL_PROBE_VENDOR 0x1F00
#define GL_PROBE_RENDERER 0x1F01
#define GL_PROBE_VERSION 0x1F02

typedef const char*(APIENTRY* fn_glGetString)(uint32_t name);
typedef HGLRC(WINAPI* fn_wglCreateContext)(HDC);
typedef BOOL(WINAPI* fn_wglMakeCurrent)(HDC, HGLRC);
typedef BOOL(WINAPI* fn_wglDeleteContext)(HGLRC);
typedef int(WINAPI* fn_choosePixelFormat)(HDC, const PIXELFORMATDESCRIPTOR*);
typedef int(WINAPI* fn_setPixelFormat)(HDC, int, const PIXELFORMATDESCRIPTOR*);

bool_t os_gl_probe(int32_t* major, int32_t* minor, char* renderer, int32_t cap) {
  HMODULE gl = LoadLibraryA("opengl32.dll");
  HMODULE gdi = LoadLibraryA("gdi32.dll");
  WNDCLASSEXA wc;
  ATOM atom = 0;
  HWND hwnd = NULL;
  HDC dc = NULL;
  HGLRC rc = NULL;
  PIXELFORMATDESCRIPTOR pfd;
  const char* ver = NULL;
  const char* rend = NULL;
  const char* vend = NULL;
  char ver_buf[64] = {0};
  char rend_buf[128] = {0};
  char vend_buf[128] = {0};

  if (major != NULL) *major = 0;
  if (minor != NULL) *minor = 0;
  if (renderer != NULL && cap > 0) renderer[0] = '\0';
  if (gl == NULL || gdi == NULL) {
    /* 只到一个得了另一个也得放：这两句柄一直拿着就是泄漏 */
    if (gl != NULL) FreeLibrary(gl);
    if (gdi != NULL) FreeLibrary(gdi);
    return FALSE;
  }

  memset(&wc, 0, sizeof(wc));
  wc.cbSize = sizeof(wc);
  wc.style = CS_OWNDC;
  wc.lpfnWndProc = DefWindowProcA;
  wc.hInstance = GetModuleHandleA(NULL);
  wc.lpszClassName = "piGuiGlProbe";
  atom = RegisterClassExA(&wc);
  hwnd = CreateWindowExA(0, wc.lpszClassName, "piGui 探 OpenGL", WS_OVERLAPPEDWINDOW, -32000, -32000,
                         64, 64, NULL, NULL, wc.hInstance, NULL);
  if (hwnd == NULL) {
    if (atom != 0) UnregisterClassA(wc.lpszClassName, wc.hInstance);
    FreeLibrary(gl);
    FreeLibrary(gdi);
    return FALSE;
  }
  dc = GetDC(hwnd);
  memset(&pfd, 0, sizeof(pfd));
  pfd.nSize = sizeof(pfd);
  pfd.nVersion = 1;
  pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  pfd.iPixelType = PFD_TYPE_RGBA;
  pfd.cColorBits = 32;
  pfd.cDepthBits = 24;
  pfd.iLayerType = PFD_MAIN_PLANE;

  if (dc != NULL) {
    fn_choosePixelFormat p_choose = (fn_choosePixelFormat)GetProcAddress(gdi, "ChoosePixelFormat");
    fn_setPixelFormat p_set = (fn_setPixelFormat)GetProcAddress(gdi, "SetPixelFormat");
    fn_wglCreateContext p_create = (fn_wglCreateContext)GetProcAddress(gl, "wglCreateContext");
    fn_wglMakeCurrent p_current = (fn_wglMakeCurrent)GetProcAddress(gl, "wglMakeCurrent");
    fn_wglDeleteContext p_del = (fn_wglDeleteContext)GetProcAddress(gl, "wglDeleteContext");
    fn_glGetString p_str = (fn_glGetString)GetProcAddress(gl, "glGetString");
    int fmt = p_choose == NULL ? 0 : p_choose(dc, &pfd);
    if (fmt != 0 && p_set != NULL && p_set(dc, fmt, &pfd) && p_create != NULL) {
      rc = p_create(dc);
      if (rc != NULL && p_current != NULL && p_current(dc, rc) && p_str != NULL) {
        /* glGetString 的字符串属于这个上下文：必须在删上下文之前拷走，
         * 不然下面读的是已释放内存（UAF）。 */
        const char* v = p_str(GL_PROBE_VERSION);
        const char* r = p_str(GL_PROBE_RENDERER);
        const char* vd = p_str(GL_PROBE_VENDOR);
        if (v != NULL) { strncpy(ver_buf, v, sizeof(ver_buf) - 1); ver_buf[sizeof(ver_buf) - 1] = '\0'; ver = ver_buf; }
        if (r != NULL) { strncpy(rend_buf, r, sizeof(rend_buf) - 1); rend_buf[sizeof(rend_buf) - 1] = '\0'; rend = rend_buf; }
        if (vd != NULL) { strncpy(vend_buf, vd, sizeof(vend_buf) - 1); vend_buf[sizeof(vend_buf) - 1] = '\0'; vend = vend_buf; }
      }
    }
    if (rc != NULL) {
      if (p_current != NULL) p_current(NULL, NULL);
      if (p_del != NULL) p_del(rc);
    }
    ReleaseDC(hwnd, dc);
  }
  DestroyWindow(hwnd);
  if (atom != 0) UnregisterClassA(wc.lpszClassName, wc.hInstance);

  if (ver == NULL) {
    FreeLibrary(gl);
    FreeLibrary(gdi);
    return FALSE;
  }
  if (major != NULL && minor != NULL) sscanf(ver, "%d.%d", (int*)major, (int*)minor);
  if (renderer != NULL && cap > 0) {
    snprintf(renderer, cap, "%s / %s（版本串 %s）", rend == NULL ? "?" : rend,
             vend == NULL ? "?" : vend, ver);
  }
  FreeLibrary(gl); /* 探一次就完：dll 句柄别老拿着 */
  FreeLibrary(gdi);
  return TRUE;
}

bool_t os_module_file(const char* name_utf8, char* out, int32_t cap) {
  wchar_t* w;
  HMODULE h;
  wchar_t path[MAX_PATH + 2];
  char* u8;
  if (name_utf8 == NULL || out == NULL || cap < 1) return FALSE;
  out[0] = '\0';
  w = win_utf8_to_utf16(name_utf8);
  if (w == NULL) return FALSE;
  h = GetModuleHandleW((const wchar_t*)w);
  TKMEM_FREE(w);
  if (h == NULL) return FALSE;
  if (GetModuleFileNameW(h, path, MAX_PATH) == 0) return FALSE;
  u8 = win_utf16_to_utf8(path);
  if (u8 == NULL) return FALSE;
  snprintf(out, cap, "%s", u8);
  TKMEM_FREE(u8);
  return TRUE;
}

void os_message_box(const char* text_utf8, const char* title_utf8) {
  wchar_t* wtext;
  wchar_t* wtitle;
  if (text_utf8 == NULL || env_get_bool("PIGUI_NO_MSGBOX")) return;
  wtext = win_utf8_to_utf16(text_utf8);
  wtitle = win_utf8_to_utf16(title_utf8 == NULL ? "piGui" : title_utf8);
  if (wtext != NULL) {
    MessageBoxW(NULL, (const wchar_t*)wtext, (const wchar_t*)(wtitle == NULL ? L"piGui" : wtitle),
                MB_OK | MB_ICONWARNING | MB_TOPMOST);
  }
  TKMEM_FREE(wtext);
  TKMEM_FREE(wtitle);
}

bool_t os_open_url(const char* url) {
  wchar_t* wurl;
  HINSTANCE r;
  if (url == NULL || (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)) {
    return FALSE;
  }
  wurl = (wchar_t*)win_utf8_to_utf16(url);
  if (wurl == NULL) return FALSE;
  r = ShellExecuteW(NULL, L"open", wurl, NULL, NULL, SW_SHOWNORMAL);
  TKMEM_FREE(wurl);
  return ((INT_PTR)r > 32) ? TRUE : FALSE;
}
#else /*_WIN32*/

/* ---------- 非 Windows：把 OpenGL / DPI 真正探出来 ----------
 * Windows 那边靠 WGL + GetDpiForWindow；这里同思路：自己探，不靠 SDL/AWTK，
 * 并且所有函数都是运行时 dlopen 取地址（跟 Windows 用 LoadLibrary/GetProcAddress 一致）。
 * Xlib 头只在 PIGUI_X11（CMake 探测到 X11/Xlib.h 时定义）下引；没探到时下面退回 96dpi/无 GL，
 * 并在日志里说清楚是“没 X11 支持”，不是“这台机器没 OpenGL”。 */
#define GL_PROBE_VENDOR 0x1F00
#define GL_PROBE_RENDERER 0x1F01
#define GL_PROBE_VERSION 0x1F02
#ifdef PIGUI_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h> /* XVisualInfo / XSetWindowAttributes：GL 探验要按选中的可视化建窗口 */
#include <X11/Xatom.h>

typedef struct _x11_t {
  void* lib;
  Display* (*x_OpenDisplay)(const char* name);
  int (*x_CloseDisplay)(Display* display);
  int (*x_DefaultScreen)(Display* display);
  Window (*x_RootWindow)(Display* display, int screen);
  Window (*x_DefaultRootWindow)(Display* display);
  int (*x_DisplayWidth)(Display* display, int screen);
  int (*x_DisplayHeight)(Display* display, int screen);
  int (*x_DisplayWidthMM)(Display* display, int screen);
  int (*x_DisplayHeightMM)(Display* display, int screen);
  char* (*x_ResourceManagerString)(Display* display);
  char* (*x_ScreenResourceString)(Screen* screen);
  Screen* (*x_ScreenOfDisplay)(Display* display, int screen_number);
  char* (*x_GetDefault)(Display* display, const char* res_name, const char* res_class);
  Atom (*x_InternAtom)(Display* display, const char* atom_name, int only_if_exists);
  char* (*x_GetAtomName)(Display* display, Atom atom);
  Window (*x_GetSelectionOwner)(Display* display, Atom selection);
  /* 参数顺序按 Xlib.h 原样（末尾三个：nitems_return、bytes_after_return、prop_return）：
       int XGetWindowProperty(Display*, Window w, Atom property, long long_offset,
            long long_length, Bool delete, Atom req_type,
            Atom* actual_type_return, int* actual_format_return,
            unsigned long* nitems_return, unsigned long* bytes_after_return,
            unsigned char** prop_return);
     这三个都是指针，写反了编译器不报错，但 Xlib 会把“条目数”写进存数据的变量里，
     紧接着 XFree(1) 就是段错（实测在 libX11 里崩）。
     顺序以 Xlib.h 为准：nitems_return, bytes_after_return, prop_return
     （网上那份 man 页把后两个写成反的，别照抄）。 */
  int (*x_GetWindowProperty)(Display* display, Window w, Atom property, long prop_offset,
                             long prop_length, int delete, Atom req_type, Atom* actual_type,
                             int* actual_format, unsigned long* nitems, unsigned long* bytes_after,
                             unsigned char** prop);
  int (*x_GetWindowAttributes)(Display* display, Window w, XWindowAttributes* attribs_return);
  int (*x_SetErrorHandler)(int (*handler)(Display*, XErrorEvent*));
  Window (*x_CreateSimpleWindow)(Display* display, Window parent, int x, int y, unsigned int w,
                               unsigned int h, unsigned int border, unsigned long bg,
                               unsigned long fg);
  Colormap (*x_CreateColormap)(Display* display, Window w, Visual* visual, int alloc);
  Window (*x_CreateWindow)(Display* display, Window parent, int x, int y, unsigned int w,
                           unsigned int h, unsigned int border_width, int depth, unsigned int wc,
                           Visual* visual, unsigned long valuemask,
                           XSetWindowAttributes* attributes);
  int (*x_FreeColormap)(Display* display, Colormap cmap);
  int (*x_DestroyWindow)(Display* display, Window w);
  int (*x_SendEvent)(Display* display, Window dest, int propagate, long mask, XEvent* event);
  int (*x_Sync)(Display* display, int flush);
  int (*x_MoveResizeWindow)(Display* display, Window w, int x, int y, unsigned int w_, unsigned int h_);
  int (*x_QueryTree)(Display* display, Window w, Window* root_return, Window* parent_return,
                   Window** children_return, unsigned int* nchildren_return);
  int (*x_XGetErrorText)(Display* display, int code, char* buffer, int nbytes);
  void (*x_Free)(void* data); /* XFree：上面那些查询返的内存都由 Xlib 分配 */
} x11_t;

static x11_t s_x11;
static bool_t s_x11_tried = FALSE;
/* 连接开着不关：DPI 是定时查的（跳屏要重算），每次重新连一太贵。进程退出时系统回收。 */
static Display* s_x11_dpy = NULL;

static int x11_quiet_error(Display* display, XErrorEvent* ev) {
  /* 属性/窗口查询遇到并发销毁（WM 正在改窗口）不能把进程带下去：吐下就继续。 */
  (void)display;
  (void)ev;
  return 0;
}

static const x11_t* x11_api(void) {
  if (s_x11_tried) return s_x11.lib != NULL ? &s_x11 : NULL;
  s_x11_tried = TRUE;
  /* libSDL2 已经把 libX11 带进进程了：dlopen 拿到的是同一份，不会开第二套 Xlib。 */
  s_x11.lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_GLOBAL);
  if (s_x11.lib == NULL) s_x11.lib = dlopen("libX11.so", RTLD_LAZY | RTLD_GLOBAL);
  if (s_x11.lib == NULL) {
    log_warn("piGui: 找不到 libX11（%s）：拿不到屏幕 DPI，也无法最大化窗口\n",
             dlerror() == NULL ? "?" : dlerror());
    return NULL;
  }
#define X11_LOAD(field, sym) \
  s_x11.x_##field = (__typeof__(s_x11.x_##field))dlsym(s_x11.lib, sym)
  X11_LOAD(OpenDisplay, "XOpenDisplay");
  X11_LOAD(CloseDisplay, "XCloseDisplay");
  X11_LOAD(DefaultScreen, "XDefaultScreen");
  X11_LOAD(RootWindow, "XRootWindow");
  X11_LOAD(DefaultRootWindow, "XDefaultRootWindow");
  X11_LOAD(DisplayWidth, "XDisplayWidth");
  X11_LOAD(DisplayHeight, "XDisplayHeight");
  X11_LOAD(DisplayWidthMM, "XDisplayWidthMM");
  X11_LOAD(DisplayHeightMM, "XDisplayHeightMM");
  X11_LOAD(ResourceManagerString, "XResourceManagerString");
  X11_LOAD(ScreenResourceString, "XScreenResourceString");
  X11_LOAD(GetDefault, "XGetDefault");
  X11_LOAD(InternAtom, "XInternAtom");
  X11_LOAD(GetAtomName, "XGetAtomName");
  X11_LOAD(GetSelectionOwner, "XGetSelectionOwner");
  X11_LOAD(GetWindowProperty, "XGetWindowProperty");
  X11_LOAD(GetWindowAttributes, "XGetWindowAttributes");
  X11_LOAD(GetWindowAttributes, "XGetWindowAttributes");
  X11_LOAD(SetErrorHandler, "XSetErrorHandler");
  X11_LOAD(CreateSimpleWindow, "XCreateSimpleWindow");
  X11_LOAD(CreateColormap, "XCreateColormap");
  X11_LOAD(CreateWindow, "XCreateWindow");
  X11_LOAD(FreeColormap, "XFreeColormap");
  X11_LOAD(DestroyWindow, "XDestroyWindow");
  X11_LOAD(SendEvent, "XSendEvent");
  X11_LOAD(Sync, "XSync");
  X11_LOAD(MoveResizeWindow, "XMoveResizeWindow");
  X11_LOAD(QueryTree, "XQueryTree");
  X11_LOAD(Free, "XFree");
#undef X11_LOAD
  if (s_x11.x_OpenDisplay == NULL || s_x11.x_DefaultScreen == NULL || s_x11.x_DisplayWidth == NULL ||
      s_x11.x_DisplayWidthMM == NULL) {
    log_warn("piGui: libX11 里少了必要的函数：拿不到屏幕 DPI\n");
    return NULL;
  }
  return &s_x11;
}

/* 释放 Xlib 给的缓冲（不链 libX11，所以不能用 XFree 宏，只能走取到的函数指针）。 */
static void x11_free(const x11_t* api, void* p) {
  if (p == NULL) return;
  if (api != NULL && api->x_Free != NULL) api->x_Free(p);
}

/* 自己的 X 连接（探 DPI / 探 GL / 最大化都用它）。失败返回 NULL（没 DISPLAY / X 挂了）。 */
static Display* x11_dpy(const x11_t** api_out) {
  const x11_t* api = x11_api();
  if (api_out != NULL) *api_out = api;
  if (api == NULL) return NULL;
  if (s_x11_dpy == NULL) {
    s_x11_dpy = api->x_OpenDisplay(NULL);
    if (s_x11_dpy == NULL) {
      log_debug("piGui: 连不上 X 服务器（DISPLAY=%s）\n",
                getenv("DISPLAY") == NULL ? "(未设)" : getenv("DISPLAY"));
      return NULL;
    }
    if (api->x_SetErrorHandler != NULL) api->x_SetErrorHandler(x11_quiet_error);
  }
  return s_x11_dpy;
}

/* 在一份 X 资源串里找 “Xft.dpi: <数>”（RESOURCE_MANAGER / SCREEN_RESOURCES 就这个格式）。 */
static bool_t xft_dpi_from_resources(const char* res, float* out) {
  const char* p = res;
  if (res == NULL || out == NULL) return FALSE;
  while ((p = strstr(p, "Xft.dpi")) != NULL) {
    const char* q = p + 7;
    while (*q == ' ' || *q == '\t' || *q == ':') q++;
    if (*q != '\0') {
      char* end = NULL;
      double v = strtod(q, &end);
      if (end != q && v >= 20.0 && v <= 1000.0) {
        *out = (float)v;
        return TRUE;
      }
    }
    p = (q > p) ? q : p + 7;
  }
  return FALSE;
}

/* 把根窗上的一个文本属性整份拿下来（X11 的 RESOURCE_MANAGER / SCREEN_RESOURCES 就是根窗属性）。
 * 返自己分配的 NUL 结尾串（调用方 TKMEM_FREE），拿不到返 NULL。
 * 为什么不直接用 XResourceManagerString()：那份数据库是“懒加载 + 只加载一次”，
 * 先叫 XScreenResourceString() 会把连接里的加载标记立起来，之后 XResourceManagerString()
 * 永远返 NULL（实测：xrdb 设了 Xft.dpi 也读不到）。属性自已是去 X 服务器读的，没这个坑。 */
static char* x11_root_prop_text(const x11_t* api, Display* dpy, const char* prop_name) {
  Atom prop;
  Atom actual = None;
  unsigned char* data = NULL;
  unsigned long nitems = 0, after = 0;
  int fmt = 0;
  Window root;
  char* out = NULL;

  if (api->x_InternAtom == NULL || api->x_GetWindowProperty == NULL) return NULL;
  root = api->x_DefaultRootWindow != NULL ? api->x_DefaultRootWindow(dpy)
                                          : api->x_RootWindow(dpy, api->x_DefaultScreen(dpy));
  if (root == None) return NULL;
  prop = api->x_InternAtom(dpy, prop_name, 0);
  if (prop == None) return NULL;
  /* long_length 的单位是 4 字节：65536 就是最多拿 256KB（ RESOURCE_MANAGER 一般不会过这个数） */
  if (api->x_GetWindowProperty(dpy, root, prop, 0, 65536, 0, AnyPropertyType, &actual, &fmt, &nitems,
                               &after, &data) != Success ||
      fmt != 8 || data == NULL || nitems == 0) {
    x11_free(api, data);
    return NULL;
  }
  out = TKMEM_ZALLOCN(char, nitems + 1);
  if (out != NULL) memcpy(out, data, nitems);
  x11_free(api, data);
  return out;
}

/* XSETTINGS（GNOME/XFCE 的 xsettings daemon 把 Xft/DPI 经这条通道发出来）。
 * 位置：选择子 _XSETTINGS_S<screen> 的拥有者窗口上的 _XSETTINGS_SETTINGS 属性。
 * 格式：头 4+4+4，然后 n 个条目；整数条目值占 4 字节；Xft/DPI 的单位是 1/1024 dpi。 */
static float xsettings_xft_dpi(const x11_t* api, Display* dpy, int screen) {
  char sel_name[64];
  Atom sel, prop, type;
  Window owner;
  unsigned char* data = NULL;
  unsigned long nitems = 0, bytes_after = 0;
  Atom actual_type = None; /* Xlib 无条件写这个输出参数：传 NULL 就是在 libX11 里写空指针 */
  int fmt = 0;
  float ret = 0.0f;

  if (api->x_InternAtom == NULL || api->x_GetSelectionOwner == NULL ||
      api->x_GetWindowProperty == NULL) {
    return 0.0f;
  }
  tk_snprintf(sel_name, sizeof(sel_name), "_XSETTINGS_S%d", screen);
  sel = api->x_InternAtom(dpy, sel_name, 0);
  prop = api->x_InternAtom(dpy, "_XSETTINGS_SETTINGS", 0);
  type = api->x_InternAtom(dpy, "_XSETTINGS_SETTINGS", 0);
  if (sel == None || prop == None) return 0.0f;
  owner = api->x_GetSelectionOwner(dpy, sel);
  if (owner == None) return 0.0f;
  if (api->x_GetWindowProperty(dpy, owner, prop, 0, 4096, 0, type, &actual_type, &fmt, &nitems,
                               &bytes_after, &data) != Success ||
      data == NULL || fmt != 8 || nitems < 12) {
    x11_free(api, data);
    return 0.0f;
  }
  {
    /* XSETTINGS 自带字节序标志；本机是小端，不是小端就放弃（不猜）。 */
    const unsigned char* b = (const unsigned char*)data;
    size_t n = (size_t)nitems;
    size_t o = 0;
    size_t count = 0;
    int big = (b[0] == 'B') ? 1 : 0;
    if (b[0] != 'B' && b[0] != 'l') goto done;
    if (big) goto done;
    count = (size_t)((uint32_t)b[8] | ((uint32_t)b[9] << 8) | ((uint32_t)b[10] << 16) |
                     ((uint32_t)b[11] << 24));
    o = 12;
    while (count-- > 0 && o + 4 <= n) {
      unsigned char vtype = b[o];
      size_t name_len;
      size_t start = o;
      char namebuf[64];
      o += 2;
      name_len = (size_t)((uint32_t)b[o] | ((uint32_t)b[o + 1] << 8));
      o += 2;
      if (o + name_len > n) break;
      if (name_len >= sizeof(namebuf)) name_len = sizeof(namebuf) - 1;
      memcpy(namebuf, b + o, name_len);
      namebuf[name_len] = '\0';
      o += ((name_len + 3u) / 4u) * 4u; /* 名字补到 4 字节 */
      o += 4;                          /* last_change_serial */
      if (o + 4 > n) break;
      {
        int32_t ival = (int32_t)((uint32_t)b[o] | ((uint32_t)b[o + 1] << 8) |
                                ((uint32_t)b[o + 2] << 16) | ((uint32_t)b[o + 3] << 24));
        if (vtype == 0 && strcmp(namebuf, "Xft/DPI") == 0 && ival > 20 * 1024 &&
            ival < 1000 * 1024) {
          ret = (float)ival / 1024.0f;
          break;
        }
      }
      o += 4;
      (void)start;
    }
  }
done:
  x11_free(api, data);
  return ret;
}
/* 屏幕 DPI：优先级
 *   1) SCREEN_RESOURCES 里的 Xft.dpi（xrdb -screen / 部分发行版写这份）
 *   2) RESOURCE_MANAGER 里的 Xft.dpi（xrdb / 多数桌面环境设的就是这个）
 *   3) XSETTINGS 的 Xft/DPI（GNOME/XFCE 的 xsettings daemon）
 *   4) X 报的物理尺寸（XDisplayWidth / XDisplayWidthMM）——没有 Xft 设置时的标准退路
 *   5) 96（真查不到，写日志说明）
 * X11 本身没有“每窗口 DPI”这个东西（那是 Windows 的 GetDpiForWindow），
 * 上面这几条就是 X11 上工具链实际在用的口径。 */
static float x11_dpi_value(const char** source_out) {
  const x11_t* api = NULL;
  Display* dpy = x11_dpy(&api);
  int screen = 0;
  float dpi = 0.0f;

  if (source_out != NULL) *source_out = NULL;
  if (api == NULL || dpy == NULL) return 0.0f;
  screen = api->x_DefaultScreen != NULL ? api->x_DefaultScreen(dpy) : 0;

  {
    /* 资源库两条路，都是直读根窗属性：
       SCREEN_RESOURCES（有些驱动/会话只写屏上那份）、RESOURCE_MANAGER（xrdb -merge、
       GTK/Qt 用的就是这条）。Xft.dpi 是桌面环境“显示缩放”的事实标准入口。 */
    static const char* props[] = { "SCREEN_RESOURCES", "RESOURCE_MANAGER" };
    int pi = 0;
    for (pi = 0; pi < 2; pi++) {
      char* res = x11_root_prop_text(api, dpy, props[pi]);
      if (res == NULL) continue;
      if (xft_dpi_from_resources(res, &dpi)) {
        if (source_out != NULL) *source_out = props[pi];
        TKMEM_FREE(res);
        return dpi;
      }
      TKMEM_FREE(res);
    }
  }
  if (api->x_GetDefault != NULL) {
    char* v = api->x_GetDefault(dpy, "Xft", "dpi");
    if (v != NULL) {
      char* end = NULL;
      double d = strtod(v, &end);
      if (end != v && d >= 20.0 && d <= 1000.0) {
        if (source_out != NULL) *source_out = "XGetDefault Xft.dpi";
        return (float)d;
      }
    }
  }
  {
    float xs = xsettings_xft_dpi(api, dpy, screen);
    if (xs > 0.0f) {
      if (source_out != NULL) *source_out = "XSETTINGS Xft/DPI";
      return xs;
    }
  }
  if (api->x_DisplayWidthMM != NULL) {
    int px = api->x_DisplayWidth(dpy, screen);
    int mm = api->x_DisplayWidthMM(dpy, screen);
    int pxy = api->x_DisplayHeight != NULL ? api->x_DisplayHeight(dpy, screen) : 0;
    int mmy = api->x_DisplayHeightMM != NULL ? api->x_DisplayHeightMM(dpy, screen) : 0;
    double dx = (px > 0 && mm > 0) ? ((double)px * 25.4) / (double)mm : 0.0;
    double dy = (pxy > 0 && mmy > 0) ? ((double)pxy * 25.4) / (double)mmy : 0.0;
    double d = dx > 0 ? dx : dy;
    if (d >= 20.0 && d <= 1000.0) {
      if (source_out != NULL) *source_out = "X 报的屏幕物理尺寸";
      return (float)d;
    }
  }
  return 0.0f;
}

/* 本进程的 X11 窗口（按 _NET_WM_PID 认）：最大化要用。 */
static Window x11_my_window(const x11_t* api, Display* dpy) {
  Window root;
  Window* kids = NULL;
  unsigned int n = 0;
  Window found = None;
  int best_area = 0;
  unsigned int i;
  Atom net_wm_pid;
  if (api->x_QueryTree == NULL || api->x_GetWindowProperty == NULL || api->x_InternAtom == NULL) {
    return None;
  }
  root = api->x_DefaultRootWindow != NULL ? api->x_DefaultRootWindow(dpy)
                                        : api->x_RootWindow(dpy, api->x_DefaultScreen(dpy));
  if (root == None) return None;
  {
    /* Xlib 的 XQueryTree 无条件写 root_return/parent_return：传 NULL 就是在 libX11 里
       写空指针（协议上那俩是可选的，Xlib 不是）。 */
    Window q_root = None, q_parent = None;
    /* XQueryTree 返的是 Status（1=成功），不是 XGetWindowProperty 那种 Success(0)：
       拿 !=Success 判会把每次成功当成失败。 */
    int st = api->x_QueryTree(dpy, root, &q_root, &q_parent, &kids, &n);
    if (st == 0 || kids == NULL) {
      return None;
    }
  }
  net_wm_pid = api->x_InternAtom(dpy, "_NET_WM_PID", 0);
  if (net_wm_pid == None) {
    x11_free(api, kids);
    return None;
  }
  /* 本进程的窗口不止一个：SDL 还会建一个不上屏的“客户端领导窗”（WM_CLIENT_LEADER，
     10x10，没 map）。要的是“自家的、已映射上屏、面积最大的那个”。 */
  for (i = 0; i < n; i++) {
    unsigned char* data = NULL;
    unsigned long nitems = 0, bytes_after = 0;
    int fmt = 0;
    Atom actual = None;
    XWindowAttributes wa;
    long pid;
    if (api->x_GetWindowProperty(dpy, kids[i], net_wm_pid, 0, 1, 0, AnyPropertyType, &actual, &fmt,
                                 &nitems, &bytes_after, &data) != Success ||
        data == NULL || nitems == 0) {
      x11_free(api, data);
      continue;
    }
    pid = (fmt == 32) ? *(long*)data : (long)*(unsigned int*)data;
    x11_free(api, data);
    if (pid != (long)getpid()) continue;
    /* XGetWindowAttributes 也返 Status（1=成功，不是 Success=0）：
       拿 !=Success 判会把“拿到了”当成失败，只会拿到 SDL 那个 10x10 的领导窗。 */
    if (api->x_GetWindowAttributes == NULL ||
        api->x_GetWindowAttributes(dpy, kids[i], &wa) == 0) {
      if (found == None) found = kids[i];
      continue;
    }
    if (wa.map_state == IsUnmapped) continue;
    if (found == None || (wa.width * wa.height) > best_area) {
      found = kids[i];
      best_area = (int)wa.width * (int)wa.height;
    }
  }
  x11_free(api, kids);
  return found;
}

/* 按选中的可视化建一个探验用窗口（放在屏幕外）。
 * 两个坑：① 窗口必须用 GL 可视化/色深建，用根窗默认可视化建再去建 GL 上下文，Mesa 会在
 *    libGLX 里碰空指针；② Xlib 的 XCreateWindow 把 visual 这个参数当 Visual* 解引用
 *    （不是 XID），传 visualid 也一样崩（SDL 传的就是 vi->visual）。 */
static Window x11_gl_probe_window(const x11_t* api, Display* dpy, const XVisualInfo* vi,
                                  Colormap* out_cmap) {
  Window root;
  Window win = None;
  Colormap cmap = None;

  if (out_cmap != NULL) *out_cmap = None;
  if (api->x_CreateColormap == NULL || api->x_CreateWindow == NULL || vi == NULL) return None;
  root = api->x_RootWindow(dpy, api->x_DefaultScreen(dpy));
  cmap = api->x_CreateColormap(dpy, root, vi->visual, AllocNone);
  {
    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.colormap = cmap;
    swa.event_mask = StructureNotifyMask | ExposureMask;
    swa.border_pixel = 0;
    swa.background_pixel = 0;
    win = api->x_CreateWindow(dpy, root, -32000, -32000, 64, 64, 0, vi->depth, InputOutput,
                              vi->visual,
                              CWColormap | CWEventMask | CWBorderPixel | CWBackPixel, &swa);
  }
  if (win == None) {
    if (cmap != None && api->x_FreeColormap != NULL) api->x_FreeColormap(dpy, cmap);
    return None;
  }
  if (out_cmap != NULL) *out_cmap = cmap;
  if (api->x_Sync != NULL) api->x_Sync(dpy, 1);
  return win;
}
#endif /*PIGUI_X11*/

bool_t os_gl_probe(int32_t* major, int32_t* minor, char* renderer, int32_t cap) {
  /* 缓存启动时（SDL2 建窗口前）的首次探测结果：
     主循环跑起来之后再调 glXMakeCurrent(dpy, None, NULL) 会把 SDL2/AWTK 当前的 OpenGL 上下文解绑，
     下一帧渲染立即段错误崩溃（例如点「关于」弹窗时）。 */
  static bool_t s_gl_done = FALSE;
  static bool_t s_gl_ok = FALSE;
  static int32_t s_gl_maj = 0;
  static int32_t s_gl_min = 0;
  static char s_gl_rend[256] = {0};

  if (s_gl_done) {
    if (major != NULL) *major = s_gl_maj;
    if (minor != NULL) *minor = s_gl_min;
    if (renderer != NULL && cap > 0) tk_strncpy(renderer, s_gl_rend, (size_t)cap - 1);
    return s_gl_ok;
  }
  s_gl_done = TRUE;

  /* 用 GLX 现场建一个上下文，读 GL_VERSION / GL_RENDERER / GL_VENDOR：
     和 Windows 那边用 WGL 探是同一路子。没显卡驱动时 Mesa 会回 llvmpipe（软实现，
     版本仍然很高）；没 libGL / 没 GLX 扩展 / 连不上 X 时这里返回 FALSE。
     全程 dlopen：链接期不依赖 libGL，没驱动的机器上程序还能起来。 */
  void* gl = NULL;
  const char* ver = NULL;
  const char* rend = NULL;
  const char* vend = NULL;
  char ver_buf[96] = {0};
  char rend_buf[128] = {0};
  char vend_buf[128] = {0};

  if (major != NULL) *major = 0;
  if (minor != NULL) *minor = 0;
  if (renderer != NULL && cap > 0) renderer[0] = '\0';

#ifdef PIGUI_X11
  {
    const x11_t* api = NULL;
    Display* dpy = x11_dpy(&api);
    typedef const char* (*fn_glGetString)(unsigned int name);
    typedef int (*fn_glXQueryVersion)(Display*, int*, int*);
    typedef XVisualInfo* (*fn_glXChooseVisual)(Display*, int, int*);
    typedef void* (*fn_glXChooseFBConfig)(Display*, int, const int*, int*);
    typedef XVisualInfo* (*fn_glXGetVisualFromFBConfig)(Display*, void* /*GLXFBConfig*/);
    typedef void* (*fn_glXCreateContext)(Display*, XVisualInfo*, void*, int);
    typedef void* (*fn_glXCreateContextAttribsARB)(Display*, void* /*GLXFBConfig*/, void*, int,
                                                   const int*);
    typedef void (*fn_glXDestroyContext)(Display*, void*);
    typedef int (*fn_glXMakeCurrent)(Display*, unsigned long, void*);

    gl = dlopen("libGL.so.1", RTLD_LAZY | RTLD_GLOBAL);
    if (gl == NULL) gl = dlopen("libGL.so", RTLD_LAZY | RTLD_GLOBAL);
    if (gl == NULL || api == NULL || dpy == NULL) {
      if (gl != NULL) dlclose(gl);
      log_debug("piGui: GL 探不了：libGL=%s X=%s\n", gl == NULL ? "没有" : "ok",
                dpy == NULL ? "没有" : "ok");
      return FALSE;
    }

    fn_glXQueryVersion p_query = (fn_glXQueryVersion)dlsym(gl, "glXQueryVersion");
    fn_glXChooseVisual p_choose = (fn_glXChooseVisual)dlsym(gl, "glXChooseVisual");
    fn_glXCreateContext p_create = (fn_glXCreateContext)dlsym(gl, "glXCreateContext");
    fn_glXDestroyContext p_destroy = (fn_glXDestroyContext)dlsym(gl, "glXDestroyContext");
    fn_glXMakeCurrent p_make = (fn_glXMakeCurrent)dlsym(gl, "glXMakeCurrent");
    fn_glGetString p_gstr = (fn_glGetString)dlsym(gl, "glGetString");

    int gmaj = 0, gmin = 0;
    if (p_query == NULL || p_choose == NULL || p_create == NULL || p_make == NULL ||
        p_gstr == NULL || !p_query(dpy, &gmaj, &gmin)) {
      if (gl != NULL) dlclose(gl);
      log_debug("piGui: 这台机器没有可用的 GLX（没 libGL 或屏上没 GLX 扩展）\n");
      return FALSE;
    }
    {
      /* 两条路：
         1) GLX 1.4：glXChooseFBConfig + glXCreateContextAttribsARB（要 3.2 Core）——
            SDL/AWTK 建真窗口时走的就是这条，所以按它报版本号才是 AWTK 实际会拿到的上下文；
         2) 只有老 GLX 的机器：glXChooseVisual + glXCreateContext（legacy 上下文），
            读到的版本会低，下面 main.c 的 3.2 门槛自然把它判掉。
         注意 glXCreateContextAttribsARB 的第 2 个参数是 GLXFBConfig（不是窗口！）。 */
      int fbattrs[] = { /* DRAWABLE_TYPE, WINDOW_BIT | RENDER_TYPE, RGBA_BIT | DOUBLEBUFFER,
                           True | RGBA8 | DEPTH>=16 | STENCIL>=8 */
                        0x8010, 0x0001, 0x8011, 0x0001, 5, 1, 8, 8, 9, 8, 10, 8, 11, 8,
                        12, 16, 13, 8, 0 };
      int visattrs[] = { /* GLX_RGBA, DOUBLEBUFFER, RGBA8, DEPTH>=16, STENCIL>=8 */
                         4, 5, 8, 8, 9, 8, 10, 8, 11, 8, 12, 16, 13, 8, 0 };
      int coreattrs[] = { /* 要 3.2 Core（AWTK 的 gl3 后端就是这份）。
                             CORE_PROFILE_BIT = 0x1：当成 0x8 发上去 Mesa 直接回
                             GLXBadProfileARB（实测）。 */
                          0x2091, 3, 0x2092, 2, 0x9126, 0x00000001, 0 };
      int screen = api->x_DefaultScreen(dpy);
      int ncfg = 0;
      void** cfgs = NULL;
      XVisualInfo* vi = NULL;
      Window win = None;
      Colormap cmap = None;
      void* rc = NULL;
      bool_t core_ctx = FALSE;
      fn_glXChooseFBConfig p_choosefb = (fn_glXChooseFBConfig)dlsym(gl, "glXChooseFBConfig");
      fn_glXGetVisualFromFBConfig p_vifb =
          (fn_glXGetVisualFromFBConfig)dlsym(gl, "glXGetVisualFromFBConfig");
      fn_glXCreateContextAttribsARB p_createarb =
          (fn_glXCreateContextAttribsARB)dlsym(gl, "glXCreateContextAttribsARB");

      (void)screen;
      if (p_choosefb != NULL && p_vifb != NULL && p_createarb != NULL) {
        cfgs = (void**)(void*)p_choosefb(dpy, screen, fbattrs, &ncfg);
        if (cfgs != NULL && ncfg > 0) {
          vi = p_vifb(dpy, cfgs[0]);
          win = x11_gl_probe_window(api, dpy, vi, &cmap);
          if (win != None) core_ctx = TRUE;
        }
      }
      if (win == None) {
        /* FBConfig 那条走不通：退回老 GLX（可视化 + legacy 上下文）。 */
        if (vi != NULL) {
          x11_free(api, vi);
          vi = NULL;
        }
        vi = p_choose(dpy, screen, visattrs);
        win = x11_gl_probe_window(api, dpy, vi, &cmap);
      }
      if (win == None) {
        if (vi != NULL) x11_free(api, vi);
        if (cfgs != NULL) x11_free(api, cfgs);
        if (gl != NULL) dlclose(gl);
        log_debug("piGui: 屏上没有可用的 GL 可视化（没装 GL 驱动？）\n");
        return FALSE;
      }
      if (core_ctx) rc = p_createarb(dpy, cfgs[0], NULL, 1, coreattrs);
      if (rc == NULL && vi != NULL) rc = p_create(dpy, vi, NULL, 1);
      if (rc != NULL && p_make(dpy, win, rc)) {
        ver = p_gstr(GL_PROBE_VERSION);
        rend = p_gstr(GL_PROBE_RENDERER);
        vend = p_gstr(GL_PROBE_VENDOR);
        if (ver != NULL) {
          tk_strncpy(ver_buf, ver, sizeof(ver_buf) - 1);
          ver = ver_buf;
        }
        if (rend != NULL) {
          tk_strncpy(rend_buf, rend, sizeof(rend_buf) - 1);
          rend = rend_buf;
        }
        if (vend != NULL) {
          tk_strncpy(vend_buf, vend, sizeof(vend_buf) - 1);
          vend = vend_buf;
        }
        p_make(dpy, None, NULL);
      }
      if (rc != NULL && p_destroy != NULL) p_destroy(dpy, rc);
      if (api->x_DestroyWindow != NULL) api->x_DestroyWindow(dpy, win);
      if (cmap != None && api->x_FreeColormap != NULL) api->x_FreeColormap(dpy, cmap);
      if (vi != NULL) x11_free(api, vi);
      if (cfgs != NULL) x11_free(api, cfgs);
      if (api->x_Sync != NULL) api->x_Sync(dpy, 1);
      /* X 连接继续拿着（DPI / 最大化还要用）：这里只拆掉探测用的窗口和上下文。 */
    }
    dlclose(gl);
    if (ver == NULL) return FALSE;
    sscanf(ver, "%d.%d", (int*)&s_gl_maj, (int*)&s_gl_min);
    snprintf(s_gl_rend, sizeof(s_gl_rend), "%s / %s（版本串 %s）", rend == NULL ? "?" : rend,
             vend == NULL ? "?" : vend, ver);
    s_gl_ok = TRUE;
    if (major != NULL) *major = s_gl_maj;
    if (minor != NULL) *minor = s_gl_min;
    if (renderer != NULL && cap > 0) tk_strncpy(renderer, s_gl_rend, (size_t)cap - 1);
    return TRUE;
  }
#elif defined(__APPLE__)
  /* macOS 原生通过 Cocoa/CGL 提供 OpenGL 4.1 Core Profile，不需要 X11/GLX 探测。 */
  (void)gl;
  (void)ver;
  (void)rend;
  (void)vend;
  (void)ver_buf;
  (void)rend_buf;
  (void)vend_buf;
  s_gl_maj = 4;
  s_gl_min = 1;
  snprintf(s_gl_rend, sizeof(s_gl_rend), "Apple OpenGL (macOS)");
  s_gl_ok = TRUE;
  if (major != NULL) *major = s_gl_maj;
  if (minor != NULL) *minor = s_gl_min;
  if (renderer != NULL && cap > 0) tk_strncpy(renderer, s_gl_rend, (size_t)cap - 1);
  return TRUE;
#else  /*PIGUI_X11*/
  (void)gl;
  log_warn("piGui: 这份二进制没编进 X11 支持（PIGUI_X11 未定义）：探不了 OpenGL\n");
  return FALSE;
#endif /*PIGUI_X11*/
}

#if defined(__linux__)
typedef struct _mod_find_ctx {
  const char* want;
  char* out;
  int32_t cap;
  bool_t found;
} mod_find_ctx_t;

static int mod_find_cb(struct dl_phdr_info* info, size_t size, void* data) {
  mod_find_ctx_t* c = (mod_find_ctx_t*)data;
  const char* name = info->dlpi_name;
  (void)size;
  if (name == NULL || name[0] == '\0') return 0;
  {
    const char* base = strrchr(name, '/');
    base = (base == NULL) ? name : base + 1;
    if (strstr(base, c->want) != NULL) {
      snprintf(c->out, (size_t)c->cap, "%s", name);
      c->found = TRUE;
      return 1; /* 非 0 = 停 */
    }
  }
  return 0;
}

bool_t os_module_file(const char* name_utf8, char* out, int32_t cap) {
  /* 跟 Windows 那边一样：回答“实际加载的是哪份库”（打包缺文件 / 加载错了版本靠这个看）。
     dl_iterate_phdr 遍历本进程已加载的模块，按文件名子串匹配（libawtk.so / awtk_be_gl3.so）。 */
  mod_find_ctx_t ctx;
  if (name_utf8 == NULL || out == NULL || cap < 1) return FALSE;
  out[0] = '\0';
  ctx.want = name_utf8;
  ctx.out = out;
  ctx.cap = cap;
  ctx.found = FALSE;
  dl_iterate_phdr(mod_find_cb, &ctx);
  return ctx.found ? TRUE : FALSE;
}
#elif defined(__APPLE__)
bool_t os_module_file(const char* name_utf8, char* out, int32_t cap) {
  uint32_t i;
  uint32_t n;
  if (name_utf8 == NULL || out == NULL || cap < 1) return FALSE;
  out[0] = '\0';
  n = _dyld_image_count();
  for (i = 0; i < n; i++) {
    const char* path = _dyld_get_image_name(i);
    const char* base;
    if (path == NULL || path[0] == '\0') continue;
    base = strrchr(path, '/');
    base = (base == NULL) ? path : base + 1;
    if (strstr(base, name_utf8) != NULL) {
      snprintf(out, (size_t)cap, "%s", path);
      return TRUE;
    }
  }
  return FALSE;
}
#else
bool_t os_module_file(const char* name_utf8, char* out, int32_t cap) {
  (void)name_utf8;
  if (out != NULL && cap > 0) out[0] = '\0';
  return FALSE;
}
#endif

void os_message_box(const char* text_utf8, const char* title_utf8) {
  fprintf(stderr, "\n%s\n%s\n", title_utf8 == NULL ? "piGui" : title_utf8,
          text_utf8 == NULL ? "" : text_utf8);
}

bool_t os_open_url(const char* url) {
  pid_t pid;
  if (url == NULL || (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)) {
    return FALSE;
  }
  pid = fork();
  if (pid == 0) {
#ifdef __APPLE__
    execlp("open", "open", url, (char*)NULL);
#else
    execlp("xdg-open", "xdg-open", url, (char*)NULL);
#endif
    _exit(127);
  }
  return (pid > 0) ? TRUE : FALSE;
}
#endif /*_WIN32*/

/* ---------------- 崩溃现场 ---------------- */

typedef struct _log_mod_t {
  uintptr_t base;
  uintptr_t end;
  char name[64];
} log_mod_t;

#define LOG_MOD_MAX 512
static log_mod_t s_mods[LOG_MOD_MAX];
static int32_t s_nmods = 0;

#ifdef _WIN32
typedef BOOL(WINAPI* fn_enum_mods)(HANDLE, HMODULE*, DWORD, DWORD*);
typedef DWORD(WINAPI* fn_mod_name)(HANDLE, HMODULE, char*, DWORD);
typedef struct {
  LPVOID base_of_dll;
  DWORD size_of_image;
  LPVOID entry_point;
} log_moduleinfo;
typedef BOOL(WINAPI* fn_mod_info)(HANDLE, HMODULE, log_moduleinfo*, DWORD);

/* psapi 不编译期链接，但句柄在启动（app_log_install）时就预加载好：
 * 崩的瞬间再 LoadLibraryA 很容易死锁（加载器锁可能正被出事线程拿着）。 */
static HMODULE s_psapi = NULL;

static void log_mods_refresh(void) {
  HMODULE ps;
  fn_enum_mods p_enum;
  fn_mod_name p_name;
  fn_mod_info p_info;
  HMODULE mods[LOG_MOD_MAX];
  DWORD need = 0, cnt;
  int32_t i;
  s_nmods = 0;
  if (s_psapi == NULL && s_logf != LOGF_INVALID) s_psapi = LoadLibraryA("psapi.dll");
  ps = s_psapi;
  if (ps == NULL) return;
  p_enum = (fn_enum_mods)GetProcAddress(ps, "EnumProcessModules");
  p_name = (fn_mod_name)GetProcAddress(ps, "GetModuleFileNameExA");
  p_info = (fn_mod_info)GetProcAddress(ps, "GetModuleInformation");
  if (p_enum == NULL || p_name == NULL || p_info == NULL) return;
  if (!p_enum(GetCurrentProcess(), mods, sizeof(mods), &need)) return;
  cnt = need / sizeof(HMODULE);
  if (cnt > LOG_MOD_MAX) cnt = LOG_MOD_MAX;
  for (i = 0; i < (int32_t)cnt; i++) {
    log_moduleinfo mi;
    char path[MAX_PATH * 2];
    const char* base_name;
    if (!p_info(GetCurrentProcess(), mods[i], &mi, sizeof(mi))) continue;
    if (p_name(GetCurrentProcess(), mods[i], path, sizeof(path) - 1) == 0) continue;
    base_name = path;
    {
      char* s = strrchr(path, '\\');
      if (s != NULL) base_name = s + 1;
      s = strrchr((char*)base_name, '/');
      if (s != NULL) base_name = s + 1;
    }
    s_mods[s_nmods].base = (uintptr_t)mi.base_of_dll;
    s_mods[s_nmods].end = (uintptr_t)mi.base_of_dll + mi.size_of_image;
    snprintf(s_mods[s_nmods].name, sizeof(s_mods[s_nmods].name), "%s", base_name);
    s_nmods++;
  }
}
#else /*_WIN32*/
/* Linux：模块表直接读 /proc/self/maps（一行一个映射：起-止 权限 ... 路径）。
   不需要 psapi 那种东西，崩之前刷一次就行。 */
static uintptr_t maps_hex(const char* s, const char** end_out) {
  uintptr_t v = 0;
  const char* p = s;
  while ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')) {
    int d = (*p <= '9') ? (*p - '0') : ((*p & 0xF) + 9);
    v = (v << 4) | (uintptr_t)d;
    p++;
  }
  if (end_out != NULL) *end_out = p;
  return v;
}

static void log_mods_refresh(void) {
  FILE* f = NULL;
  char line[1024];
  s_nmods = 0;
  f = fopen("/proc/self/maps", "r");
  if (f == NULL) return;
  while (fgets(line, sizeof(line), f) != NULL && s_nmods < LOG_MOD_MAX) {
    const char* p = line;
    uintptr_t base = maps_hex(p, &p);
    uintptr_t end = 0;
    const char* path = NULL;
    const char* slash = NULL;
    int32_t j;
    bool_t dup = FALSE;
    if (base == 0 || *p != '-') continue;
    end = maps_hex(p + 1, &p);
    if (end <= base) continue;
    path = strchr(line, '/');
    if (path == NULL) continue; /* [heap]/[stack]/[vdso] 这些不算模块 */
    slash = strrchr(path, '/');
    /* 同一个库在 maps 里会有好几段（r-x/r--/rw-）：只留第一段，
       那个地址才是 addr2line 要的偏移基准。 */
    for (j = 0; j < s_nmods; j++) {
      if (strcmp(s_mods[j].name, slash == NULL ? path : slash + 1) == 0) {
        /* 同一个库后面那几段（r--/rw-）也算进范围；maps 一般是按地址排的，
           但顺序不稳就把区间两头都夹一下。 */
        if (end > s_mods[j].end) s_mods[j].end = end;
        if (base < s_mods[j].base) s_mods[j].base = base;
        dup = TRUE;
        break;
      }
    }
    if (dup) continue;
    s_mods[s_nmods].base = base;
    s_mods[s_nmods].end = end;
    snprintf(s_mods[s_nmods].name, sizeof(s_mods[s_nmods].name), "%s",
             slash == NULL ? path : slash + 1);
    s_nmods++;
  }
  fclose(f);
}
#endif /*_WIN32*/

/* 地址 -> "awtk.dll + 0x1a2b3"，回来 addr2line -f -e awtk.dll 0x1a2b3 */
static void log_mod_of(uintptr_t addr, char* out, int32_t cap) {
  int32_t i;
  out[0] = '\0';
  for (i = 0; i < s_nmods; i++) {
    if (addr >= s_mods[i].base && addr < s_mods[i].end) {
      snprintf(out, cap, "%s + 0x%llX", s_mods[i].name, (unsigned long long)(addr - s_mods[i].base));
      return;
    }
  }
  snprintf(out, cap, "未知模块（绝对地址 0x%llX）", (unsigned long long)addr);
}

#ifdef _WIN32
static const char* log_exc_name(DWORD code) {
  switch (code) {
    case 0xC0000005:
      return "访问违规（读到/写到不该碰的内存，最常见是野指针）";
    case 0xC00000FD:
      return "栈溢出（递归太深或局部变量太大）";
    case 0xC0000374:
      return "堆被写坏（之前某处越界写了内存）";
    case 0xC0000017:
      return "堆里参数不对";
    case 0x80000003:
      return "断点/断言";
    case 0xC0000094:
      return "除以 0";
    case 0xC0000095:
      return "整数溢出";
    case 0xC0000096:
      return "特权指令（普通程序碰了内核指令）";
    case 0xC000001D:
      return "这条机器不支持的指令（比如 CPU/显卡驱动太老）";
    case 0xC0000006:
      return "读文件页面失败（文件被删/杀软拦）";
    default:
      return "未知异常";
  }
}

static void log_stack_scan(uintptr_t sp, uintptr_t rip) {
  MEMORY_BASIC_INFORMATION mbi;
  uintptr_t shown = 0;
  uintptr_t last = 0;
  uintptr_t cur;
  char where[128];

  if (sp == 0) return;
  /* 不碰丌得读的内存：一region 一region 用 VirtualQuery 筛，崩在栈上时也不会再崩一次 */
  cur = sp & ~(uintptr_t)7;
  while (shown < 20 && cur != 0) {
    if (VirtualQuery((LPCVOID)cur, &mbi, sizeof(mbi)) == 0) break;
    if (mbi.State != MEM_COMMIT || mbi.Protect == PAGE_NOACCESS ||
        (mbi.Protect & PAGE_GUARD) != 0) {
      break;
    } else {
      uintptr_t p = (uintptr_t)mbi.BaseAddress;
      uintptr_t end = p + mbi.RegionSize;
      if (p < cur) p = cur;
      p = (p + 7) & ~(uintptr_t)7;
      if (end > p + 64 * 1024) end = p + 64 * 1024; /* 只看够用的那一段 */
      for (; p + sizeof(uintptr_t) <= end; p += sizeof(uintptr_t)) {
        uintptr_t v = *(const uintptr_t*)p;
        int32_t i;
        bool_t hit = FALSE;
        if (v == 0 || v == last || v == rip) continue;
        for (i = 0; i < s_nmods; i++) {
          if (v >= s_mods[i].base && v < s_mods[i].end) {
            hit = TRUE;
            break;
          }
        }
        if (!hit) continue;
        log_mod_of(v, where, sizeof(where));
        app_logf("!!! 栈里第 %d 个可能是返回地址：%s", (int)(shown + 1), where);
        last = v;
        shown++;
        if (shown >= 20) break;
      }
      cur = (uintptr_t)mbi.BaseAddress + mbi.RegionSize; /* 往上走（栈向低地址长，所以往回看） */
    }
  }
}

static LONG WINAPI log_exc_filter(EXCEPTION_POINTERS* ep) {
  EXCEPTION_RECORD* r;
  CONTEXT* c;
  char where[128];
  if (ep == NULL) return EXCEPTION_EXECUTE_HANDLER;
  r = ep->ExceptionRecord;
  c = ep->ContextRecord;
  app_logf("!!! 崩了：异常代码 0x%08X（%s）", (unsigned)r->ExceptionCode,
           log_exc_name(r->ExceptionCode));
  if (r->ExceptionCode == 0xC0000005 && r->NumberParameters >= 2) {
    app_logf("!!! 操作=%s 目标地址=0x%llX", r->ExceptionInformation[0] == 0 ? "读" :
             (r->ExceptionInformation[0] == 1 ? "写" : "执行"),
             (unsigned long long)r->ExceptionInformation[1]);
  }
  log_mods_refresh();
  if (c != NULL) {
    log_mod_of((uintptr_t)c->Rip, where, sizeof(where));
    app_logf("!!! 出事的指令位置：%s", where);
    app_logf("!!! 回去查：addr2line -f -e <那个 dll/exe> <偏移>");
    log_stack_scan((uintptr_t)c->Rsp, (uintptr_t)c->Rip);
  } else if (r != NULL) {
    log_mod_of((uintptr_t)r->ExceptionAddress, where, sizeof(where));
    app_logf("!!! 出事的指令位置：%s", where);
  }
  app_logf("!!! 把这整个日志文件发给开发者（日志：%s）", app_log_path());
  app_log_flush();
  return EXCEPTION_EXECUTE_HANDLER;
}

static void log_on_signal(int sig) {
  app_logf("!!! 收到信号 %d（断言/中止）", sig);
  app_log_flush();
}

void app_log_install(void) {
  if (s_logf == LOGF_INVALID) return;
  log_set_hook(log_hook, NULL);
  log_mods_refresh();
  SetUnhandledExceptionFilter(log_exc_filter);
  signal(SIGSEGV, log_on_signal);
  signal(SIGABRT, log_on_signal);
  signal(SIGFPE, log_on_signal);
  signal(SIGILL, log_on_signal);
  signal(SIGTERM, log_on_signal);
}
#else /*_WIN32*/
static const char* sig_name(int sig) {
  switch (sig) {
    case SIGSEGV:
      return "段错（访问了不该碰的内存，最常见是野指针）";
    case SIGABRT:
      return "abort（断言失败 / 自己调的）";
    case SIGFPE:
      return "算术错（除以 0 之类）";
    case SIGILL:
      return "非法指令（CPU 不支持 / 跳到数据上执行）";
#ifdef SIGBUS
    case SIGBUS:
      return "总线错（对齐不对 / 文件映射坏了）";
#endif
    case SIGTERM:
      return "终止信号";
    default:
      return "未知信号";
  }
}

/* 收到终止信号（SIGTERM = systemd/timeout/kill，SIGINT = Ctrl+C）：
   光记账，不当场死 —— 主循环里的定时器看到这个标志就走正常关窗流程，
   pi 子进程、日志、会话文件都按关窗那套路子收尾（见 app.c 的 pump_timer）。
   以前这里只写日志然后返回，等于把信号吞了：kill/timeout 都停不掉进程。 */
static volatile sig_atomic_t s_want_quit = 0;

static void log_on_signal(int sig) {
  app_logf("!!! 收到信号 %d（%s）", sig, sig_name(sig));
  app_log_flush();
  s_want_quit = 1;
}

bool_t os_terminated(void) {
  return s_want_quit != 0;
}

/* 带地址的崩溃现场：出事指令 + 模块偏移（同 Windows 那边一样用 addr2line 能回到源码行）。
 * 写完后把默认处置装回去再 raise 一次，退出码 / core 文件跟没接一样。 */
static void log_fault_handler(int sig, siginfo_t* info, void* ucontext) {
  char where[160];
  app_logf("!!! 崩了：%s（信号 %d）", sig_name(sig), sig);
  if (info != NULL && (sig == SIGSEGV || sig == SIGBUS || sig == SIGFPE)) {
    app_logf("!!! 出事地址=0x%llX", (unsigned long long)(uintptr_t)info->si_addr);
  }
  log_mods_refresh();
#if defined(__linux__) && defined(__x86_64__) && defined(REG_RIP)
  {
    ucontext_t* uc = (ucontext_t*)ucontext;
    if (uc != NULL) {
      uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
      /* 先问 dladdr：它按动态链接器的模块表查，比 maps 表准（新 dlopen 的库
         在 maps 里可能排在很后面，被 LOG_MOD_MAX 截掉）。 */
      Dl_info di;
      if (dladdr((void*)rip, &di) != 0 && di.dli_fname != NULL) {
        const char* base_name = strrchr(di.dli_fname, '/');
        base_name = (base_name == NULL) ? di.dli_fname : base_name + 1;
        snprintf(where, sizeof(where), "%s + 0x%llX", base_name,
                 (unsigned long long)(rip - (uintptr_t)di.dli_fbase));
      } else {
        log_mod_of(rip, where, (int32_t)sizeof(where));
      }
      app_logf("!!! 出事的指令位置：%s", where);
      app_logf("!!! 回去查：addr2line -f -e <那个 so/exe> <偏移>");
    }
  }
#endif
#ifdef PIGUI_HAVE_BACKTRACE
  {
    void* frames[32];
    int n = backtrace(frames, (int)sizeof(frames) / sizeof(frames[0]));
    int i;
    for (i = 0; i < n; i++) {
      log_mod_of((uintptr_t)frames[i], where, (int32_t)sizeof(where));
      app_logf("!!! 栈 %d: %s", i + 1, where);
    }
  }
#endif
  app_logf("!!! 把这整个日志文件发给开发者（日志：%s）", app_log_path());
  app_log_flush();
  signal(sig, SIG_DFL);
  raise(sig);
}

void app_log_install(void) {
  struct sigaction sa;
  if (s_logf == LOGF_INVALID) return;
  log_set_hook(log_hook, NULL);
  log_mods_refresh();
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = log_fault_handler;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
  sigaction(SIGFPE, &sa, NULL);
  sigaction(SIGILL, &sa, NULL);
#ifdef SIGBUS
  sigaction(SIGBUS, &sa, NULL);
#endif
  signal(SIGTERM, log_on_signal);
  signal(SIGINT, log_on_signal);
}
#endif /*_WIN32*/

#ifdef _WIN32
/* Windows 上退出走的是窗口关闭（点 X / Alt+F4），控制台 Ctrl+C 那边另有一套；
   这个查询函数在 Windows 上永远是假，只为让 app.c 一份代码两边都能编。 */
bool_t os_terminated(void) {
  return FALSE;
}
#endif /*_WIN32*/

int64_t now_ms(void) {
  /* 单调时钟（AWTK 这个是“自开机多少毫秒”），只能量“隔了多久”。
     拿去跟文件修改时间比永远是负的，界面就会全变成“刚刚”。 */
  return time_now_ms();
}

/* 墙钟：自 1970-01-01 的毫秒。文件 mtime、会话时间都是这个基准。 */
int64_t now_epoch_ms(void) {
#ifdef _WIN32
  FILETIME ft;
  ULARGE_INTEGER ull;
  GetSystemTimeAsFileTime(&ft);
  ull.QuadPart = (((ULONGLONG)ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
  return (int64_t)(ull.QuadPart / 10000ULL) - 11644473600000LL;
#else
  return (int64_t)time(NULL) * 1000;
#endif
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
#ifdef _WIN32
    SYSTEMTIME st;
    FILETIME ft;
    ULARGE_INTEGER ull;
    /* epoch 毫秒 → FILETIME：FILETIME 从 1601 年起算，得加上 1601→1970 那段，
       不多加接就打成 1657-xx-xx 这种年份。 */
    ull.QuadPart = ((ULONGLONG)epoch_ms + 11644473600000ULL) * 10000ULL;
    ft.dwLowDateTime = (DWORD)(ull.QuadPart & 0xffffffff);
    ft.dwHighDateTime = (DWORD)(ull.QuadPart >> 32);
    FileTimeToLocalFileTime(&ft, &ft); /* 不转就显示成 UTC，日期会差一天 */
    FileTimeToSystemTime(&ft, &st);
    tk_snprintf(out, size, "%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
#else
    /* 跟 Windows 同口径：localtime 后的日历日（不是“N 天前”）。 */
    time_t t = (time_t)(epoch_ms / 1000);
    struct tm lt;
    if (localtime_r(&t, &lt) == NULL) {
      tk_snprintf(out, size, "%lld d", (long long)(diff / 86400000));
    } else {
      tk_snprintf(out, size, "%04d-%02d-%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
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

bool_t env_exists(const char* name) {
  /* 以前到处写 env_get(X) != NULL：取出来一个新串判完就扔，每处泄一份。
   * 开关型环境变量就用这个。 */
  char* v = env_get(name);
  if (v == NULL) return FALSE;
  TKMEM_FREE(v);
  return TRUE;
}

#ifdef _WIN32
typedef struct _enum_win_ctx {
  DWORD pid;
  bool_t maximize;
  HWND found;
} enum_win_ctx_t;

static BOOL CALLBACK pigui_enum_window(HWND hwnd, LPARAM lparam) {
  enum_win_ctx_t* ctx = (enum_win_ctx_t*)lparam;
  DWORD pid = 0;
  wchar_t title[128] = {0};
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid != ctx->pid) return TRUE;
  if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
  if (GetWindowTextW(hwnd, title, ARRAY_SIZE(title)) <= 0) return TRUE;
  ctx->found = hwnd;
  if (ctx->maximize) ShowWindow(hwnd, SW_SHOWMAXIMIZED);
  return FALSE;
}

static HWND my_hwnd(void) {
  enum_win_ctx_t ctx;
  ctx.pid = GetCurrentProcessId();
  ctx.maximize = FALSE;
  ctx.found = NULL;
  EnumWindows(pigui_enum_window, (LPARAM)&ctx);
  return ctx.found;
}

bool_t os_maximize_window(void) {
  /* 以前把进程 PID 和 1 比（传的是 (LPARAM)1）：永远找不到自己的窗口，
   * 最大化从来没成功过。现在把 pid + 动作打包递进去。 */
  enum_win_ctx_t ctx;
  ctx.pid = GetCurrentProcessId();
  ctx.maximize = TRUE;
  ctx.found = NULL;
  EnumWindows(pigui_enum_window, (LPARAM)&ctx);
  if (ctx.found != NULL) {
    HINSTANCE hinst = GetModuleHandleW(NULL);
    HICON hbig = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON hsmall = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                     GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (hbig != NULL) SendMessageW(ctx.found, WM_SETICON, ICON_BIG, (LPARAM)hbig);
    if (hsmall != NULL) SendMessageW(ctx.found, WM_SETICON, ICON_SMALL, (LPARAM)hsmall);
  }
  return ctx.found != NULL ? TRUE : FALSE;
}

/* 选一个文件夹：Windows 原生对话框（IFileOpenDialog + FOS_PICKFOLDERS）。
 * 为什么不用 AWTK 的 file_chooser：它要 folder_chooser.xml 这套界面资源，本项目的 res 里没带，
 * window_open 打不开却仍然返 RET_OK（cwd 是空串）——就是“点新建/打开什么反应都没”。
 * 返回 TKMEM_ALLOC 的 UTF-8 路径；用户取消或出错返回 NULL。
 * 注意：对话框期间 AWTK 主循环（包括读 pi 管道的泵）会停，但后台 pi 那一轮不会丢
 *（输出堆在管道里），和“附件”按钮的 GetOpenFileNameW 一样。 */
char* os_pick_folder(const char* init_dir_utf8) {
  HRESULT hr;
  HRESULT hr_init;
  bool_t we_init_com = FALSE;
  IFileOpenDialog* dlg = NULL;
  IShellItem* item = NULL;
  IShellItem* folder = NULL;
  wchar_t* wpath = NULL;
  wchar_t* winit = NULL;
  char* out = NULL;
  HWND owner = my_hwnd();
  FILEOPENDIALOGOPTIONS opts = 0;

  hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  /* S_FALSE = 本线程已初始化过：这次也得配对一个 CoUninitialize，不然计数漏增 */
  we_init_com = (hr_init == S_OK || hr_init == S_FALSE) ? TRUE : FALSE;

  hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog,
                        (void**)&dlg);
  if (FAILED(hr) || dlg == NULL) {
    log_debug("piGui: 选文件夹：建 IFileOpenDialog 失败 hr=%08lx\n", (unsigned long)hr);
    if (we_init_com) CoUninitialize();
    return NULL;
  }
  if (SUCCEEDED(dlg->lpVtbl->GetOptions(dlg, &opts))) {
    dlg->lpVtbl->SetOptions(dlg, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
  }
  {
    /* 标题默认是“选择文件”，读着歧义，改成“选择文件夹” */
    wchar_t* wtitle = win_utf8_to_utf16(TR("Choose a folder"));
    if (wtitle != NULL) {
      HRESULT hr_t = dlg->lpVtbl->SetTitle(dlg, wtitle);
      if (FAILED(hr_t)) log_debug("piGui: 选文件夹：设标题失败 hr=%08lx\n", (unsigned long)hr_t);
      TKMEM_FREE(wtitle);
    }
  }
  if (init_dir_utf8 != NULL && init_dir_utf8[0] != '\0') {
    winit = win_utf8_to_utf16(init_dir_utf8);
    if (winit != NULL &&
        SUCCEEDED(SHCreateItemFromParsingName(winit, NULL, &IID_IShellItem, (void**)&folder))) {
      dlg->lpVtbl->SetFolder(dlg, folder);
      dlg->lpVtbl->SetDefaultFolder(dlg, folder);
    }
  }
  hr = dlg->lpVtbl->Show(dlg, owner);
  if (folder != NULL) folder->lpVtbl->Release(folder);
  TKMEM_FREE(winit); /* 初始目录那份 UTF-16 用完了就放 */
  if (FAILED(hr)) {
    /* 0x800704c7 = 用户取消（点 X / Esc）；其它 hr 多半是框根本没弹出来 */
    log_debug("piGui: 选文件夹：没选成 hr=%08lx\n", (unsigned long)hr);
    dlg->lpVtbl->Release(dlg);
    if (we_init_com) CoUninitialize();
    return NULL;
  }
  if (SUCCEEDED(dlg->lpVtbl->GetResult(dlg, &item)) && item != NULL) {
    if (SUCCEEDED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &wpath)) && wpath != NULL) {
      out = win_utf16_to_utf8(wpath);
      CoTaskMemFree(wpath); /* 这个缓冲是 shell 给的，必须用 CoTaskMemFree 放 */
    }
    item->lpVtbl->Release(item);
  }
  dlg->lpVtbl->Release(dlg);
  if (we_init_com) CoUninitialize();
  return out;
}

/* DPI 感知：必须在创建窗口之前调。
 * Per-Monitor V2：跨不同 DPI 屏幕时 Windows 会重发 WM_DPICHANGED，窗口像素尺寸跟着变，
 * 我们再用 GetDpiForWindow 重算字号 —— 而不是假设 96dpi 固定像素。 */
typedef BOOL(WINAPI* SetProcessDpiAwarenessContext_fn)(void* ctx);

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

void os_hide_console(void) {
  /* 运行时不想要那个黑底控制台：日志已经写 pigui.log，控制台只会挡在窗口后面。
     （它是 AWTK 的 TK_ENABLE_CONSOLE / SDL 给进程开的，不是我们自己建的。）
     PIGUI_CONSOLE=1 就留着，方便在终端里看日志。 */
  HWND h = GetConsoleWindow();
  if (h == NULL) return;
  log_debug("piGui: 检测到控制台窗口，隐掉并摘钩（要留着就设 PIGUI_CONSOLE=1）\n");
  ShowWindow(h, SW_HIDE);
  FreeConsole();
}

typedef UINT(WINAPI* GetDpiForWindow_fn)(HWND);

/* 真 DPI（不是比例）：字号按物理尺寸走（磅→像素）要用它。
   窗口拿不到就退到屏幕 DPI，再拿不到才算 96（那等于系统 100%）。 */
float os_window_dpi(void) {
  HWND hwnd = my_hwnd();
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (hwnd != NULL && user32 != NULL) {
    GetDpiForWindow_fn fn = (GetDpiForWindow_fn)GetProcAddress(user32, "GetDpiForWindow");
    if (fn != NULL) {
      UINT dpi = fn(hwnd);
      if (dpi > 0) return (float)dpi;
    }
  }
  {
    HDC dc = GetDC(NULL);
    float dpi = 96.0f;
    if (dc != NULL) {
      int32_t v = GetDeviceCaps(dc, LOGPIXELSX);
      ReleaseDC(NULL, dc);
      if (v > 0) dpi = (float)v;
    }
    return dpi;
  }
}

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

/* 系统“文本大小”（设置 → 辅助功能 → 让文本更大 / Make text bigger）。
 * 这条跟显示缩放是两套：GetDpiForWindow 不体它，它在注册表里
 *（HKCU\Software\Microsoft\Accessibility\TextScaleFactor，100 = 不放大，滑杆最大 225）。
 * 不跟它走的话，用户在系统里把字调大，本程序照旧小字。
 * 读注册表而不是 SPI_GETNONCLIENTMETRICS：后者的 lfHeight 跟着进程 DPI 感知变，算不出这个倍数。 */
float os_text_scale(void) {
  DWORD pct = 0;
  DWORD cb = sizeof(pct); /* RegGetValue：传了 pvData 就必须给 pcbData，否则直接 ERROR_INVALID_PARAMETER(87) */
  LSTATUS st = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Accessibility",
                            L"TextScaleFactor", RRF_RT_REG_DWORD, NULL, &pct, &cb);
  if (st != ERROR_SUCCESS || pct < 100) return 1.0f; /* 没设过 / 老系统：就是 100% */
  if (pct > 400) pct = 400;
  return (float)pct / 100.0f;
}
#else
/* “让文本更大”这种系统滑杆在 X11 上没有统一的地方：
 * GNOME 的 text-scaling-factor 在 dconf 里，KDE 把它直接合进 Xft.dpi。
 * 为了不跟 DPI 重算两遍，这里只认 GDK_DPI_SCALE（用户显式设了就算他要文本再大一圈）；
 * 其余情况就是 1.0，屏幕缩放已经走 os_window_dpi() 了。 */
float os_text_scale(void) {
  char* e = env_get("GDK_DPI_SCALE");
  float v = 0.0f;
  if (e != NULL) {
    v = (float)atof(e);
    TKMEM_FREE(e);
  }
  if (v < 1.0f) v = 1.0f;
  if (v > 4.0f) v = 4.0f;
  return v;
}

/* 最大化：有 WM 时发 EWMH 的 _NET_WM_STATE（跟点“最大化”按钮同一条路），
 * 没 WM（Xvfb / 一些平铺 WM）就直接把窗口摆满整个屏。
 * 注：SDL/AWTK 会在 ConfigureNotify 里看到新尺寸，后面的布局重算跟着走。 */
bool_t os_maximize_window(void) {
#ifdef PIGUI_X11
  const x11_t* api = NULL;
  Display* dpy = x11_dpy(&api);
  Window win;
  int screen;
  if (api == NULL || dpy == NULL) return FALSE;
  if (api->x_InternAtom == NULL || api->x_MoveResizeWindow == NULL) return FALSE;
  win = x11_my_window(api, dpy);
  if (win == None) {
    /* 窗口还没建好 / 没 _NET_WM_PID：下轮定时器再试（maximize_timer 会重试） */
    return FALSE;
  }
  screen = api->x_DefaultScreen != NULL ? api->x_DefaultScreen(dpy) : 0;
  if (api->x_GetWindowProperty != NULL) {
    Atom supporting = api->x_InternAtom(dpy, "_NET_SUPPORTING_WM_CHECK", 0);
    if (supporting != None) {
      unsigned char* data = NULL;
      unsigned long nitems = 0, bytes_after = 0;
      int fmt = 0;
      Atom actual = None;
      bool_t has_wm = FALSE;
      if (api->x_GetWindowProperty(dpy, api->x_DefaultRootWindow(dpy), supporting, 0, 1, 0,
                                   AnyPropertyType, &actual, &fmt, &nitems, &bytes_after,
                                   &data) == Success &&
          data != NULL && nitems > 0) {
        has_wm = TRUE;
      }
      x11_free(api, data);
      if (has_wm && api->x_SendEvent != NULL) {
        Atom wm_state = api->x_InternAtom(dpy, "_NET_WM_STATE", 0);
        Atom max_v = api->x_InternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_VERT", 0);
        Atom max_h = api->x_InternAtom(dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", 0);
        if (wm_state != None && max_v != None && max_h != None) {
          XEvent ev;
          Window root = api->x_DefaultRootWindow(dpy);
          memset(&ev, 0, sizeof(ev));
          ev.type = ClientMessage;
          ev.xclient.window = win;
          ev.xclient.message_type = wm_state;
          ev.xclient.format = 32;
          ev.xclient.data.l[0] = 1; /* _NET_WM_STATE_ADD */
          ev.xclient.data.l[1] = (long)max_v;
          ev.xclient.data.l[2] = (long)max_h;
          ev.xclient.data.l[3] = 1; /* 来自程序，不是用户点按钮 */
          if (api->x_SendEvent(dpy, root, 0,
                             (SubstructureNotifyMask | SubstructureRedirectMask), &ev) != 0) {
            if (api->x_Sync != NULL) api->x_Sync(dpy, 0);
            log_debug("piGui: 最大化：发 EWMH _NET_WM_STATE 给 WM\n");
            return TRUE;
          }
        }
      }
    }
  }
  /* 没 WM（或 EWMH 发没生效）：直接把窗口摆满屏。 */
  {
    int w = api->x_DisplayWidth != NULL ? api->x_DisplayWidth(dpy, screen) : 0;
    int h = api->x_DisplayHeight != NULL ? api->x_DisplayHeight(dpy, screen) : 0;
    if (w <= 0 || h <= 0) return FALSE;
    log_debug("piGui: 最大化：没 WM（或 EWMH 没接），直接摆满 %dx%d\n", w, h);
    api->x_MoveResizeWindow(dpy, win, 0, 0, (unsigned int)w, (unsigned int)h);
    if (api->x_Sync != NULL) api->x_Sync(dpy, 0);
    return TRUE;
  }
#else  /*PIGUI_X11*/
  return FALSE;
#endif /*PIGUI_X11*/
}

/* 在独立子进程里运行外部选框工具（zenity / kdialog / osascript），读取 stdout。
 * 独立进程完全隔离地址空间，不会与 AWTK 导出的 HarfBuzz 符号撞库。
 * 等待期间按 30ms 非阻塞轮询并调用 SDL_PumpEvents 响应窗口管理器 _NET_WM_PING，
 * 避免 GNOME/Mutter 弹出「程序无响应」提示。 */
static bool_t posix_run_capture(const char* exe, char* const argv[], sb_t* out) {
  int fd[2];
  pid_t pid;
  int st = 0;
  bool_t exited = FALSE;
  bool_t eof = FALSE;
  char buf[1024];
  void (*p_sdl_pump)(void) = NULL;
  if (exe == NULL || argv == NULL || out == NULL) return FALSE;
  if (pipe(fd) != 0) return FALSE;
  pid = fork();
  if (pid < 0) {
    close(fd[0]);
    close(fd[1]);
    return FALSE;
  }
  if (pid == 0) {
    int devnull = open("/dev/null", O_WRONLY);
    close(fd[0]);
    dup2(fd[1], STDOUT_FILENO);
    close(fd[1]);
    if (devnull >= 0) {
      dup2(devnull, STDERR_FILENO);
      close(devnull);
    }
    execv(exe, argv);
    _exit(127);
  }
  close(fd[1]);
  fcntl(fd[0], F_SETFL, fcntl(fd[0], F_GETFL, 0) | O_NONBLOCK);
  p_sdl_pump = (void (*)(void))dlsym(RTLD_DEFAULT, "SDL_PumpEvents");
  while (!eof || !exited) {
    if (p_sdl_pump != NULL) p_sdl_pump();
    if (!eof) {
      struct pollfd pfd;
      pfd.fd = fd[0];
      pfd.events = POLLIN | POLLHUP;
      pfd.revents = 0;
      if (poll(&pfd, 1, 30) > 0) {
        for (;;) {
          ssize_t n = read(fd[0], buf, sizeof(buf));
          if (n > 0) {
            sb_append_n(out, buf, (size_t)n);
          } else if (n == 0) {
            eof = TRUE;
            break;
          } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            eof = TRUE;
            break;
          }
        }
      }
    } else {
      struct pollfd dummy;
      dummy.fd = -1;
      dummy.events = 0;
      poll(&dummy, 0, 30);
    }
    if (!exited) {
      pid_t r = waitpid(pid, &st, WNOHANG);
      if (r == pid || (r < 0 && errno != EINTR)) exited = TRUE;
    }
  }
  close(fd[0]);
  return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? TRUE : FALSE;
}

char* os_pick_folder(const char* init_dir_utf8) {
  sb_t out;
  char* res = NULL;
  bool_t ok = FALSE;
  sb_init(&out);
#ifdef __APPLE__
  {
    char* osa = os_find_in_path("osascript");
    if (osa != NULL) {
      char* argv[] = {osa, (char*)"-e", (char*)"POSIX path of (choose folder)", NULL};
      ok = posix_run_capture(osa, argv, &out);
      TKMEM_FREE(osa);
    }
  }
#else
  {
    char* zen = os_find_in_path("zenity");
    if (zen != NULL) {
      char* fn_arg = NULL;
      char* argv[8];
      int k = 0;
      argv[k++] = zen;
      argv[k++] = (char*)"--file-selection";
      argv[k++] = (char*)"--directory";
      argv[k++] = (char*)"--title";
      argv[k++] = (char*)TR("Choose a folder");
      if (init_dir_utf8 != NULL && init_dir_utf8[0] != '\0') {
        size_t len = strlen(init_dir_utf8);
        fn_arg = xstrdupf("--filename=%s%s", init_dir_utf8,
                          (len > 0 && init_dir_utf8[len - 1] == '/') ? "" : "/");
        if (fn_arg != NULL) argv[k++] = fn_arg;
      }
      argv[k] = NULL;
      ok = posix_run_capture(zen, argv, &out);
      TKMEM_FREE(fn_arg);
      TKMEM_FREE(zen);
    } else {
      char* kd = os_find_in_path("kdialog");
      if (kd != NULL) {
        char* start = (init_dir_utf8 != NULL && init_dir_utf8[0] != '\0') ? xstrdup(init_dir_utf8)
                                                                          : user_profile_dir();
        char* argv[] = {kd, (char*)"--getexistingdirectory",
                        start != NULL ? start : (char*)".", NULL};
        ok = posix_run_capture(kd, argv, &out);
        TKMEM_FREE(start);
        TKMEM_FREE(kd);
      } else {
        log_warn("piGui: 未找到 zenity 或 kdialog，无法弹出选文件夹框（可安装 zenity，或在命令行直接传入项目路径）\n");
      }
    }
  }
#endif
  if (ok && out.len > 0) {
    size_t len = out.len;
    const char* s = sb_str(&out);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) len--;
    while (len > 1 && s[len - 1] == '/') len--;
    if (len > 0) res = xstrndup(s, len);
  }
  sb_free(&out);
  return res;
}

bool_t os_set_dpi_aware(void) {
  /* X11 服务端不会把窗口位图拉伸（“高分屏缩放”在 X11 上是工具链自己按 DPI 换算的），
   * 本程序自己按 os_window_dpi() 换算字号，所以没什么要申报的，但结果算“成功”。 */
  return TRUE;
}

void os_hide_console(void) {
}

float os_window_dpi(void) {
  /* 真 DPI：查 X11（优先级见 x11_dpi_value）。查不到才退回 96（= 系统 100%），
     并且把“为什么退”写日志 —— 以前这里是直接写死 96，高分屏上字就特别小。 */
#ifdef PIGUI_X11
  {
    static char s_src[48] = {0};
    static bool_t s_logged = FALSE;
    const char* src = NULL;
    float dpi = x11_dpi_value(&src);
    if (dpi > 0.0f) {
      if (!s_logged || src == NULL || strcmp(s_src, src) != 0) {
        snprintf(s_src, sizeof(s_src), "%s", src == NULL ? "?" : src);
        if (!s_logged) {
          log_info("piGui: 屏幕 DPI=%.1f（来路：%s）\n", (double)dpi, src == NULL ? "?" : src);
          s_logged = TRUE;
        }
      }
      return dpi;
    }
    if (!s_logged) {
      log_warn("piGui: 屏幕上查不到 DPI（没设 Xft.dpi、没 XSETTINGS、X 也没报物理尺寸），"
               "当 96 用\n");
      s_logged = TRUE;
    }
  }
#else  /*PIGUI_X11*/
  static bool_t s_warned = FALSE;
  if (!s_warned) {
    log_warn("piGui: 这份二进制没编进 X11 支持（PIGUI_X11 未定义）：DPI 当 96 用\n");
    s_warned = TRUE;
  }
#endif /*PIGUI_X11*/
  return 96.0f;
}

float os_window_dpi_scale(void) {
  float dpi = os_window_dpi();
  return dpi > 0.0f ? (dpi / 96.0f) : 1.0f;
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
  /* 布局缩放比例：跟 Windows 同口径（= 屏幕 DPI / 96，不足 1 当 1）。 */
  float dpi = os_window_dpi();
  float s = (dpi > 0.0f) ? (dpi / 96.0f) : 1.0f;
  if (s < 1.0f) s = 1.0f;
  return s;
}
#endif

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

char* file_read_all(const char* path, int32_t* out_len) {
  FILE* fp = NULL;
  long sz = 0;
  char* buf = NULL;
  if (out_len != NULL) *out_len = 0;
  if (path == NULL) return NULL;
#ifdef _WIN32
  {
    wchar_t* wp = (wchar_t*)win_utf8_to_utf16(path);
    if (wp == NULL) return NULL;
    fp = _wfopen(wp, L"rb");
    TKMEM_FREE(wp);
  }
#else
  fp = fopen(path, "rb");
#endif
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
  if (buf != NULL) buf[sz] = '\0'; /* 不补末尾 \0：拿它当 C 串的调用方会读到堆外 */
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
  wchar_t* w = NULL;
  char* norm = NULL;
  char* p = NULL;
  int r;
  if (path == NULL) return FALSE;
  norm = xstrdup(path);
  if (norm == NULL) return FALSE;
  /* SHCreateDirectoryExW 不认 '/'：一层的时候好像还行，多层就直接失败。
     （path_join 拼出来的都是 '/'，所以这里统一换成 '\' 再交给它。） */
  for (p = norm; *p != '\0'; p++) {
    if (*p == '/') *p = '\\';
  }
  w = win_utf8_to_utf16(norm);
  if (w != NULL) {
    r = SHCreateDirectoryExW(NULL, w, NULL);
    ret = (r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS) ? TRUE : FALSE;
    if (!ret) log_warn("piGui: 建目录失败 %s（r=%d）\n", norm, r);
    TKMEM_FREE(w);
  }
  TKMEM_FREE(norm);
  return ret;
}
#else
bool_t path_ensure_dir(const char* path) {
  /* 一层一层建（Windows 那边用 SHCreateDirectoryExW）：AWTK 这个版本的 path_mkdir
     在 Linux 上没导出，自己写一层够用的。 */
  char buf[1024];
  size_t i, n;
  if (path == NULL || path[0] == '\0') return FALSE;
  n = strlen(path);
  if (n >= sizeof(buf)) return FALSE;
  memcpy(buf, path, n + 1);
  while (n > 1 && buf[n - 1] == '/') buf[--n] = '\0';
  for (i = 1; i < n; i++) {
    if (buf[i] != '/') continue;
    buf[i] = '\0';
    if (mkdir(buf, 0777) != 0 && errno != EEXIST) {
      buf[i] = '/';
      return FALSE;
    }
    buf[i] = '/';
  }
  if (mkdir(buf, 0777) != 0 && errno != EEXIST) return FALSE;
  return TRUE;
}
#endif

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
