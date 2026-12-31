/**
 * \file sessions.c
 */
#include "i18n.h"
#include "sessions.h"
#include <cJSON.h>
#include <string.h>
#include <stdio.h>

#define HEAD_BYTES (96 * 1024)
#define TAIL_BYTES (64 * 1024)
#define MAX_TITLE 120
#define MAX_SESSIONS_PER_PROJECT 40

static char* s_root = NULL;

const char* sessions_root_dir(void) {
  if (s_root != NULL) return s_root;
  {
    char* env = platform_get_env("PI_CODING_AGENT_SESSION_DIR");
    if (env != NULL && *env != '\0') {
      s_root = env;
      return s_root;
    }
    TKMEM_FREE(env);
  }
  {
    char* dir = platform_get_home_dir();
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
  TKMEM_FREE(s->host_id);
  TKMEM_FREE(s->agent_kind);
  TKMEM_FREE(s);
}

static bool_t project_push(project_t* p, session_info_t* s);

static void project_free(project_t* p) {
  int32_t i;
  if (p == NULL) return;
  for (i = 0; i < p->n; i++) session_info_free(p->items[i]);
  TKMEM_FREE(p->items);
  TKMEM_FREE(p->dir);
  TKMEM_FREE(p->name);
  TKMEM_FREE(p->host_id);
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

/* 归一化路径 root 是否是 path 的上级目录（严格在内部，不含 root 本身）。
   拒绝 "."/".." 段，避免路径穿越。 */
static bool_t norm_path_is_under(const char* root, const char* path) {
  char r[1024], p[1024];
  int32_t i, rl;
  const char* q;
  if (root == NULL || path == NULL) return FALSE;
  norm_path(r, sizeof(r), root);
  norm_path(p, sizeof(p), path);
  rl = (int32_t)strlen(r);
  if (rl == 0 || (int32_t)strlen(p) <= rl) return FALSE;
  for (i = 0; i < rl; i++) {
#ifdef _WIN32
    char a = r[i] >= 'A' && r[i] <= 'Z' ? (char)(r[i] - 'A' + 'a') : r[i];
    char b = p[i] >= 'A' && p[i] <= 'Z' ? (char)(p[i] - 'A' + 'a') : p[i];
    if (a != b) return FALSE;
#else
    if (r[i] != p[i]) return FALSE;
#endif
  }
  if (p[rl] != '/') return FALSE;
  q = p + rl + 1;
  while (*q != '\0') {
    const char* s = q;
    size_t len;
    while (*q != '\0' && *q != '/') q++;
    len = (size_t)(q - s);
    if (len == 0 || (len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.')) return FALSE;
    if (*q == '/') q++;
  }
  return TRUE;
}

bool_t sessions_path_is_inside_root(const char* path) {
  return norm_path_is_under(sessions_root_dir(), path);
}

bool_t sessions_path_same(const char* a, const char* b) {
  char x[512], y[512];
  if (a == NULL || b == NULL) return FALSE;
  norm_path(x, sizeof(x), a);
  norm_path(y, sizeof(y), b);
  return tk_str_icmp(x, y) == 0;
}

static bool_t host_id_same(const char* a, const char* b) {
  const char* x = (a != NULL && a[0] != '\0') ? a : "";
  const char* y = (b != NULL && b[0] != '\0') ? b : "";
  return tk_str_eq(x, y);
}

project_t* catalog_find_project_host(catalog_t* c, const char* dir, const char* host_id) {
  int32_t i;
  if (dir == NULL) return NULL;
  for (i = 0; i < c->n; i++) {
    if (!host_id_same(c->v[i]->host_id, host_id)) continue;
    if (sessions_path_same(c->v[i]->dir, dir)) return c->v[i];
  }
  return NULL;
}

project_t* catalog_find_project(catalog_t* c, const char* dir) {
  return catalog_find_project_host(c, dir, NULL);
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

project_t* catalog_add_project_host(catalog_t* c, const char* dir, const char* host_id) {
  project_t* p;
  if (dir == NULL) return NULL;
  p = catalog_find_project_host(c, dir, host_id);
  if (p != NULL) return p;
  p = TKMEM_ZALLOC(project_t);
  if (p == NULL) return NULL;
  p->dir = xstrdup(dir);
  p->name = xstrdup(dir_basename(dir));
  if (host_id != NULL && host_id[0] != '\0') p->host_id = xstrdup(host_id);
  p->added = TRUE;
  p->mtime_ms = 0;
  if (!catalog_push(c, p)) return NULL; /* p 已被释放，不能递回去 */
  return p;
}

project_t* catalog_add_project(catalog_t* c, const char* dir) {
  return catalog_add_project_host(c, dir, NULL);
}

void catalog_add_remote_session_ex(project_t* p, const char* path, const char* id, const char* cwd,
                                   const char* title, int64_t mtime_ms, bool_t damaged) {
  catalog_add_remote_session_ex2(p, path, id, cwd, title, mtime_ms, damaged, NULL);
}

void catalog_add_remote_session_ex2(project_t* p, const char* path, const char* id, const char* cwd,
                                    const char* title, int64_t mtime_ms, bool_t damaged,
                                    const char* agent_kind) {
  session_info_t* s;
  if (p == NULL || path == NULL) return;
  {
    int32_t i;
    for (i = 0; i < p->n; i++) {
      if (sessions_path_same(p->items[i]->path, path)) return;
    }
  }
  s = TKMEM_ZALLOC(session_info_t);
  if (s == NULL) return;
  s->path = xstrdup(path);
  s->id = (id != NULL && id[0] != '\0') ? xstrdup(id) : NULL;
  s->cwd = xstrdup((cwd != NULL && cwd[0] != '\0') ? cwd : p->dir);
  s->title = (title != NULL && title[0] != '\0') ? xstrdup(title) : NULL;
  s->host_id = (p->host_id != NULL && p->host_id[0] != '\0') ? xstrdup(p->host_id) : NULL;
  s->agent_kind = (agent_kind != NULL && agent_kind[0] != '\0') ? xstrdup(agent_kind) : NULL;
  s->mtime_ms = mtime_ms;
  s->damaged = damaged;
  if (!project_push(p, s)) return;
  if (mtime_ms > p->mtime_ms) p->mtime_ms = mtime_ms;
}

const char* agent_kind_badge(const char* agent_kind) {
  if (agent_kind == NULL || agent_kind[0] == '\0') return "";
  if (tk_str_eq(agent_kind, "pi")) return "";
  if (tk_str_eq(agent_kind, "codex")) return "[Codex]";
  if (tk_str_eq(agent_kind, "antigravity") || tk_str_eq(agent_kind, "agy")) return "[AGY]";
  if (tk_str_eq(agent_kind, "hermes")) return "[Hermes]";
  return "";
}

void catalog_add_remote_session(project_t* p, const char* path, const char* id, const char* cwd,
                               const char* title, int64_t mtime_ms) {
  catalog_add_remote_session_ex(p, path, id, cwd, title, mtime_ms, FALSE);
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

/* 流式扫描 [start_off, EOF) 里的 session_info 改名记录（取最后一条）。
   改名记录是追加在 jsonl 里的时间线记录，改名后继续聊就会落在几 MB 文件的中间 ——
   以前只看开头 96KB/末尾 64KB，看不到中间的改名记录，侧栏退回第一条用户消息。
   为了不让长会话多时每次重扫都重读全部文件：
   - 只扫头部 96KB 之后的部分（头里已经解析过）；
   - 用 memchr 找换行，只累积长度 <= 8KB 的小行（超长消息行直接跳过）；
   - 结果按 (路径, mtime, size) 缓存：文件没变直接复用；文件只是追加了内容就从上一次
     扫到的位置接着扫新增部分。 */
#define SESSION_INFO_LINE_MAX 8192
#define TITLE_CACHE_MAX 128

typedef struct _session_title_cache_t {
  char* path;
  int64_t mtime_ms;
  int64_t size;
  char* custom;
} session_title_cache_t;

static session_title_cache_t s_title_cache[TITLE_CACHE_MAX];
static int32_t s_title_cache_next = 0;

static session_title_cache_t* title_cache_find(const char* path, bool_t create) {
  int32_t i;
  session_title_cache_t* slot = NULL;
  if (path == NULL || path[0] == '\0') return NULL;
  for (i = 0; i < TITLE_CACHE_MAX; i++) {
    if (s_title_cache[i].path != NULL && tk_str_eq(s_title_cache[i].path, path)) {
      return &s_title_cache[i];
    }
    if (slot == NULL && s_title_cache[i].path == NULL) slot = &s_title_cache[i];
  }
  if (!create) return NULL;
  if (slot == NULL) {
    slot = &s_title_cache[s_title_cache_next];
    s_title_cache_next = (s_title_cache_next + 1) % TITLE_CACHE_MAX;
    TKMEM_FREE(slot->path);
    TKMEM_FREE(slot->custom);
    memset(slot, 0, sizeof(*slot));
  }
  slot->path = xstrdup(path);
  return slot;
}

static void info_line_append(sb_t* line, bool_t* skip, const char* seg, size_t n) {
  if (*skip || n == 0) return;
  if (line->len + n > SESSION_INFO_LINE_MAX) {
    *skip = TRUE;
    sb_clear(line);
    return;
  }
  sb_append_n(line, seg, n);
}

static void info_line_process(sb_t* line, char** out_custom) {
  if (line->len > 0 && sb_str(line)[0] == '{' &&
      strstr(sb_str(line), "\"session_info\"") != NULL) {
    scan_session_info_buf((char*)sb_str(line), out_custom);
  }
}

static void scan_session_info_range(fs_file_t* f, int64_t start_off, char** out_custom) {
  char* chunk = NULL;
  sb_t line;
  bool_t skip = FALSE;
  int32_t got = 0;
  if (f == NULL) return;
  chunk = (char*)TKMEM_ALLOC(64 * 1024);
  if (chunk == NULL) return;
  sb_init(&line);
  fs_file_seek(f, (int32_t)start_off);
  while ((got = fs_file_read(f, chunk, 64 * 1024)) > 0) {
    int32_t pos = 0;
    while (pos < got) {
      char* nl = (char*)memchr(chunk + pos, '\n', (size_t)(got - pos));
      if (nl == NULL) {
        info_line_append(&line, &skip, chunk + pos, (size_t)(got - pos));
        break;
      }
      {
        int32_t end = (int32_t)(nl - chunk);
        info_line_append(&line, &skip, chunk + pos, (size_t)(end - pos));
        if (!skip) info_line_process(&line, out_custom);
        sb_clear(&line);
        skip = FALSE;
        pos = end + 1;
      }
    }
  }
  if (!skip) info_line_process(&line, out_custom);
  sb_free(&line);
  TKMEM_FREE(chunk);
}

/* 读取文件开头（+ 全文件扫描 session_info 改名记录），解析会话头与标题。 */
static void parse_session_head(const char* path, session_info_t* out) {
  fs_file_t* f = NULL;
  char* buf;
  int32_t got;
  int64_t fsize = 0;
  int32_t tail_off = 0; /* 头部缓冲区里最后一行（可能不完整）的起始偏移 */
  char* p;
  char* line_end;
  char* custom_name = NULL;
  bool_t got_header = FALSE;
  bool_t got_title = FALSE;

  f = fs_open_file(os_fs(), path, "rb");
  if (f == NULL) {
    out->damaged = TRUE;
    return;
  }
  fsize = fs_file_size(f);
  buf = (char*)TKMEM_ALLOC(HEAD_BYTES + 1);
  if (buf == NULL) {
    fs_file_close(f);
    return;
  }
  got = fs_file_read(f, buf, HEAD_BYTES);
  if (got < 0) got = 0;
  buf[got] = '\0';

  p = buf;
  while (p != NULL && *p != '\0') {
    tail_off = (int32_t)(p - buf);
    line_end = strchr(p, '\n');
    if (line_end != NULL) *line_end = '\0';
    if (*p == '{') {
      bool_t need_parse = (!got_header || !got_title) || (strstr(p, "\"session_info\"") != NULL);
      if (need_parse) {
        cJSON* rec = cJSON_Parse(p);
        if (rec != NULL) {
          cJSON* type = cJSON_GetObjectItemCaseSensitive(rec, "type");
          if (!got_header && cJSON_IsString(type) && tk_str_eq(type->valuestring, "session")) {
            cJSON* id = cJSON_GetObjectItemCaseSensitive(rec, "id");
            cJSON* cwd = cJSON_GetObjectItemCaseSensitive(rec, "cwd");
            cJSON* ak = cJSON_GetObjectItemCaseSensitive(rec, "agentKind");
            if (cJSON_IsString(id)) out->id = xstrdup(id->valuestring);
            if (cJSON_IsString(cwd)) out->cwd = xstrdup(cwd->valuestring);
            if (cJSON_IsString(ak) && ak->valuestring[0] != '\0') out->agent_kind = xstrdup(ak->valuestring);
            got_header = TRUE;
          } else if (!got_title && cJSON_IsString(type) && tk_str_eq(type->valuestring, "message")) {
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
              got_title = TRUE;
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

  /* 改名记录可能在文件任意位置（改名后继续聊就会落到中间）：按缓存增量扫描剩余部分 */
  {
    fs_stat_info_t fst;
    int64_t mtime_ms = (fs_stat(os_fs(), path, &fst) == RET_OK) ? (int64_t)fst.mtime * 1000LL : 0;
    session_title_cache_t* tc = title_cache_find(path, TRUE);
    char* final_custom = NULL;
    if (tc != NULL && tc->mtime_ms == mtime_ms && tc->size == fsize) {
      /* 文件没变：直接用上次结果，不再读文件内容 */
      final_custom = tc->custom != NULL ? xstrdup(tc->custom) : NULL;
      if (final_custom == NULL && custom_name != NULL) {
        final_custom = custom_name;
        custom_name = NULL;
      }
    } else {
      bool_t do_scan = (fsize > (int64_t)got);
      int64_t scan_from = tail_off;
      if (tc != NULL && tc->mtime_ms != mtime_ms && fsize > tc->size && tc->size > 0) {
        /* 只是追加了新内容：老结果当基准，只扫上一次结尾之后的新增部分 */
        scan_from = tc->size;
        do_scan = TRUE;
        final_custom = tc->custom != NULL ? xstrdup(tc->custom) : NULL;
        if (final_custom == NULL && custom_name != NULL) {
          final_custom = custom_name;
          custom_name = NULL;
        }
      } else {
        /* 首次扫 / 文件被截断改写过：头部已解析，剩下的从 tail_off 扫到尾 */
        final_custom = custom_name;
        custom_name = NULL;
      }
      if (do_scan) scan_session_info_range(f, scan_from, &final_custom);
      if (tc != NULL) {
        TKMEM_FREE(tc->custom);
        tc->custom = final_custom != NULL ? xstrdup(final_custom) : NULL;
        tc->size = fsize;
        tc->mtime_ms = mtime_ms;
      }
    }
    fs_file_close(f);
    TKMEM_FREE(buf);
    TKMEM_FREE(custom_name);

    out->damaged = !got_header;
    if (final_custom != NULL) {
      TKMEM_FREE(out->title);
      out->title = final_custom;
    }
    return;
  }
}

/* 会话排序用的比较器：只要 mtime_ms 口径一致（自 1970 的毫秒）。 */
static int session_cmp_mtime(const void* a, const void* b) {
  const session_info_t* x = *(const session_info_t* const*)a;
  const session_info_t* y = *(const session_info_t* const*)b;
  if (x == NULL || y == NULL) return 0;
  if (x->mtime_ms != y->mtime_ms) return x->mtime_ms > y->mtime_ms ? -1 : 1;
  return tk_str_cmp(x->path, y->path);
}

/* 把一个会话文件收进目录表：会话属于哪个项目看 jsonl 里的 cwd，
 * 若单条损坏文件缺头没有 cwd，则先继承同会话子目录里其他有效文件的真实 cwd，
 * 避免侧栏冒出 `--D--Work-...--` 这类原始目录名假项目。 */
static void catalog_insert_session(catalog_t* c, session_info_t* s, const char* fallback_dir) {
  const char* pdir = (s->cwd != NULL && s->cwd[0] != '\0') ? s->cwd : fallback_dir;
  project_t* p = catalog_find_project(c, pdir);
  if (p == NULL) {
    p = TKMEM_ZALLOC(project_t);
    if (p != NULL) {
      p->dir = xstrdup(pdir);
      p->name = xstrdup(dir_basename(p->dir));
      if (!catalog_push(c, p)) p = NULL;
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

static void scan_project_dir(catalog_t* c, const char* dir_utf8) {
  fs_dir_t* d = fs_open_dir(os_fs(), dir_utf8);
  fs_item_t item;
  char* sibling_cwd = NULL;
  session_info_t** orphans = NULL;
  int32_t n_orphans = 0;
  int32_t cap_orphans = 0;
  int32_t i;
  if (d == NULL) return;
  while (fs_dir_read(d, &item) == RET_OK) {
    const char* name = item.name;
    size_t len = strlen(name);
    char* full;
    session_info_t* s;
    if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
    if (len < 6 || strcmp(name + len - 6, ".jsonl") != 0) continue;
    full = path_join(dir_utf8, name);
    if (full == NULL) continue;
    if (!path_exists(full) || path_is_dir(full)) {
      TKMEM_FREE(full);
      continue;
    }
    s = TKMEM_ZALLOC(session_info_t);
    if (s != NULL) {
      fs_stat_info_t fst;
      s->path = xstrdup(full);
      if (fs_stat(os_fs(), full, &fst) == RET_OK) s->mtime_ms = (int64_t)fst.mtime * 1000LL;
      parse_session_head(full, s);
      if (s->cwd != NULL && s->cwd[0] != '\0') {
        if (sibling_cwd == NULL) sibling_cwd = xstrdup(s->cwd);
        catalog_insert_session(c, s, dir_utf8);
      } else {
        /* 缺 session 头的孤儿文件暂存，等本目录扫完后借用同目录正常会话的 cwd */
        if (n_orphans == cap_orphans) {
          int32_t nc = cap_orphans == 0 ? 4 : cap_orphans * 2;
          session_info_t** nv =
              (session_info_t**)TKMEM_REALLOC(orphans, sizeof(session_info_t*) * (size_t)nc);
          if (nv != NULL) {
            orphans = nv;
            cap_orphans = nc;
          }
        }
        if (n_orphans < cap_orphans) {
          orphans[n_orphans++] = s;
        } else {
          catalog_insert_session(c, s, sibling_cwd != NULL ? sibling_cwd : dir_utf8);
        }
      }
    }
    TKMEM_FREE(full);
  }
  fs_dir_close(d);
  for (i = 0; i < n_orphans; i++) {
    session_info_t* s = orphans[i];
    if (sibling_cwd != NULL) {
      TKMEM_FREE(s->cwd);
      s->cwd = xstrdup(sibling_cwd);
    }
    catalog_insert_session(c, s, sibling_cwd != NULL ? sibling_cwd : dir_utf8);
  }
  TKMEM_FREE(orphans);
  TKMEM_FREE(sibling_cwd);
}

static void scan_root(catalog_t* c, const char* root) {
  fs_dir_t* d = fs_open_dir(os_fs(), root);
  fs_item_t item;
  if (d == NULL) return;
  while (fs_dir_read(d, &item) == RET_OK) {
    const char* name = item.name;
    char* full;
    if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))) continue;
    full = path_join(root, name);
    if (full == NULL) continue;
    if (!path_is_dir(full)) {
      TKMEM_FREE(full);
      continue;
    }
    scan_project_dir(c, full);
    TKMEM_FREE(full);
  }
  fs_dir_close(d);
}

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

static int64_t file_mtime_ms_local(const char* path) {
  fs_stat_info_t fst;
  if (path == NULL) return 0;
  if (fs_stat(os_fs(), path, &fst) != RET_OK) return 0;
  return (int64_t)fst.mtime * 1000LL;
}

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

static bool_t file_exists_local(const char* p) {
  return path_exists(p);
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
  /* 同盘：rename 一把抹平；跳盘：复制一遍删原件。 */
  done = (fs_file_rename(os_fs(), src, dst) == RET_OK) ? TRUE : FALSE;
  if (!done && fs_copy_file(os_fs(), src, dst) == RET_OK) {
    done = (file_remove(src) == RET_OK) ? TRUE : FALSE;
    if (!done) file_remove(dst);
  }
  if (!done) log_warn("piGui: 挪文件失败 %s -> %s\n", src, dst);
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
  if (!sessions_path_is_inside_root(path)) {
    log_warn("piGui: 拒绝删除会话目录以外的文件 %s\n", path);
    return FALSE;
  }

  if (platform_env_get_bool("PIGUI_PURGE")) {
    done = (file_remove(path) == RET_OK) ? TRUE : FALSE;
    if (done) log_debug("piGui: 删会话（PIGUI_PURGE，不进回收）%s\n", path);
    return done;
  }

  parent = path_parent(path); /* <会话目录>/<项目名> */
  /* 回退名不能用 "?"：那是 Windows 非法路径字符，建目录会失败 */
  proj = parent == NULL ? (char*)"misc" : dir_basename(parent);
  fname = dir_basename(path);
  {
    int32_t y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
    platform_get_time_parts((int64_t)(platform_get_epoch_ms() / 1000), TRUE, &y, &mo, &d, &hh, &mi, &ss);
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
  if (!sessions_path_is_inside_root(orig_path)) {
    log_warn("piGui: 拒绝还原到会话目录以外 %s\n", orig_path);
    return FALSE;
  }
  {
    char* trash_root = sessions_trash_dir();
    bool_t inside_trash = trash_root != NULL && norm_path_is_under(trash_root, trash_path);
    TKMEM_FREE(trash_root);
    if (!inside_trash) {
      log_warn("piGui: 拒绝从回收目录以外还原 %s\n", trash_path);
      return FALSE;
    }
  }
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
  fs_file_t* f = NULL;
  char* buf = NULL;
  int64_t fsize = 0;
  int64_t off = 0;
  int32_t got = 0;
  char* p;
  bool_t found = FALSE;
  if (path == NULL || out_id == NULL || out_cap == 0) return FALSE;
  out_id[0] = '\0';
  f = fs_open_file(os_fs(), path, "rb");
  if (f == NULL) return FALSE;
  fsize = fs_file_size(f);
  off = fsize > (int64_t)TAIL_BYTES ? (fsize - (int64_t)TAIL_BYTES) : 0;
  fs_file_seek(f, (int32_t)off);
  buf = (char*)TKMEM_ALLOC(TAIL_BYTES + 1);
  if (buf == NULL) {
    fs_file_close(f);
    return FALSE;
  }
  got = fs_file_read(f, buf, TAIL_BYTES);
  if (got < 0) got = 0;
  fs_file_close(f);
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
  fs_file_t* f = NULL;
  char* clean = NULL;
  cJSON* obj = NULL;
  char* json = NULL;
  char id_buf[64];
  char parent_id[128];
  char ts_buf[64];
  bool_t has_parent = FALSE;
  bool_t ok = FALSE;
  if (path == NULL || path[0] == '\0' || new_title == NULL) return FALSE;
  if (!sessions_path_is_inside_root(path)) return FALSE;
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
      int32_t y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
      platform_get_time_parts((int64_t)(platform_get_epoch_ms() / 1000), FALSE, &y, &mo, &d, &hh, &mi, &ss);
      tk_snprintf(ts_buf, sizeof(ts_buf), "%04d-%02d-%02dT%02d:%02d:%02dZ", y, mo, d, hh, mi, ss);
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

  f = fs_open_file(os_fs(), path, "ab");
  if (f != NULL) {
    int32_t len = (int32_t)strlen(json);
    if (fs_file_write(f, json, len) == len && fs_file_write(f, "\n", 1) == 1) {
      ok = TRUE;
    }
    fs_file_close(f);
  }
  cJSON_free(json);
  if (ok) log_debug("piGui: 会话改名 %s -> %s\n", path, new_title);
  return ok;
}

