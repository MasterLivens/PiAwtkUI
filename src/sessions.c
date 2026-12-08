/**
 * \file sessions.c
 */
#include "sessions.h"
#include <cJSON.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#endif

#define HEAD_BYTES (96 * 1024)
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

static void catalog_push(catalog_t* c, project_t* p) {
  if (c->n == c->cap) {
    c->cap = c->cap == 0 ? 8 : c->cap * 2;
    c->v = (project_t**)TKMEM_REALLOC(c->v, sizeof(project_t*) * (size_t)c->cap);
  }
  c->v[c->n++] = p;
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
  catalog_push(c, p);
  return p;
}

static void project_push(project_t* p, session_info_t* s) {
  if (p->n == p->cap) {
    p->cap = p->cap == 0 ? 8 : p->cap * 2;
    p->items = (session_info_t**)TKMEM_REALLOC(p->items, sizeof(session_info_t*) * (size_t)p->cap);
  }
  p->items[p->n++] = s;
}

/* 只读取文件开头，解析会话头与首条用户消息作为标题。 */
static void parse_session_head(const char* path, session_info_t* out) {
  FILE* f = fopen(path, "rb");
  char* buf;
  size_t got;
  char* p;
  char* line_end;
  int state = 0; /* 0=找 header，1=找首条用户消息 */

  if (f == NULL) return;
  buf = (char*)TKMEM_ALLOC(HEAD_BYTES + 1);
  if (buf == NULL) {
    fclose(f);
    return;
  }
  got = fread(buf, 1, HEAD_BYTES, f);
  fclose(f);
  buf[got] = '\0';

  p = buf;
  while (p != NULL && *p != '\0' && state < 2) {
    line_end = strchr(p, '\n');
    if (line_end != NULL) *line_end = '\0';
    if (*p == '{') {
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
            {
              /* 去掉换行并按 UTF-8 边界限制长度 */
              char* t = title.p;
              char* q;
              for (q = t; q != NULL && *q != '\0'; q++) {
                if (*q == '\n' || *q == '\r') *q = ' ';
              }
              if (t != NULL) {
                size_t i = 0;
                size_t chars = 0;
                while (t[i] != '\0' && chars < MAX_TITLE) {
                  unsigned char b = (unsigned char)t[i];
                  int len = 1;
                  if (b >= 0xF0) len = 4;
                  else if (b >= 0xE0) len = 3;
                  else if (b >= 0xC0) len = 2;
                  i += (size_t)len;
                  chars++;
                }
                out->title = xstrndup(t, i);
              }
            }
            sb_free(&title);
            state = 2;
          }
        }
        cJSON_Delete(rec);
      }
    }
    p = line_end == NULL ? NULL : line_end + 1;
  }

  TKMEM_FREE(buf);
}

#ifdef _WIN32
static int64_t filetime_to_ms(const FILETIME* ft) {
  ULARGE_INTEGER ull;
  ull.QuadPart = (((ULONGLONG)ft->dwHighDateTime) << 32) | ft->dwLowDateTime;
  return (int64_t)(ull.QuadPart / 10000ULL) - 11644473600000LL;
}

static int session_cmp_mtime(const void* a, const void* b) {
  const session_info_t* x = *(const session_info_t* const*)a;
  const session_info_t* y = *(const session_info_t* const*)b;
  if (x == NULL || y == NULL) return 0;
  if (x->mtime_ms != y->mtime_ms) return x->mtime_ms > y->mtime_ms ? -1 : 1;
  return tk_str_cmp(x->path, y->path);
}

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
            catalog_push(c, p);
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
#endif /*_WIN32*/

void catalog_scan(catalog_t* c) {
  const char* root = sessions_root_dir();
  c->root = xstrdup(root);
  c->total = 0;
#ifdef _WIN32
  scan_root(c, root);
#else
  log_warn("piGui: 此平台尚未实现会话扫描");
#endif
  /* 会话按修改时间倒序，每个项目只留最新的 MAX_SESSIONS_PER_PROJECT 个。
     以前是边扫边截：目录里是按文件名排序（文件名以时间开头 = 按时间正序），
     结果留下的是最旧的 40 个，刚建出来的会话反而看不到。 */
  {
    int32_t i, j;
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
  /* 保留手动添加但无会话的项目 */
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
  s->mtime_ms = file_mtime_ms_win(path);
  if (s->title == NULL) s->title = xstrdup("(无标题会话)");
  return s;
}

void session_info_destroy(session_info_t* s) {
  session_info_free(s);
}
