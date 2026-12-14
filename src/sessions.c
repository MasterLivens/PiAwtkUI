/**
 * \file sessions.c
 */
#include "i18n.h"
#include "sessions.h"
#include <cJSON.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else /*_WIN32*/
#include <dirent.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif /*_WIN32*/

#define HEAD_BYTES (96 * 1024)
#define TAIL_BYTES (64 * 1024)
#define MAX_TITLE 120
#define MAX_SESSIONS_PER_PROJECT 40

static char* s_root = NULL;

const char* sessions_root_dir(void) {
  if (s_root != NULL) return s_root;
  {
    char* env = env_get("PI_CODING_AGENT_SESSION_DIR");
    if (env != NULL && *env != '\0') {
      s_root = env;
      return s_root;
    }
    TKMEM_FREE(env);
  }
  {
    char* dir = user_profile_dir();
    if (dir == NULL) {
      s_root = xstrdup("sessions");
      return s_root;
    }
    {
      char* agent_dir = path_join(dir, ".pi/agent");
      char* settings = path_join(agent_dir, "settings.json");
      size_t len = 0;
      char* text = read_file_all(settings, &len);
      char* session_dir = NULL;
      if (text != NULL) {
        cJSON* root = cJSON_Parse(text);
        if (root != NULL) {
          cJSON* v = cJSON_GetObjectItemCaseSensitive(root, "sessionDir");
          if (cJSON_IsString(v) && v->valuestring != NULL) session_dir = xstrdup(v->valuestring);
          cJSON_Delete(root);
        }
        TKMEM_FREE(text);
      }
      if (session_dir != NULL && *session_dir != '\0') {
        s_root = session_dir;
      } else {
        TKMEM_FREE(session_dir);
        s_root = path_join(agent_dir, "sessions");
      }
      TKMEM_FREE(settings);
      TKMEM_FREE(agent_dir);
      TKMEM_FREE(dir);
    }
  }
  return s_root;
}

static void session_info_free(session_info_t* s) {
  if (s == NULL) return;
  TKMEM_FREE(s->path);
  TKMEM_FREE(s->id);
  TKMEM_FREE(s->cwd);
  TKMEM_FREE(s->title);
  TKMEM_FREE(s);
}

static void project_free(project_t* p) {
  int32_t i;
  if (p == NULL) return;
  for (i = 0; i < p->n; i++) session_info_free(p->items[i]);
  TKMEM_FREE(p->items);
  TKMEM_FREE(p->dir);
  TKMEM_FREE(p->name);
  TKMEM_FREE(p);
}

void catalog_init(catalog_t* c) {
  c->v = NULL;
  c->n = 0;
  c->cap = 0;
  c->root = NULL;
  c->total = 0;
}

void catalog_free(catalog_t* c) {
  int32_t i;
  for (i = 0; i < c->n; i++) project_free(c->v[i]);
  TKMEM_FREE(c->v);
  TKMEM_FREE(c->root); /* 以前没释放：每次换目录泄一份 */
  catalog_init(c);
}

/* 路径归一化：反斜杠当斜杠，去掉结尾多余的 '/'（只用于比较，不改原串） */
static void norm_path(char* dst, int32_t n, const char* src) {
  int32_t i = 0;
  if (dst == NULL || n <= 0) return;
  if (src == NULL) {
    dst[0] = '\0';
    return;
  }
  for (; *src != '\0' && i < n - 1; src++, i++) dst[i] = (*src == '\\' ? '/' : *src);
  dst[i] = '\0';
  while (i > 1 && dst[i - 1] == '/') {
    dst[i - 1] = '\0';
    i--;
  }
}

bool_t sessions_path_same(const char* a, const char* b) {
  char x[512], y[512];
  if (a == NULL || b == NULL) return FALSE;
  norm_path(x, sizeof(x), a);
  norm_path(y, sizeof(y), b);
  return tk_str_icmp(x, y) == 0;
}

project_t* catalog_find_project(catalog_t* c, const char* dir) {
  int32_t i;
  if (dir == NULL) return NULL;
  for (i = 0; i < c->n; i++) {
    if (sessions_path_same(c->v[i]->dir, dir)) return c->v[i];
  }
  return NULL;
}

static bool_t catalog_push(catalog_t* c, project_t* p) {
  if (c->n == c->cap) {
    project_t** nv;
    int32_t ncap = c->cap == 0 ? 8 : c->cap * 2;
    nv = (project_t**)TKMEM_REALLOC(c->v, sizeof(project_t*) * (size_t)ncap);
    if (nv == NULL) {
      /* 旧表保持原样可用；新对象没人接管，这里 free 并告知调用方失败
       * （不告知的话 catalog_add_project 会把它当成已收录，返一个已释放的 p）。 */
      project_free(p);
      return FALSE;
    }
    c->v = nv;
    c->cap = ncap;
  }
  c->v[c->n++] = p;
  return TRUE;
}

project_t* catalog_add_project(catalog_t* c, const char* dir) {
  project_t* p;
  if (dir == NULL) return NULL;
  p = catalog_find_project(c, dir);
  if (p != NULL) return p;
  p = TKMEM_ZALLOC(project_t);
  if (p == NULL) return NULL;
  p->dir = xstrdup(dir);
  p->name = xstrdup(dir_basename(dir));
  p->added = TRUE;
  p->mtime_ms = 0;
  if (!catalog_push(c, p)) return NULL; /* p 已被释放，不能递回去 */
  return p;
}

static bool_t project_push(project_t* p, session_info_t* s) {
  if (p->n == p->cap) {
    session_info_t** nv;
    int32_t ncap = p->cap == 0 ? 8 : p->cap * 2;
    nv = (session_info_t**)TKMEM_REALLOC(p->items, sizeof(session_info_t*) * (size_t)ncap);
    if (nv == NULL) {
      session_info_free(s);
      return FALSE; /* 先改 cap 后 realloc 的写法：失败时 cap 已被改大，下次会跳过扩容直接写越界 */
    }
    p->items = nv;
    p->cap = ncap;
  }
  p->items[p->n++] = s;
  return TRUE;
}

/* 清理标题中的换行并按 UTF-8 边界截断到 MAX_TITLE 个码点 */
static char* sanitize_title_utf8(const char* raw) {
  sb_t tmp;
  char* t;
  char* q;
  size_t i = 0;
  size_t chars = 0;
  char* res = NULL;
  if (raw == NULL) return NULL;
  sb_init(&tmp);
  sb_append(&tmp, raw);
  t = tmp.p;
  if (t != NULL) {
    for (q = t; *q != '\0'; q++) {
      if (*q == '\n' || *q == '\r') *q = ' ';
    }
    while (*t == ' ' || *t == '\t') t++;
    while (t[i] != '\0' && chars < MAX_TITLE) {
      const unsigned char* b = (const unsigned char*)(t + i);
      int32_t want = (b[0] >= 0xF0) ? 4 : ((b[0] >= 0xE0) ? 3 : ((b[0] >= 0xC0) ? 2 : 1));
      int32_t k = 1;
      while (k < want && (b[k] & 0xC0) == 0x80) k++;
      i += (size_t)k;
      chars++;
    }
    while (i > 0 && (t[i - 1] == ' ' || t[i - 1] == '\t')) i--;
    if (i > 0) res = xstrndup(t, i);
  }
  sb_free(&tmp);
  return res;
}

/* 在缓冲区里扫描所有 {"type":"session_info",...} 行，取最后一条非空 name */
static void scan_session_info_buf(char* buf, char** out_custom) {
  char* p = buf;
  while (p != NULL && *p != '\0') {
    char* line_end = strchr(p, '\n');
    if (line_end != NULL) *line_end = '\0';
    if (*p == '{' && strstr(p, "\"session_info\"") != NULL) {
      cJSON* rec = cJSON_Parse(p);
      if (rec != NULL) {
        cJSON* type = cJSON_GetObjectItemCaseSensitive(rec, "type");
        if (cJSON_IsString(type) && tk_str_eq(type->valuestring, "session_info")) {
          cJSON* name = cJSON_GetObjectItemCaseSensitive(rec, "name");
          if (cJSON_IsString(name) && name->valuestring[0] != '\0') {
            char* clean = sanitize_title_utf8(name->valuestring);
            if (clean != NULL) {
              TKMEM_FREE(*out_custom);
              *out_custom = clean;
            }
          }
        }
        cJSON_Delete(rec);
      }
    }
    p = line_end == NULL ? NULL : line_end + 1;
  }
}

/* 读取文件开头（+ 大文件末尾的 session_info 改名记录），解析会话头与标题。 */
static void parse_session_head(const char* path, session_info_t* out) {
  FILE* f = NULL;
  char* buf;
  size_t got;
  long fsize = 0;
  char* p;
  char* line_end;
  char* custom_name = NULL;
  int state = 0; /* 0=找 header，1=找首条用户消息 */

#ifdef _WIN32
  /* 会话目录在中文用户名下时 ANSI fopen 打不开，列表永远空 */
  {
    wchar_t* wp = (wchar_t*)win_utf8_to_utf16(path);
    if (wp == NULL) return;
    f = _wfopen(wp, L"rb");
    TKMEM_FREE(wp);
  }
#else
  f = fopen(path, "rb");
#endif

  if (f == NULL) return;
  if (fseek(f, 0, SEEK_END) == 0) {
    fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
  }
  buf = (char*)TKMEM_ALLOC(HEAD_BYTES + 1);
  if (buf == NULL) {
    fclose(f);
    return;
  }
  got = fread(buf, 1, HEAD_BYTES, f);
  buf[got] = '\0';

  p = buf;
  while (p != NULL && *p != '\0') {
    line_end = strchr(p, '\n');
    if (line_end != NULL) *line_end = '\0';
    if (*p == '{') {
      bool_t need_parse = (state < 2) || (strstr(p, "\"session_info\"") != NULL);
      if (need_parse) {
        cJSON* rec = cJSON_Parse(p);
        if (rec != NULL) {
          cJSON* type = cJSON_GetObjectItemCaseSensitive(rec, "type");
          if (state == 0 && cJSON_IsString(type) && tk_str_eq(type->valuestring, "session")) {
            cJSON* id = cJSON_GetObjectItemCaseSensitive(rec, "id");
            cJSON* cwd = cJSON_GetObjectItemCaseSensitive(rec, "cwd");
            if (cJSON_IsString(id)) out->id = xstrdup(id->valuestring);
            if (cJSON_IsString(cwd)) out->cwd = xstrdup(cwd->valuestring);
            state = 1;
          } else if (state == 1 && cJSON_IsString(type) && tk_str_eq(type->valuestring, "message")) {
            cJSON* msg = cJSON_GetObjectItemCaseSensitive(rec, "message");
            cJSON* role = msg == NULL ? NULL : cJSON_GetObjectItemCaseSensitive(msg, "role");
            if (cJSON_IsString(role) && tk_str_eq(role->valuestring, "user")) {
              sb_t title;
              cJSON* content = cJSON_GetObjectItemCaseSensitive(msg, "content");
              sb_init(&title);
              if (cJSON_IsString(content)) {
                sb_append(&title, content->valuestring);
              } else if (cJSON_IsArray(content)) {
                cJSON* item = NULL;
                cJSON_ArrayForEach(item, content) {
                  cJSON* t = cJSON_GetObjectItemCaseSensitive(item, "type");
                  if (cJSON_IsString(t) && tk_str_eq(t->valuestring, "text")) {
                    cJSON* txt = cJSON_GetObjectItemCaseSensitive(item, "text");
                    if (cJSON_IsString(txt)) sb_append(&title, txt->valuestring);
                    break;
                  }
                }
              }
              out->title = sanitize_title_utf8(title.p);
              sb_free(&title);
              state = 2;
            }
          } else if (cJSON_IsString(type) && tk_str_eq(type->valuestring, "session_info")) {
            cJSON* name = cJSON_GetObjectItemCaseSensitive(rec, "name");
            if (cJSON_IsString(name) && name->valuestring[0] != '\0') {
              char* clean = sanitize_title_utf8(name->valuestring);
              if (clean != NULL) {
                TKMEM_FREE(custom_name);
                custom_name = clean;
              }
            }
          }
          cJSON_Delete(rec);
        }
      }
    }
    p = line_end == NULL ? NULL : line_end + 1;
  }

  /* 文件超过 HEAD_BYTES 时，再读末尾 64KB 找追加在文件尾的 session_info 改名记录 */
  if (fsize > (long)HEAD_BYTES) {
    long off = fsize > (long)TAIL_BYTES ? (fsize - (long)TAIL_BYTES) : 0;
    if (fseek(f, off, SEEK_SET) == 0) {
      size_t tgot = fread(buf, 1, TAIL_BYTES, f);
      buf[tgot] = '\0';
      scan_session_info_buf(buf, &custom_name);
    }
  }
  fclose(f);
  TKMEM_FREE(buf);

  if (custom_name != NULL) {
    TKMEM_FREE(out->title);
    out->title = custom_name;
  }
}

#ifdef _WIN32
static int64_t filetime_to_ms(const FILETIME* ft) {
  ULARGE_INTEGER ull;
  ull.QuadPart = (((ULONGLONG)ft->dwHighDateTime) << 32) | ft->dwLowDateTime;
  return (int64_t)(ull.QuadPart / 10000ULL) - 11644473600000LL;
}
#endif /*_WIN32*/

/* 会话排序用的比较器：不按平台分，只要 mtime_ms 口径一致（自 1970 的毫秒）。 */
static int session_cmp_mtime(const void* a, const void* b) {
  const session_info_t* x = *(const session_info_t* const*)a;
  const session_info_t* y = *(const session_info_t* const*)b;
  if (x == NULL || y == NULL) return 0;
  if (x->mtime_ms != y->mtime_ms) return x->mtime_ms > y->mtime_ms ? -1 : 1;
  return tk_str_cmp(x->path, y->path);
}

#ifdef _WIN32
static void scan_project_dir(catalog_t* c, const char* dir_utf8) {
  char* pattern = xstrdupf("%s/*.jsonl", dir_utf8);
  wchar_t* wp = win_utf8_to_utf16(pattern);
  WIN32_FIND_DATAW fd;
  HANDLE h;

  if (wp == NULL) {
    TKMEM_FREE(pattern);
    return;
  }
  h = FindFirstFileW(wp, &fd);
  TKMEM_FREE(wp);
  TKMEM_FREE(pattern);
  if (h == INVALID_HANDLE_VALUE) return;

  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    {
      char* name = win_utf16_to_utf8(fd.cFileName);
      char* full = path_join(dir_utf8, name);
      session_info_t* s = TKMEM_ZALLOC(session_info_t);
      if (s != NULL) {
        project_t* p;
        s->path = full;
        s->mtime_ms = filetime_to_ms(&fd.ftLastWriteTime);
        parse_session_head(full, s);
        full = NULL; /* 归 session 所有 */

        p = catalog_find_project(c, s->cwd != NULL ? s->cwd : dir_utf8);
        if (p == NULL) {
          p = TKMEM_ZALLOC(project_t);
          if (p != NULL) {
            p->dir = xstrdup(s->cwd != NULL ? s->cwd : dir_utf8);
            p->name = xstrdup(dir_basename(p->dir));
            if (!catalog_push(c, p)) p = NULL; /* 收录失败：p 已被释放，别拿它去 project_push */
          }
        }
        if (p != NULL) {
          if (s->mtime_ms > p->mtime_ms) p->mtime_ms = s->mtime_ms;
          project_push(p, s);
          c->total++;
        } else {
          session_info_free(s);
        }
      } else {
        TKMEM_FREE(full);
      }
      TKMEM_FREE(name);
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
}

static void scan_root(catalog_t* c, const char* root) {
  char* pattern = xstrdupf("%s/*", root);
  wchar_t* wp = win_utf8_to_utf16(pattern);
  WIN32_FIND_DATAW fd;
  HANDLE h;

  if (wp == NULL) {
    TKMEM_FREE(pattern);
    return;
  }
  h = FindFirstFileW(wp, &fd);
  TKMEM_FREE(wp);
  TKMEM_FREE(pattern);
  if (h == INVALID_HANDLE_VALUE) return;

  do {
    const wchar_t* name = fd.cFileName;
    if (name[0] == L'.' && (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'))) continue;
    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
    {
      char* sub = win_utf16_to_utf8(name);
      char* full = path_join(root, sub);
      scan_project_dir(c, full);
      TKMEM_FREE(full);
      TKMEM_FREE(sub);
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
}
#else /*_WIN32*/

/* stat 里的修改时间 -> 自 1970 的毫秒（跟 Windows 那边 filetime_to_ms 同一个口径）。 */
static int64_t stat_mtime_ms(const struct stat* st) {
#if defined(__APPLE__) || defined(__FreeBSD__)
  return (int64_t)st->st_mtimespec.tv_sec * 1000LL +
         (int64_t)st->st_mtimespec.tv_nsec / 1000000LL;
#else
  return (int64_t)st->st_mtim.tv_sec * 1000LL + (int64_t)st->st_mtim.tv_nsec / 1000000LL;
#endif
}

/* 把一个会话文件收进目录表：和 Windows 版 scan_project_dir 里同一段逻辑（只是取名字/
 * 时间的方式不一样）。会话属于哪个项目看 jsonl 里的 cwd，看丌到才用所在目录。 */
static void scan_add_session(catalog_t* c, const char* dir_utf8, const char* full,
                             int64_t mtime_ms) {
  session_info_t* s = TKMEM_ZALLOC(session_info_t);
  if (s == NULL) return;
  s->path = xstrdup(full);
  s->mtime_ms = mtime_ms;
  parse_session_head(full, s);
  {
    project_t* p = catalog_find_project(c, s->cwd != NULL ? s->cwd : dir_utf8);
    if (p == NULL) {
      p = TKMEM_ZALLOC(project_t);
      if (p != NULL) {
        p->dir = xstrdup(s->cwd != NULL ? s->cwd : dir_utf8);
        p->name = xstrdup(dir_basename(p->dir));
        if (!catalog_push(c, p)) p = NULL; /* 收录失败：p 已释放，别拿它去 project_push */
      }
    }
    if (p != NULL) {
      if (s->mtime_ms > p->mtime_ms) p->mtime_ms = s->mtime_ms;
      project_push(p, s);
      c->total++;
    } else {
      session_info_free(s);
    }
  }
}

static void scan_project_dir(catalog_t* c, const char* dir_utf8) {
  DIR* d = opendir(dir_utf8);
  struct dirent* de;
  if (d == NULL) return;
  while ((de = readdir(d)) != NULL) {
    const char* name = de->d_name;
    size_t len = strlen(name);
    struct stat st;
    char* full;
    if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
    if (len < 6 || strcmp(name + len - 6, ".jsonl") != 0) continue;
    full = path_join(dir_utf8, name);
    if (full == NULL) continue;
    if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) {
      TKMEM_FREE(full);
      continue;
    }
    scan_add_session(c, dir_utf8, full, stat_mtime_ms(&st));
    TKMEM_FREE(full);
  }
  closedir(d);
}

static void scan_root(catalog_t* c, const char* root) {
  DIR* d = opendir(root);
  struct dirent* de;
  if (d == NULL) return; /* 还没有会话目录：空迥面，不是错 */
  while ((de = readdir(d)) != NULL) {
    const char* name = de->d_name;
    struct stat st;
    char* full;
    if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
    full = path_join(root, name);
    if (full == NULL) continue;
    if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode)) {
      TKMEM_FREE(full);
      continue;
    }
    scan_project_dir(c, full);
    TKMEM_FREE(full);
  }
  closedir(d);
}
#endif /*_WIN32*/

void catalog_scan(catalog_t* c) {
  const char* root = sessions_root_dir();
  char** added = NULL;
  int32_t n_added = 0, i, k = 0;

  /* 扫之前先把整张表清掉（只把用户手动加的项目名留下）。
     以前不清：scan_root 是“往下追加”的，同一个会话每扫一次就多一份 ——
     删一条会话 / 停一个进程都会触发重扫，于是侧栅反而多出重复行、项目上的会话数也跟着涨。 */
  for (i = 0; i < c->n; i++) {
    if (c->v[i] != NULL && c->v[i]->added && c->v[i]->dir != NULL) k++;
  }
  if (k > 0) {
    added = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)k);
    k = 0;
    for (i = 0; i < c->n && added != NULL; i++) {
      if (c->v[i] != NULL && c->v[i]->added && c->v[i]->dir != NULL)
        added[k++] = xstrdup(c->v[i]->dir);
    }
    n_added = k;
  }
  catalog_free(c);
  catalog_init(c);
  c->root = xstrdup(root);
  c->total = 0;
  scan_root(c, root); /* Windows 用 FindFirstFileW，其它平台用 opendir：两个实现同一口径 */
  /* 会话按修改时间倒序，每个项目只留最新的 MAX_SESSIONS_PER_PROJECT 个。
     以前是边扫边截：目录里是按文件名排序（文件名以时间开头 = 按时间正序），
     结果留下的是最旧的 40 个，刚建出来的会话反而看不到。 */
  {
    int32_t j;
    for (i = 0; i < c->n; i++) {
      project_t* p = c->v[i];
      if (p->n > 1) qsort(p->items, (size_t)p->n, sizeof(session_info_t*), session_cmp_mtime);
      while (p->n > MAX_SESSIONS_PER_PROJECT) {
        session_info_free(p->items[p->n - 1]);
        p->items[p->n - 1] = NULL;
        p->n--;
      }
    }
    c->total = 0;
    for (i = 0; i < c->n; i++) {
      for (j = 0; j < c->v[i]->n; j++) c->total++;
    }
  }
  /* 手动添加但目录里没会话的项目：重扫后还要留着（不然选了空文件夹下一页就没了） */
  for (i = 0; i < n_added; i++) {
    catalog_add_project(c, added[i]);
    TKMEM_FREE(added[i]);
  }
  TKMEM_FREE(added);
}

#ifdef _WIN32
static int64_t file_mtime_ms_win(const char* path) {
  int64_t ret = 0;
  wchar_t* w = win_utf8_to_utf16(path);
  WIN32_FILE_ATTRIBUTE_DATA info;
  if (w == NULL) return 0;
  if (GetFileAttributesExW(w, GetFileExInfoStandard, &info)) {
    ret = filetime_to_ms(&(info.ftLastWriteTime));
  }
  TKMEM_FREE(w);
  return ret;
}
#define file_mtime_ms_local(p) file_mtime_ms_win(p)
#else /*_WIN32*/
static int64_t file_mtime_ms_posix(const char* path) {
  struct stat st;
  if (path == NULL || stat(path, &st) != 0) return 0;
  return stat_mtime_ms(&st);
}
#define file_mtime_ms_local(p) file_mtime_ms_posix(p)
#endif /*_WIN32*/

session_info_t* session_info_load(const char* path) {
  session_info_t* s = NULL;
  if (path == NULL) return NULL;
  s = (session_info_t*)TKMEM_ALLOC(sizeof(session_info_t));
  if (s == NULL) return NULL;
  memset(s, 0, sizeof(session_info_t));
  s->path = xstrdup(path);
  parse_session_head(path, s);
  if (s->cwd == NULL) {
    char* dir = path_parent(path);
    char* base = dir == NULL ? NULL : path_parent(dir);
    if (base != NULL) s->cwd = xstrdup(base);
    TKMEM_FREE(base);
    TKMEM_FREE(dir);
  }
  s->mtime_ms = file_mtime_ms_local(path);
  if (s->title == NULL) s->title = xstrdup(TR("(untitled session)"));
  return s;
}

void session_info_destroy(session_info_t* s) {
  session_info_free(s);
}

/* ==================== 删会话（侧栏右键 / 批量删） ==================== */
/*
 * 删会话不真删：把 .jsonl 挪到
 *     %LOCALAPPDATA%\piGui\trash\<年月日-时分秒>\<项目名>\<文件名>
 * 后悔了把文件拷回原来的会话目录就认得出来（按时间戳分一层，重复删不会互相盖掉；
 * 再按项目名分一层，不同项目里同名会话不会撞）。
 * 只有 PIGUI_PURGE=1 才真删（开发/回归脚本用，界面里不提这个开关）。
 */

char* sessions_trash_dir(void) {
  char* base = app_state_dir();
  char* dir = path_join(base == NULL ? (char*)"piGui" : base, "trash");
  TKMEM_FREE(base);
  return dir;
}

#ifdef _WIN32
static bool_t win_delete_file(const char* path) {
  void* w = win_utf8_to_utf16(path);
  BOOL ok = FALSE;
  if (w == NULL) return FALSE;
  ok = DeleteFileW((const wchar_t*)w);
  TKMEM_FREE(w);
  if (!ok) log_warn("piGui: 删文件失败 %s（gle=%lu）\n", path, GetLastError());
  return ok ? TRUE : FALSE;
}

/* 先当同盘处理（MoveFileExW 最干净），跨盘就复制 + 删原件 */
static bool_t win_move_file(const char* src, const char* dst) {
  void* sw = win_utf8_to_utf16(src);
  void* dw = win_utf8_to_utf16(dst);
  BOOL ok = FALSE;
  if (sw == NULL || dw == NULL) {
    TKMEM_FREE(sw);
    TKMEM_FREE(dw);
    return FALSE;
  }
  /* 不覆盖：两边都可能已经有同名文件（回收/还原都可能是往回挪）。
     同名的情况由 move_named 另起一个名字解决。 */
  ok = MoveFileExW((const wchar_t*)sw, (const wchar_t*)dw, 0);
  if (!ok && GetLastError() == ERROR_NOT_SAME_DEVICE) {
    /* bFailIfExists=TRUE：目标已存在就报错，不静默覆盖（同名由 move_named 另外起名，
     * 这里再兜一层防竞态窗口里的覆盖） */
    ok = CopyFileW((const wchar_t*)sw, (const wchar_t*)dw, TRUE);
    if (ok) DeleteFileW((const wchar_t*)sw);
  }
  if (!ok) log_warn("piGui: 挪文件失败 %s -> %s（gle=%lu）\n", src, dst, GetLastError());
  TKMEM_FREE(sw);
  TKMEM_FREE(dw);
  return ok ? TRUE : FALSE;
}
#endif /*_WIN32*/

/* 目标文件在不在（Windows 走宽字符，别的路径里有非 ASCII 也认）。 */
static bool_t file_exists_local(const char* p) {
#ifdef _WIN32
  return win_file_exists(p);
#else
  FILE* f = p == NULL ? NULL : fopen(p, "rb");
  if (f == NULL) return FALSE;
  fclose(f);
  return TRUE;
#endif
}

/* 把 src 挪到 dstDir\fname：目录自动建；名字撞了就加 ~2 ~3（哪边都不覆盖）。
 * 删（挪进回收）和还原（挪回会话目录）都走这一条。 */
static bool_t move_named(const char* src, const char* dstDir, const char* fname, char* out,
                         size_t out_size) {
  char* dst = NULL;
  bool_t done = FALSE;
  if (src == NULL || dstDir == NULL || fname == NULL) return FALSE;
  if (!path_ensure_dir(dstDir)) {
    log_warn("piGui: 建目录失败 %s\n", dstDir);
    return FALSE;
  }
  dst = path_join(dstDir, fname);
  if (dst == NULL) return FALSE;
  if (file_exists_local(dst)) {
    const char* dot = strrchr(fname, '.');
    size_t base_len = (dot == NULL || dot == fname) ? strlen(fname) : (size_t)(dot - fname);
    const char* ext = dot == NULL ? (char*)"" : dot;
    int32_t n = 2;
    for (;;) {
      /* 必须拼回目标目录：以前只造了文件名，文件会被挪到当前工作目录而不是回收目录 */
      char* alt = xstrdupf("%.*s~%d%s", (int)base_len, fname, (int)n, ext);
      char* cand = alt == NULL ? NULL : path_join(dstDir, alt);
      TKMEM_FREE(alt);
      if (cand == NULL) break;
      if (!file_exists_local(cand)) {
        TKMEM_FREE(dst);
        dst = cand;
        break;
      }
      TKMEM_FREE(cand);
      n++;
      if (n > 200) break;
    }
  }
#ifdef _WIN32
  done = win_move_file(src, dst);
#else
  /* 同盘：rename 一把抹平；跳盘（EXDEV）：复制一遂删原件（跟 Windows 那边
     MoveFileExW 失败后走 CopyFileW+DeleteFileW 同一个意思）。 */
  done = (rename(src, dst) == 0) ? TRUE : FALSE;
  if (!done && errno == EXDEV) {
    FILE* in = fopen(src, "rb");
    FILE* out = fopen(dst, "wb");
    bool_t ok = (in != NULL && out != NULL);
    char buf[65536];
    size_t got;
    while (ok && (got = fread(buf, 1, sizeof(buf), in)) > 0) {
      if (fwrite(buf, 1, got, out) != got) ok = FALSE;
    }
    if (in != NULL) fclose(in);
    if (out != NULL) fclose(out);
    if (ok) {
      done = (remove(src) == 0) ? TRUE : FALSE;
    } else {
      if (out != NULL) remove(dst);
      log_warn("piGui: 跳盘复制失败 %s -> %s\n", src, dst);
    }
  }
  if (!done) log_warn("piGui: 挪文件失败 %s -> %s\n", src, dst);
#endif
  if (done && out != NULL && out_size > 0) tk_snprintf(out, out_size, "%s", dst);
  TKMEM_FREE(dst);
  return done;
}

bool_t sessions_delete_file(const char* path, char* dst, size_t dst_size) {
  char* parent = NULL;
  char* trash = NULL;
  char* stamp = NULL;
  char* day = NULL;
  char* dir = NULL;
  const char* proj = NULL;
  const char* fname = NULL;
  bool_t done = FALSE;

  if (path == NULL || *path == '\0') return FALSE;
  if (dst != NULL && dst_size > 0) dst[0] = '\0';

  if (env_get_bool("PIGUI_PURGE")) {
#ifdef _WIN32
    done = win_delete_file(path);
    if (done) log_debug("piGui: 删会话（PIGUI_PURGE，不进回收）%s\n", path);
#else
    done = remove(path) == 0 ? TRUE : FALSE;
#endif
    return done;
  }

  parent = path_parent(path); /* <会话目录>/<项目名> */
  /* 回退名不能用 "?"：那是 Windows 非法路径字符，建目录会失败 */
  proj = parent == NULL ? (char*)"misc" : dir_basename(parent);
  fname = dir_basename(path);
  {
    int y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
#ifdef _WIN32
    SYSTEMTIME st;
    GetLocalTime(&st);
    y = (int)st.wYear;
    mo = (int)st.wMonth;
    d = (int)st.wDay;
    hh = (int)st.wHour;
    mi = (int)st.wMinute;
    ss = (int)st.wSecond;
#else
    time_t now = time(NULL);
    struct tm lt;
    if (localtime_r(&now, &lt) != NULL) {
      y = 1900 + lt.tm_year;
      mo = lt.tm_mon + 1;
      d = lt.tm_mday;
      hh = lt.tm_hour;
      mi = lt.tm_min;
      ss = lt.tm_sec;
    }
#endif
    /* 一次删除一个时间戳目录：一批一堆不会互相盖，看时间就知道是哪次删的 */
    stamp = xstrdupf("%04d%02d%02d-%02d%02d%02d", y, mo, d, hh, mi, ss);
  }
  trash = sessions_trash_dir();
  day = path_join(trash, stamp); /* trash/<这一批的时间戳> */
  dir = path_join(day, proj);    /* 再按项目分一层：不同项目里同名会话不会撞 */
  done = move_named(path, dir, fname, dst, dst_size);
  if (done) log_debug("piGui: 会话挪进回收 %s -> %s\n", path, dst == NULL ? "?" : dst);

  TKMEM_FREE(parent);
  TKMEM_FREE(trash);
  TKMEM_FREE(stamp);
  TKMEM_FREE(day);
  TKMEM_FREE(dir);
  return done;
}

/* 撤销删除：把回收目录里那份挪回原来的位置。返回 TRUE 时 dst 里是它现在的路径。 */
bool_t sessions_undelete(const char* trash_path, const char* orig_path, char* dst,
                         size_t dst_size) {
  char* dir = NULL;
  const char* fname = NULL;
  bool_t done = FALSE;
  if (dst != NULL && dst_size > 0) dst[0] = '\0';
  if (trash_path == NULL || orig_path == NULL) return FALSE;
  if (!file_exists_local(trash_path)) {
    log_warn("piGui: 还原失败，回收里那份不在了 %s\n", trash_path);
    return FALSE;
  }
  dir = path_parent(orig_path);
  fname = dir_basename(orig_path);
  done = move_named(trash_path, dir, fname, dst, dst_size);
  if (done) log_debug("piGui: 会话放回原处 %s -> %s\n", trash_path, dst == NULL ? orig_path : dst);
  TKMEM_FREE(dir);
  return done;
}

/* 从会话文件末尾扫描最后一条有效条目的 id（用于追加 session_info 时正确挂上 parentId，
 * 避免破坏 pi 的树状 parentId 链导致重开会话变空）。同时跳过之前缺少 parentId 的旧 rename-* 条目。 */
static bool_t find_last_entry_id(const char* path, char* out_id, size_t out_cap) {
  FILE* f = NULL;
  char* buf = NULL;
  long fsize = 0;
  long off = 0;
  size_t got = 0;
  char* p;
  bool_t found = FALSE;
  if (path == NULL || out_id == NULL || out_cap == 0) return FALSE;
  out_id[0] = '\0';
#ifdef _WIN32
  {
    wchar_t* wp = (wchar_t*)win_utf8_to_utf16(path);
    if (wp != NULL) {
      f = _wfopen(wp, L"rb");
      TKMEM_FREE(wp);
    }
  }
#else
  f = fopen(path, "rb");
#endif
  if (f == NULL) return FALSE;
  if (fseek(f, 0, SEEK_END) == 0) {
    fsize = ftell(f);
    off = fsize > (long)TAIL_BYTES ? (fsize - (long)TAIL_BYTES) : 0;
    fseek(f, off, SEEK_SET);
  }
  buf = (char*)TKMEM_ALLOC(TAIL_BYTES + 1);
  if (buf == NULL) {
    fclose(f);
    return FALSE;
  }
  got = fread(buf, 1, TAIL_BYTES, f);
  fclose(f);
  buf[got] = '\0';

  p = buf;
  if (off > 0) {
    /* 若从文件中间截断，跳过第一条可能不完整的残行 */
    char* nl = strchr(p, '\n');
    p = (nl != NULL) ? (nl + 1) : NULL;
  }
  while (p != NULL && *p != '\0') {
    char* nl = strchr(p, '\n');
    if (nl != NULL) *nl = '\0';
    if (*p == '{') {
      cJSON* rec = cJSON_Parse(p);
      if (rec != NULL) {
        cJSON* type = cJSON_GetObjectItemCaseSensitive(rec, "type");
        cJSON* id = cJSON_GetObjectItemCaseSensitive(rec, "id");
        if (cJSON_IsString(type) && !tk_str_eq(type->valuestring, "session") &&
            cJSON_IsString(id) && id->valuestring[0] != '\0') {
          cJSON* pid = cJSON_GetObjectItemCaseSensitive(rec, "parentId");
          bool_t broken_rename = tk_str_eq(type->valuestring, "session_info") &&
                                 strncmp(id->valuestring, "rename-", 7) == 0 && pid == NULL;
          if (!broken_rename) {
            tk_snprintf(out_id, out_cap, "%s", id->valuestring);
            found = TRUE;
          }
        }
        cJSON_Delete(rec);
      }
    }
    p = (nl == NULL) ? NULL : (nl + 1);
  }
  TKMEM_FREE(buf);
  return found;
}

bool_t sessions_rename_file(const char* path, const char* new_title) {
  FILE* f = NULL;
  char* clean = NULL;
  cJSON* obj = NULL;
  char* json = NULL;
  char id_buf[64];
  char parent_id[128];
  char ts_buf[64];
  bool_t has_parent = FALSE;
  bool_t ok = FALSE;
  if (path == NULL || path[0] == '\0' || new_title == NULL) return FALSE;
  clean = sanitize_title_utf8(new_title);
  if (clean == NULL || clean[0] == '\0') {
    TKMEM_FREE(clean);
    return FALSE;
  }
  has_parent = find_last_entry_id(path, parent_id, sizeof(parent_id));
  {
    int64_t ms = now_ms();
    tk_snprintf(id_buf, sizeof(id_buf), "rename-%lld", (long long)ms);
    {
      time_t now = time(NULL);
      struct tm tm_utc;
#ifdef _WIN32
      gmtime_s(&tm_utc, &now);
#else
      gmtime_r(&now, &tm_utc);
#endif
      strftime(ts_buf, sizeof(ts_buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    }
  }
  obj = cJSON_CreateObject();
  if (obj == NULL) {
    TKMEM_FREE(clean);
    return FALSE;
  }
  cJSON_AddStringToObject(obj, "type", "session_info");
  cJSON_AddStringToObject(obj, "id", id_buf);
  if (has_parent) {
    cJSON_AddStringToObject(obj, "parentId", parent_id);
  } else {
    cJSON_AddNullToObject(obj, "parentId");
  }
  cJSON_AddStringToObject(obj, "timestamp", ts_buf);
  cJSON_AddStringToObject(obj, "name", clean);
  json = cJSON_PrintUnformatted(obj);
  cJSON_Delete(obj);
  TKMEM_FREE(clean);
  if (json == NULL) return FALSE;

#ifdef _WIN32
  {
    wchar_t* wp = (wchar_t*)win_utf8_to_utf16(path);
    if (wp != NULL) {
      f = _wfopen(wp, L"ab");
      TKMEM_FREE(wp);
    }
  }
#else
  f = fopen(path, "ab");
#endif
  if (f != NULL) {
    size_t len = strlen(json);
    if (fwrite(json, 1, len, f) == len && fputc('\n', f) != EOF) {
      fflush(f);
      ok = TRUE;
    }
    fclose(f);
  }
  cJSON_free(json);
  if (ok) log_debug("piGui: 会话改名 %s -> %s\n", path, new_title);
  return ok;
}

