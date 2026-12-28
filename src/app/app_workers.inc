/* 多进程后台会话、远程目录异步刷新、折叠持久化、Fork 与会话切换 */
/* ------------------------------------------------------------ 多进程：后台会话继续跑
 * 一个会话 = 一个 pi 进程。点别的会话**不打断**正在跑的那轮：
 *   · 目标会话已经有进程 → 直接切过去看它（那边继续跑）
 *   · 前台进程闲着       → 复用前台进程发 switch_session（没在跑，谈不上打断）
 *   · 前台进程正忙       → 把它转后台，给目标会话另起一个进程（--session 绑定）
 * 同一会话里上一轮没结束就发提示词 → 用 follow_up 排队（pi 会在当前轮结束后开始这一轮），
 * 不再用 steer 插话，也不再靠 switch_session。
 * 进程上限 WORKER_MAX；满了先收空闲的后台进程，正在跑的不收。 */
#define WORKER_MAX 10

static void remote_approval_prompt(const char* approval_id, const char* requested_path,
                                   const char* op);

typedef struct _worker {
  pi_t* pi;
  char* cwd;
  char* session_path; /* 这个进程绑定的会话文件（get_state 会校准） */
  char* host_id;      /* NULL/空 = 本机；否则是 remote_host_t.name */
  bool_t fg;          /* 前台：界面显示它的转录 */
  bool_t streaming;   /* 它那一轮还没结束 */
  int32_t queue_count; /* 它自己队列里的待处理消息数（跟会话走，不跟界面全局走） */
} worker_t;

static bool_t host_same_id(const char* a, const char* b) {
  const char* x = (a != NULL && a[0] != '\0') ? a : "";
  const char* y = (b != NULL && b[0] != '\0') ? b : "";
  return tk_str_eq(x, y);
}

static worker_t s_wk[WORKER_MAX];
static int32_t s_wk_n = 0; /* 高位水位，槽位回收后置空不搬动 */

static void on_record(void* ctx, cJSON* rec);

static worker_t* fg_worker(void) {
  int32_t i;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && s_wk[i].fg) return s_wk + i;
  }
  return NULL;
}

static worker_t* worker_find_host(const char* session_path, const char* host_id) {
  int32_t i;
  if (session_path == NULL) return NULL;
  for (i = 0; i < s_wk_n; i++) {
    /* 已经退出的进程不能算“这个会话已经有进程”，否则点它会接到一个死管道上 */
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) &&
        host_same_id(s_wk[i].host_id, host_id) &&
        path_same(s_wk[i].session_path, session_path))
      return s_wk + i;
  }
  return NULL;
}

static worker_t* worker_find(const char* session_path) {
  int32_t i;
  if (session_path == NULL) return NULL;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) &&
        path_same(s_wk[i].session_path, session_path))
      return s_wk + i;
  }
  return NULL;
}

/* 这个目录下有没有还活着的进程（前台后台都算）——「在这个文件夹下新建会话」要用 */
static worker_t* worker_for_cwd_host(const char* dir, const char* host_id) {
  int32_t i;
  if (dir == NULL) return NULL;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) && host_same_id(s_wk[i].host_id, host_id) &&
        s_wk[i].cwd != NULL && path_same(s_wk[i].cwd, dir)) {
      return s_wk + i;
    }
  }
  return NULL;
}

static worker_t* worker_for_cwd(const char* dir) {
  return worker_for_cwd_host(dir, NULL);
}

/* 侧栏/状态栏用：后台里有几个还在跑 */
static int32_t bg_running(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_wk_n; i++) {
    if (!s_wk[i].fg && s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) && s_wk[i].streaming) n++;
  }
  return n;
}

/* 这个会话在后台跑着呢（点它不该打断） */
static bool_t worker_busy_session(const char* path) {
  worker_t* w = worker_find(path);
  return (w != NULL && pi_is_alive(w->pi) && w->streaming) ? TRUE : FALSE;
}

/* 会话的三种状态（枚举在 session_route.h，纯逻辑有单元测试）。
   以前到处拿 pi_is_alive() 当“在跑”，于是“只是点开过”也被说成在跑
   （用户原话：“我明明只是打开过，凭什么说它还在跑”）——这是那次交互重做的根因。
   见 docs/ixd/phase1-context.md + phase9-implementation-map.md §9.1。 */
/* 前台这一轮真的有事：除了 agent_start 之后的 streaming，还包括刚发出去、
   agent_start 还没回来的等待期（run_started_ms / chat.waiting）。 */
static bool_t fg_turn_active(void) {
  return session_turn_active(a.streaming, a.chat.waiting, a.run_started_ms > 0);
}

/* 注意前台那个 pi 不在后台 worker 数组里，得单独查 a.pi，否则“当前打开的会话”会被读成没开。 */
static session_state_t session_state_host(const char* path, const char* host_id) {
  worker_t* w = NULL;
  if (path == NULL) return SS_IDLE;
  if (a.pi != NULL && host_same_id(a.session_host, host_id) && a.session_path != NULL &&
      a.session_path[0] != '\0' && path_same(a.session_path, path))
    return session_state_classify(pi_is_alive(a.pi), fg_turn_active());
  w = worker_find_host(path, host_id);
  if (w == NULL) return SS_IDLE;
  return session_state_classify(TRUE, w->streaming);
}

static session_state_t session_state(const char* path) {
  return session_state_host(path, NULL);
}

static const char* session_state_word(session_state_t st) {
  switch (st) {
    case SS_BUSY:
      return TR("running");
    case SS_OPEN:
      return TR("opened");
    default:
      return TR("not open");
  }
}

/* 状态点：实心=进程在，空心圈=没进程。颜色只当加强，形状本身已经分得开（红绿色觉弱者读得出）。 */
static const char* session_dot_mark(session_state_t st) {
  static int32_t has = -1;
  if (has < 0) has = fonts_text_covers("\xe2\x97\x8f") ? 1 : 0; /* ● */
  if (!has) return st == SS_IDLE ? "o" : "*";
  return st == SS_IDLE ? "\xe2\x97\x8b" /* ○ */ : "\xe2\x97\x8f"; /* ● */
}

static const char* session_dot_style(session_state_t st) {
  switch (st) {
    case SS_BUSY:
      return "dot_busy"; /* 绿 #5FB27A：设各指示灯——绿=在跑 */
    case SS_OPEN:
      return "dot_open"; /* 黄 #D9A05B：开着待命 */
    default:
      return "dot_idle"; /* 灰空心 #6E6E6E：没进程（不用红，红归破坏性专用） */
  }
}

/* 几个会话里：真在跑的几个 / 进程还活着的几个 */
static int32_t busy_count_all(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) && s_wk[i].streaming) n++;
  }
  return n;
}

/* 直接改某个进程的绑定会话（复用进程 switch_session 之后要用） */
static void worker_set_session_here(worker_t* w, const char* path) {
  if (w == NULL) return;
  TKMEM_FREE(w->session_path);
  w->session_path = path == NULL ? NULL : xstrdup(path);
  a.sidebar_dirty = TRUE;
}

/* 目录里有没有这个会话文件；found 带出条目（标题可能为空：刚建的会话
   第一条消息还没落盘，要等下一次扫描才有标题） */
static bool_t catalog_find_session_host(const char* path, const char* host_id,
                                        session_info_t** found) {
  int32_t i, j;
  if (path == NULL) return FALSE;
  if (found != NULL) *found = NULL;
  for (i = 0; i < a.catalog.n; i++) {
    project_t* pr = a.catalog.v[i];
    for (j = 0; j < pr->n; j++) {
      if (pr->items[j] != NULL && path_same(pr->items[j]->path, path) &&
          host_same_id(pr->items[j]->host_id, host_id)) {
        if (found != NULL) *found = pr->items[j];
        return TRUE;
      }
    }
  }
  return FALSE;
}

static bool_t catalog_find_session(const char* path, session_info_t** found) {
  int32_t i, j;
  if (path == NULL) return FALSE;
  if (found != NULL) *found = NULL;
  for (i = 0; i < a.catalog.n; i++) {
    project_t* pr = a.catalog.v[i];
    for (j = 0; j < pr->n; j++) {
      if (pr->items[j] != NULL && path_same(pr->items[j]->path, path)) {
        if (found != NULL) *found = pr->items[j];
        return TRUE;
      }
    }
  }
  return FALSE;
}

/* 会话路径对应的远端主机名（NULL/空 = 本机）。先看正在运行的进程，再查 catalog。 */
static const char* session_host_of_path(const char* path) {
  int32_t i;
  session_info_t* s = NULL;
  if (path == NULL || path[0] == '\0') return NULL;
  if (a.session_path != NULL && a.session_host != NULL && a.session_host[0] != '\0' &&
      path_same(a.session_path, path))
    return a.session_host;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].session_path != NULL && path_same(s_wk[i].session_path, path))
      return (s_wk[i].host_id != NULL && s_wk[i].host_id[0] != '\0') ? s_wk[i].host_id : NULL;
  }
  if (catalog_find_session(path, &s) && s != NULL && s->host_id != NULL && s->host_id[0] != '\0')
    return s->host_id;
  return NULL;
}

static session_state_t session_state_auto(const char* path) {
  return session_state_host(path, session_host_of_path(path));
}

/* ==================== 远程会话目录异步刷新 ====================
 * 拉取远端 list_sessions 是网络操作，绝不能放在界面线程里同步做；
 * 后台线程拉取完只产生一份远端 catalog 缓存，主线程定时合并并刷新侧栏。 */
typedef struct _remote_cat_job_t {
  remote_host_t* hosts;
  int32_t n;
} remote_cat_job_t;

static tk_thread_t* s_rcat_thread = NULL;
static tk_mutex_t* s_rcat_lock = NULL;
static bool_t s_rcat_scanning = FALSE;
static bool_t s_rcat_pending = FALSE;
static bool_t s_rcat_new_ready = FALSE;
static catalog_t s_rcat_new;
static catalog_t s_rcat_cache;
static bool_t s_rcat_cache_valid = FALSE;

static void catalog_copy_project_into(catalog_t* dst, const project_t* sp) {
  project_t* dp;
  bool_t existed;
  int32_t j;
  if (dst == NULL || sp == NULL) return;
  existed = catalog_find_project_host(dst, sp->dir, sp->host_id) != NULL ? TRUE : FALSE;
  dp = catalog_add_project_host(dst, sp->dir, sp->host_id);
  if (dp == NULL) return;
  if (!existed) dp->added = FALSE; /* 远端缓存带回来的项目不算用户手动添加（除非本来就在） */
  for (j = 0; j < sp->n; j++) {
    const session_info_t* ss = sp->items[j];
    if (ss == NULL) continue;
    catalog_add_remote_session_ex(dp, ss->path, ss->id, ss->cwd, ss->title, ss->mtime_ms,
                                  ss->damaged);
  }
}

static void catalog_merge_remote_cache(catalog_t* c) {
  int32_t i, j, total = 0;
  if (c == NULL) return;
  if (s_rcat_cache_valid) {
    for (i = 0; i < s_rcat_cache.n; i++) {
      catalog_copy_project_into(c, s_rcat_cache.v[i]);
    }
  }
  for (i = 0; i < c->n; i++) {
    for (j = 0; j < c->v[i]->n; j++) total++;
  }
  c->total = total;
}

static void remote_catalog_cache_drop_host(const char* host_name) {
  catalog_t nc;
  int32_t i;
  if (host_name == NULL || host_name[0] == '\0' || !s_rcat_cache_valid) return;
  catalog_init(&nc);
  for (i = 0; i < s_rcat_cache.n; i++) {
    project_t* p = s_rcat_cache.v[i];
    if (p != NULL && p->host_id != NULL && tk_str_eq(p->host_id, host_name)) continue;
    catalog_copy_project_into(&nc, p);
  }
  catalog_free(&s_rcat_cache);
  s_rcat_cache = nc;
}

/* 远端删除/撤销后先同步更新本地远端缓存，侧栏立刻变化；随后再异步拉服务端真值。 */
static void remote_catalog_cache_forget_session(const char* path) {
  catalog_t nc;
  int32_t i, j;
  if (path == NULL || !s_rcat_cache_valid) return;
  catalog_init(&nc);
  for (i = 0; i < s_rcat_cache.n; i++) {
    project_t* sp = s_rcat_cache.v[i];
    project_t* dp = NULL;
    if (sp == NULL) continue;
    for (j = 0; j < sp->n; j++) {
      session_info_t* ss = sp->items[j];
      if (ss == NULL || ss->path == NULL || path_same(ss->path, path)) continue;
      if (dp == NULL) {
        dp = catalog_add_project_host(&nc, sp->dir, sp->host_id);
        if (dp == NULL) break;
        dp->added = FALSE;
      }
      catalog_add_remote_session_ex(dp, ss->path, ss->id, ss->cwd, ss->title, ss->mtime_ms,
                                    ss->damaged);
    }
  }
  catalog_free(&s_rcat_cache);
  s_rcat_cache = nc;
  s_rcat_cache_valid = TRUE;
}

static void remote_cat_job_free(remote_cat_job_t* job) {
  int32_t i;
  if (job == NULL) return;
  for (i = 0; i < job->n; i++) {
    TKMEM_FREE(job->hosts[i].name);
    TKMEM_FREE(job->hosts[i].host);
    TKMEM_FREE(job->hosts[i].token);
  }
  TKMEM_FREE(job->hosts);
  TKMEM_FREE(job);
}

static void* remote_cat_worker(void* args) {
  remote_cat_job_t* job = (remote_cat_job_t*)args;
  catalog_t tmp;
  int32_t i;
  catalog_init(&tmp);
  for (i = 0; i < job->n; i++) {
    remote_merge_catalog_host(&tmp, &job->hosts[i]);
  }
  if (s_rcat_lock != NULL) tk_mutex_lock(s_rcat_lock);
  catalog_free(&s_rcat_new);
  s_rcat_new = tmp;
  s_rcat_new_ready = TRUE;
  if (s_rcat_lock != NULL) tk_mutex_unlock(s_rcat_lock);
  remote_cat_job_free(job);
  return NULL;
}

static void remote_catalog_refresh_async(void) {
  int32_t i, n;
  remote_cat_job_t* job;
  if (s_rcat_lock == NULL) s_rcat_lock = tk_mutex_create();
  if (s_rcat_scanning) {
    s_rcat_pending = TRUE;
    return;
  }
  if (s_rcat_thread != NULL) {
    tk_thread_join(s_rcat_thread);
    tk_thread_destroy(s_rcat_thread);
    s_rcat_thread = NULL;
  }
  n = remote_hosts_count();
  if (n <= 0) {
    bool_t had = s_rcat_cache_valid && s_rcat_cache.n > 0;
    catalog_free(&s_rcat_cache);
    catalog_init(&s_rcat_cache);
    s_rcat_cache_valid = TRUE;
    s_rcat_pending = FALSE;
    if (had) catalog_rescan();
    return;
  }
  job = (remote_cat_job_t*)TKMEM_ZALLOC(remote_cat_job_t);
  if (job == NULL) return;
  job->n = n;
  job->hosts = (remote_host_t*)TKMEM_ZALLOCN(remote_host_t, n);
  if (job->hosts == NULL) {
    TKMEM_FREE(job);
    return;
  }
  for (i = 0; i < n; i++) {
    const remote_host_t* h = remote_host_at(i);
    if (h == NULL) continue;
    job->hosts[i].name = xstrdup(h->name == NULL ? "" : h->name);
    job->hosts[i].host = xstrdup(h->host == NULL ? "" : h->host);
    job->hosts[i].port = h->port;
    job->hosts[i].token = xstrdup(h->token == NULL ? "" : h->token);
  }
  s_rcat_scanning = TRUE;
  s_rcat_pending = FALSE;
  s_rcat_thread = tk_thread_create(remote_cat_worker, job);
  if (s_rcat_thread == NULL || tk_thread_start(s_rcat_thread) != RET_OK) {
    if (s_rcat_thread != NULL) tk_thread_destroy(s_rcat_thread);
    s_rcat_thread = NULL;
    s_rcat_scanning = FALSE;
    remote_cat_job_free(job);
  }
}

static uint64_t s_rcat_soon_at = 0;
static bool_t s_rcat_soon_want = FALSE;
/* 远端新建/发现会话后稍后刷一次远端目录（限流 1.5s，避免 get_state/消息事件高频回包反复连；
   限流窗口内的请求不丢，标记待办，由 remote_catalog_tick 在窗口结束后补刷一次）。 */
static void remote_catalog_refresh_soon(void) {
  uint64_t now = get_time_ms64();
  s_rcat_soon_want = TRUE;
  if (now < s_rcat_soon_at) return;
  s_rcat_soon_at = now + 1500;
  s_rcat_soon_want = FALSE;
  remote_catalog_refresh_async();
}

static ret_t remote_catalog_tick(const timer_info_t* timer) {
  bool_t got = FALSE;
  (void)timer;
  if (s_rcat_new_ready) {
    catalog_t tmp;
    if (s_rcat_lock != NULL) tk_mutex_lock(s_rcat_lock);
    tmp = s_rcat_new;
    catalog_init(&s_rcat_new);
    s_rcat_new_ready = FALSE;
    if (s_rcat_lock != NULL) tk_mutex_unlock(s_rcat_lock);
    if (s_rcat_thread != NULL) {
      tk_thread_join(s_rcat_thread);
      tk_thread_destroy(s_rcat_thread);
      s_rcat_thread = NULL;
    }
    s_rcat_scanning = FALSE;
    catalog_free(&s_rcat_cache);
    s_rcat_cache = tmp;
    s_rcat_cache_valid = TRUE;
    got = TRUE;
  }
  if (got) catalog_rescan();
  if (s_rcat_pending && !s_rcat_scanning) {
    s_rcat_pending = FALSE;
    remote_catalog_refresh_async();
  }
  if (s_rcat_soon_want && !s_rcat_scanning) {
    uint64_t now = get_time_ms64();
    if (now >= s_rcat_soon_at) {
      s_rcat_soon_want = FALSE;
      s_rcat_soon_at = now + 1500;
      remote_catalog_refresh_async();
    }
  }
  return RET_REPEAT;
}

static void remote_catalog_shutdown(void) {
  if (s_rcat_thread != NULL) {
    tk_thread_join(s_rcat_thread);
    tk_thread_destroy(s_rcat_thread);
    s_rcat_thread = NULL;
  }
  s_rcat_scanning = FALSE;
  s_rcat_pending = FALSE;
  catalog_free(&s_rcat_new);
  catalog_free(&s_rcat_cache);
  s_rcat_cache_valid = FALSE;
  s_rcat_new_ready = FALSE;
  if (s_rcat_lock != NULL) {
    tk_mutex_destroy(s_rcat_lock);
    s_rcat_lock = NULL;
  }
}

/* ==================== 项目文件夹折叠状态 ====================
 * 折叠状态单独记录在 app 级表里（按 host + 目录，持久化到 sidebar-collapsed.json），
 * 不再依赖每次 catalog_rescan/catalog_scan 重建出来的临时 project_t.collapsed；
 * 这样任何刷新（远端目录刷新、删除/停止/撤销后的重扫、重启）都不会把所有文件夹展开。 */
#define MAX_PROJ_COLLAPSE 512
typedef struct _proj_collapse_t {
  char* dir;
  char* host;
} proj_collapse_t;
static proj_collapse_t s_proj_collapse[MAX_PROJ_COLLAPSE];
static int32_t s_proj_collapse_n = 0;
static bool_t s_proj_collapse_loaded = FALSE;

static int32_t proj_collapse_find(const char* dir, const char* host) {
  int32_t i;
  if (dir == NULL) return -1;
  for (i = 0; i < s_proj_collapse_n; i++) {
    if (s_proj_collapse[i].dir != NULL && host_same_id(s_proj_collapse[i].host, host) &&
        path_same(s_proj_collapse[i].dir, dir))
      return i;
  }
  return -1;
}

static void proj_collapse_save(void) {
  char* base = app_state_dir();
  char* path = NULL;
  cJSON* arr;
  char* text;
  int32_t i;
  if (base == NULL) return;
  path = path_join(base, "sidebar-collapsed.json");
  TKMEM_FREE(base);
  if (path == NULL) return;
  arr = cJSON_CreateArray();
  if (arr == NULL) {
    TKMEM_FREE(path);
    return;
  }
  for (i = 0; i < s_proj_collapse_n; i++) {
    cJSON* it = cJSON_CreateObject();
    if (it == NULL) continue;
    cJSON_AddStringToObject(it, "dir", s_proj_collapse[i].dir == NULL ? "" : s_proj_collapse[i].dir);
    cJSON_AddStringToObject(it, "host",
                            s_proj_collapse[i].host == NULL ? "" : s_proj_collapse[i].host);
    cJSON_AddItemToArray(arr, it);
  }
  text = cJSON_PrintUnformatted(arr);
  cJSON_Delete(arr);
  if (text != NULL) {
    char* parent = path_parent(path);
    if (parent != NULL) {
      path_ensure_dir(parent);
      TKMEM_FREE(parent);
    }
    write_file_all(path, text, strlen(text));
    cJSON_free(text);
  }
  TKMEM_FREE(path);
}

static void proj_collapse_load(void) {
  char* base;
  char* path;
  char* text;
  cJSON* root;
  if (s_proj_collapse_loaded) return;
  s_proj_collapse_loaded = TRUE;
  base = app_state_dir();
  if (base == NULL) return;
  path = path_join(base, "sidebar-collapsed.json");
  TKMEM_FREE(base);
  if (path == NULL) return;
  text = read_file_all(path, NULL);
  TKMEM_FREE(path);
  if (text == NULL) return;
  root = cJSON_Parse(text);
  TKMEM_FREE(text);
  if (root == NULL) return;
  {
    cJSON* arr = cJSON_IsArray(root) ? root : cJSON_GetObjectItemCaseSensitive(root, "projects");
    if (cJSON_IsArray(arr)) {
      cJSON* it = NULL;
      cJSON_ArrayForEach(it, arr) {
        cJSON* dv;
        cJSON* hv;
        const char* dir;
        const char* host;
        if (s_proj_collapse_n >= MAX_PROJ_COLLAPSE || !cJSON_IsObject(it)) continue;
        dv = cJSON_GetObjectItemCaseSensitive(it, "dir");
        hv = cJSON_GetObjectItemCaseSensitive(it, "host");
        dir = cJSON_IsString(dv) ? dv->valuestring : NULL;
        host = cJSON_IsString(hv) ? hv->valuestring : NULL;
        if (dir == NULL || dir[0] == '\0') continue;
        if (proj_collapse_find(dir, host) >= 0) continue;
        s_proj_collapse[s_proj_collapse_n].dir = xstrdup(dir);
        s_proj_collapse[s_proj_collapse_n].host =
            (host != NULL && host[0] != '\0') ? xstrdup(host) : NULL;
        s_proj_collapse_n++;
      }
    }
  }
  cJSON_Delete(root);
}

static bool_t project_is_collapsed(const project_t* p) {
  if (p == NULL || p->dir == NULL) return FALSE;
  if (!s_proj_collapse_loaded) proj_collapse_load();
  return proj_collapse_find(p->dir, p->host_id) >= 0 ? TRUE : FALSE;
}

static void project_toggle_collapsed(project_t* p) {
  bool_t next;
  int32_t idx;
  if (p == NULL || p->dir == NULL) return;
  if (!s_proj_collapse_loaded) proj_collapse_load();
  next = project_is_collapsed(p) ? FALSE : TRUE;
  idx = proj_collapse_find(p->dir, p->host_id);
  if (next) {
    if (idx < 0 && s_proj_collapse_n < MAX_PROJ_COLLAPSE) {
      s_proj_collapse[s_proj_collapse_n].dir = xstrdup(p->dir);
      s_proj_collapse[s_proj_collapse_n].host =
          (p->host_id != NULL && p->host_id[0] != '\0') ? xstrdup(p->host_id) : NULL;
      s_proj_collapse_n++;
    }
  } else if (idx >= 0) {
    int32_t i;
    TKMEM_FREE(s_proj_collapse[idx].dir);
    TKMEM_FREE(s_proj_collapse[idx].host);
    for (i = idx; i + 1 < s_proj_collapse_n; i++) s_proj_collapse[i] = s_proj_collapse[i + 1];
    s_proj_collapse_n--;
    memset(&s_proj_collapse[s_proj_collapse_n], 0, sizeof(s_proj_collapse[0]));
  }
  p->collapsed = next;
  proj_collapse_save();
}

/* pi 刚新建的会话文件在磁盘扫描里还没有 → 侧栏里看不到也就点不回去，补扫一次 */
static uint64_t s_enscan_at = 0;
static uint64_t s_encheck_at = 0;

/* 这个路径是不是某个远端会话（前台或后台进程）的会话文件：
 * 远端新会话的文件要等第一条消息才落盘，没落盘前本地 catalog 永远查不到，
 * 不能每 3 秒全量 catalog_rescan（会把用户刚点的折叠状态/滚动位置冲掉），等远端缓存刷新即可。 */
static bool_t session_path_is_remote(const char* path) {
  int32_t i;
  if (path == NULL) return FALSE;
  if (a.session_host != NULL && a.session_host[0] != '\0' && a.session_path != NULL &&
      path_same(a.session_path, path))
    return TRUE;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].host_id != NULL && s_wk[i].host_id[0] != '\0' && s_wk[i].session_path != NULL &&
        path_same(s_wk[i].session_path, path))
      return TRUE;
  }
  return FALSE;
}

static void catalog_ensure_session(const char* path) {
  uint64_t now = get_time_ms64();
  session_info_t* got = NULL;
  bool_t have = catalog_find_session(path, &got);
  bool_t need_title = have && (got == NULL || got->title == NULL || got->title[0] == '\0');
  if (path == NULL || (have && !need_title)) return;
  if (!have && session_path_is_remote(path)) return; /* 远端会话等 list_sessions 缓存合并 */
  if (need_title && !a.streaming && bg_running() == 0) return; /* 没在跑就别一直扫盘 */
  if (now < s_encheck_at) return; /* 检查也限流：一秒最多一次 */
  s_encheck_at = now + 1000;
  if (now < s_enscan_at) return; /* 全量扫描不便宜，最多 3 秒补一次 */
  s_enscan_at = now + 3000;
  log_debug("piGui: 侧栏里这个会话还不对（没有行/没标题），重新扫描目录\n");
  catalog_rescan();
}

/* 界面状态变了就同步回前台进程（会话文件、跑没跑） */
static void worker_fg_sync(void) {
  worker_t* w = fg_worker();
  bool_t active;
  if (w == NULL) return;
  /* 刚发出消息、agent_start 还没回来时 fg_turn_active() 也是真：
     这样降后台后不会被当成空闲进程回收掉，也不会显示成“已打开” */
  active = fg_turn_active();
  if (w->streaming != active) {
    /* 跑没跑变了就得重画侧栏：状态点（运行中/已打开）不能等到下次有别的原因才更新 */
    w->streaming = active;
    a.sidebar_dirty = TRUE;
  } else {
    w->streaming = active;
  }
  if ((a.session_path == NULL && w->session_path != NULL) ||
      (a.session_path != NULL && w->session_path == NULL) ||
      (a.session_path != NULL && w->session_path != NULL && !tk_str_eq(a.session_path, w->session_path))) {
    TKMEM_FREE(w->session_path);
    w->session_path = a.session_path == NULL ? NULL : xstrdup(a.session_path);
    a.sidebar_dirty = TRUE; /* 侧栏「当前/运行中」标记要重画 */
  }
  w->queue_count = a.queue_count;
  if (!host_same_id(a.session_host, w->host_id)) {
    TKMEM_FREE(w->host_id);
    w->host_id = (a.session_host != NULL && a.session_host[0] != '\0') ? xstrdup(a.session_host) : NULL;
    a.sidebar_dirty = TRUE;
  }
}

/* 关掉一个进程。槽位就地清空（不搬动）：pi_start 里存的回调 ctx 是指向本数组的指针，
 * 搬动会让那个指针悬空。 */
static void worker_close(worker_t* w) {
  if (w == NULL) return;
  if (w->fg) {
    w->fg = FALSE;
    if (a.pi == w->pi) a.pi = NULL;
  }
  if (w->pi != NULL) {
    if (s_q_owner == w->pi) queue_undo_clear();
    /* 这个进程名下的待答提问先标成已取消：否则槽位里留着悬空 pi 指针，
       之后点卡片会把应答发给已释放的进程 */
    q_cancel_for_pi(w->pi);
    pi_stop(w->pi);
    pi_destroy(w->pi);
    w->pi = NULL;
  }
  TKMEM_FREE(w->cwd);
  TKMEM_FREE(w->session_path);
  TKMEM_FREE(w->host_id);
  w->cwd = NULL;
  w->session_path = NULL;
  w->host_id = NULL;
  w->streaming = FALSE;
}

static int32_t worker_alive_count(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi)) n++;
  }
  return n;
}

/* 腾一个槽出来：先捡空槽；没有就收掉一个空闲的后台进程（正在跑的不收），再没有就失败 */
static worker_t* worker_slot(const char* cwd, const char* session_path, const char* host_id) {
  int32_t i;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi == NULL) break;
    /* 死掉的后台进程直接回收，别占着槽位 */
    if (!s_wk[i].fg && !pi_is_alive(s_wk[i].pi)) {
      worker_close(s_wk + i);
      break;
    }
  }
  if (i >= s_wk_n && s_wk_n < WORKER_MAX) i = s_wk_n++;
  if (i >= s_wk_n) {
    /* 满了：回收一个后台进程。正在跑的一个都不能关（那就是打断用户说的"别打断"），
       空闲的（哪怕进程还活着）关掉不丢任何东西 */
    int32_t j;
    for (j = 0; j < s_wk_n; j++) {
      if (s_wk[j].fg || s_wk[j].pi == NULL) continue;
      if (s_wk[j].streaming) continue;
      log_debug("piGui: 进程位满了，回收空闲的后台会话 %s\n",
                s_wk[j].session_path == NULL ? "?" : dir_basename(s_wk[j].session_path));
      worker_close(s_wk + j);
      break;
    }
    for (i = 0; i < s_wk_n; i++) {
      if (s_wk[i].pi == NULL) break;
    }
  }
  if (i >= s_wk_n) return NULL;
  {
    worker_t* w = s_wk + i;
    w->pi = pi_create();
    w->cwd = cwd == NULL ? NULL : xstrdup(cwd);
    w->session_path = session_path == NULL ? NULL : xstrdup(session_path);
    w->host_id = (host_id != NULL && host_id[0] != '\0') ? xstrdup(host_id) : NULL;
    w->fg = FALSE;
    w->streaming = FALSE;
    w->queue_count = 0;
    return w;
  }
}

static bool_t local_hub_is_running(void);
static bool_t local_hub_is_external_only(void);
static void local_hub_mark_offline(void);
static void local_hub_fill_host(remote_host_t* out);

/* 起进程：远端会话通过 remote_host 连接；本机会话在用户已启动本机服务（或跨重启保留的本机服务在线）
 * 时走本机 Hub（支持多端同步），未启动本机服务时直接本地拉起 pi --mode rpc。 */
static bool_t worker_launch(worker_t* w, char** err) {
  bool_t ok;
  if (w == NULL || w->pi == NULL) return FALSE;
  if (w->host_id != NULL) {
    ok = pi_start_remote(w->pi, w->host_id, w->cwd, w->session_path, on_record, w, err);
  } else {
    if (w->cwd != NULL && !path_is_dir(w->cwd)) {
      log_warn("piGui: 项目目录不存在，不启动本机会话：%s\n", w->cwd);
      app_logf("步骤：项目目录不存在，不启动本机会话：%s", w->cwd);
      if (err != NULL) {
        *err = xstrdupf(TR("Project folder does not exist (it may have been deleted):\n%s"), w->cwd);
      }
      return FALSE;
    }
    if (local_hub_is_running()) {
      remote_host_t lh;
      char* hub_err = NULL;
      local_hub_fill_host(&lh);
      ok = pi_start_hub(w->pi, &lh, w->cwd, w->session_path, on_record, w, &hub_err);
      if (!ok && local_hub_is_external_only()) {
        /* 跨重启保留的外部本机服务可能中途退出：清理状态并回退到本机直连 pi */
        log_warn("piGui: 连接已保留的本机服务失败（%s），回退本机直连 pi\n",
                 hub_err == NULL ? "?" : hub_err);
        TKMEM_FREE(hub_err);
        hub_err = NULL;
        local_hub_mark_offline();
        {
          char* extra = NULL;
          if (w->session_path != NULL && w->session_path[0] != '\0') {
            extra = xstrdupf("--session \"%s\"", w->session_path);
          }
          ok = pi_start(w->pi, w->cwd, extra, on_record, w, err);
          TKMEM_FREE(extra);
        }
      } else {
        if (err != NULL) *err = hub_err;
        else TKMEM_FREE(hub_err);
      }
    } else {
      char* extra = NULL;
      if (w->session_path != NULL && w->session_path[0] != '\0') {
        extra = xstrdupf("--session \"%s\"", w->session_path);
      }
      ok = pi_start(w->pi, w->cwd, extra, on_record, w, err);
      TKMEM_FREE(extra);
    }
  }
  if (ok) {
    TKMEM_FREE(a.cwd);
    a.cwd = w->cwd == NULL ? NULL : xstrdup(w->cwd);
  }
  return ok;
}

/* 当本机服务刚启动（或启动探测发现跨重启保留的本机服务在线）时，把当前空闲的本地直连会话
 * 平滑切到本机 Hub 订阅，确保桌面端与手机/WASM 端共享同一个 pi 进程、实时同步。 */
static void local_hub_adopt_idle_workers(void) {
  int32_t i;
  if (!local_hub_is_running()) return;
  for (i = 0; i < s_wk_n; i++) {
    worker_t* w = s_wk + i;
    if (w->pi == NULL || w->host_id != NULL) continue;
    if (w->streaming || pi_is_hub(w->pi)) continue;
    if (!w->fg) {
      worker_close(w);
      continue;
    }
    if (a.streaming || w->cwd == NULL || w->session_path == NULL || w->session_path[0] == '\0') {
      continue;
    }
    {
      char* err = NULL;
      pi_stop(w->pi);
      pi_destroy(w->pi);
      w->pi = pi_create();
      a.pi = w->pi;
      if (worker_launch(w, &err)) {
        app_logf("步骤：已将当前本机会话切换至本机 Hub 订阅（多端实时同步）");
        cmd_get_state();
        cmd_get_messages();
      } else {
        log_warn("piGui: 切换本机会话至 Hub 失败：%s\n", err == NULL ? "?" : err);
      }
      TKMEM_FREE(err);
    }
  }
}

/* 后台会话的显示名：优先用侧栏目录里的标题，没有就用会话文件名 */
static const char* bg_session_label(worker_t* w) {
  session_info_t* got = NULL;
  static char buf[160];
  if (w == NULL) return "?";
  if (catalog_find_session_host(w->session_path, w->host_id, &got) && got != NULL &&
      got->title != NULL &&
      got->title[0] != '\0') {
    one_line(buf, sizeof(buf), got->title);
    return buf;
  }
  if (w->session_path == NULL) return TR("New session");
  tk_strncpy(buf, dir_basename(w->session_path), sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';
  return buf;
}

/* 后台进程的记录：只更新它自己的运行状态，界面（转录是前台的）一概不动 */
static void on_record_bg(worker_t* w, cJSON* rec) {
  const char* type = jstr(rec, "type");
  bool_t dirty = FALSE;
  bool_t was_streaming = w->streaming;
  if (type == NULL) return;
  log_debug("piGui: 后台记录 %s 会话=%s\n", type,
            w->session_path == NULL ? "?" : dir_basename(w->session_path));
  /* 排队消息属于具体进程：后台会话收到队列变化/回执时也要维护这份状态，
     但界面上的排队条只在它重新回到前台时才显示（见 queue_bar_update）。 */
  if (tk_str_eq(type, "queue_update")) {
    cJSON* steering = JGET(rec, "steering");
    cJSON* follow = JGET(rec, "followUp");
    w->queue_count = (cJSON_IsArray(steering) ? cJSON_GetArraySize(steering) : 0) +
                     (cJSON_IsArray(follow) ? cJSON_GetArraySize(follow) : 0);
    if (w->pi == s_q_owner) queue_undo_on_queue_update(rec);
    return;
  }
  if (tk_str_eq(type, "extension_ui_request")) {
    cJSON* t = cJSON_GetObjectItemCaseSensitive(rec, "title");
    char buf[320];
    tk_snprintf(buf, sizeof(buf), TR("(background session %s) %s"), w->session_path == NULL ? "?" : dir_basename(w->session_path),
                (t != NULL && cJSON_IsString(t)) ? t->valuestring : TR("Extension request"));
    if (t != NULL) cJSON_DeleteItemFromObjectCaseSensitive(rec, "title");
    cJSON_AddStringToObject(rec, "title", buf);
    show_ext_ui(w->pi, rec);
    return;
  }
  if (tk_str_eq(type, "agent_start")) {
    if (w->pi == s_q_owner && s_q_armed && !s_q_clear_pending) queue_undo_clear();
    w->streaming = TRUE;
    if (w->host_id != NULL && w->host_id[0] != '\0') remote_catalog_refresh_soon();
  } else if (tk_str_eq(type, "agent_settled")) {
    if (w->pi == s_q_owner && s_q_armed && !s_q_clear_pending) queue_undo_clear();
    if (w->host_id != NULL && w->host_id[0] != '\0') remote_catalog_refresh_soon();
    if (w->streaming) {
      char tip[300];
      tk_snprintf(tip, sizeof(tip), TR("Background session finished: %s"), bg_session_label(w));
      /* 不用 dialog_toast：后台完成很频繁，弹窗会触发整套窗口动画/离屏快照，
         前台正在长流式输出时可能把主线程拖进昂贵的整窗重绘；用状态栏闪一下。 */
      state_flash(tip);
    }
    w->streaming = FALSE;
  } else if (tk_str_eq(type, "__process_exit")) {
    if (w->pi == s_q_owner &&
        (s_q_armed || s_q_sent_pending || s_q_clear_pending || s_q_promote_pending ||
         s_q_interrupt_pending))
      queue_undo_clear();
    if (w->streaming) {
      char tip[300];
      tk_snprintf(tip, sizeof(tip), TR("Background session process exited: %s"), bg_session_label(w));
      state_flash(tip);
    }
    w->streaming = FALSE;
    dirty = TRUE; /* 退出了状态点要从“已打开”变回“未打开” */
    q_cancel_for_pi(w->pi);
    log_debug("piGui: 后台 pi 退出 会话=%s\n", w->session_path == NULL ? "?" : w->session_path);
  } else if (tk_str_eq(type, "response")) {
    const char* command = jstr(rec, "command");
    if (command != NULL && tk_str_eq(command, "get_state")) {
      cJSON* data = JGET(rec, "data");
      if (data != NULL) {
        const char* file = jstr(data, "sessionFile");
        if (file != NULL && w->session_path == NULL) {
          w->session_path = xstrdup(file);
          dirty = TRUE;
        }
        if (file != NULL && w->host_id != NULL && w->host_id[0] != '\0')
          remote_catalog_refresh_soon();
        /* 新建的会话文件刚出生时磁盘上还没有，侧栏就看不到这一行（也就点不回去）；
           这里反复检查，函数自己限流（3 秒最多一次全量重扫） */
        catalog_ensure_session(w->session_path);
        w->streaming = jbool(data, "isStreaming");
      }
    } else if (command != NULL && w->pi == s_q_owner) {
      if (tk_str_eq(command, "abort")) {
        if (s_q_interrupt_pending) queue_undo_finish_interrupt();
      } else if (tk_str_eq(command, "prompt") || tk_str_eq(command, "follow_up") ||
                 tk_str_eq(command, "steer")) {
        cJSON* data = JGET(rec, "data");
        queue_undo_on_disposition(data == NULL ? NULL : jstr(data, "disposition"));
      } else if (tk_str_eq(command, "clear_queue")) {
        if (s_q_promote_pending) queue_undo_finish_promote();
        else if (s_q_clear_pending) queue_undo_restore_then_clear();
        else queue_undo_clear();
      }
    }
  }
  /* 流式过程中每条 message_update 都会走到这里：只有状态/会话真变了才重建侧栏，
     否则后台一说话侧栏就每 30ms 重建一次，正好在点击时把行销毁 → 点击丢失 */
  if (w->streaming != was_streaming) dirty = TRUE;
  if (dirty) a.sidebar_dirty = TRUE;
}

/* 后台进程也要读管道，不然它的输出堆在管道里、事件全卡住 */
static void pump_bg_processes(void) {
  int32_t i;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].fg || s_wk[i].pi == NULL) continue;
    pi_pump(s_wk[i].pi, 60);
  }
}

/* 前台降后台（不打断它）。降之前把界面上的会话文件/运行状态记到它身上，
   否则之后再点这个会话认不出是这个进程，会再起一个绑同一份会话文件的进程 */
static void worker_demote(void) {
  worker_t* w = fg_worker();
  if (w == NULL) return;
  worker_fg_sync();
  w->fg = FALSE;
}

/* 某个后台进程升前台：界面换成显示它，转录按它的历史重建 */
static void worker_promote(worker_t* w) {
  worker_t* old = fg_worker();
  if (w == NULL || w->pi == NULL || !pi_is_alive(w->pi) || old == w) return;
  worker_fg_sync(); /* 降之前把旧前台的会话/运行状态记到它自己身上 */
  if (old != NULL) old->fg = FALSE;
  w->fg = TRUE;
  a.pi = w->pi;
  TKMEM_FREE(a.cwd);
  a.cwd = w->cwd == NULL ? NULL : xstrdup(w->cwd);
  TKMEM_FREE(a.session_path);
  a.session_path = w->session_path == NULL ? NULL : xstrdup(w->session_path);
  TKMEM_FREE(a.session_host);
  a.session_host = w->host_id == NULL ? NULL : xstrdup(w->host_id);
  a.streaming = w->streaming;
  a.queue_count = w->queue_count;
  a.hint_new_session = FALSE; /* 切到一个已有的会话，不该带“新会话”提示 */
  /* 头部会话名跟着接回的目标走；否则从后台接回时会继续显示上一个会话的标题（
     后续 get_state 的 file_changed 又因为 session_path 已对齐而不会纠正它）。 */
  TKMEM_FREE(a.session_name);
  a.session_name = NULL;
  {
    session_info_t* info = NULL;
    if (catalog_find_session_host(w->session_path, w->host_id, &info) && info != NULL &&
        info->title != NULL && info->title[0] != '\0')
      a.session_name = xstrdup(info->title);
  }
  tr_clear(&(a.tr));
  a.cur_assistant = NULL;
  chat_rebuild(&(a.chat));
  set_state(w->streaming ? TR("· working") : TR("· ready"));
  update_header();
  queue_undo_foreground_changed();
  log_debug("piGui: 切到后台进程 会话=%s 还在跑=%d\n", a.session_path == NULL ? "?" : a.session_path,
            (int)a.streaming);
  cmd_get_messages();
  cmd_get_state();
  cmd_get_models();
  cmd_get_stats();
  cmd_get_commands();
  mark_sidebar_dirty(); /* 别在侧栏行的点击事件里当场重建行 */
}


/* ------------------------------------------------------------ 回复末尾 Fork
 * 每条已完成的 LLM 回复末尾有 Fork 按钮：以该轮用户提问为分叉点，让 pi 新建一个
 * 分叉会话（原会话不动），返回被分叉的那句提问并放进输入框，改完/直接发送就能走
 * 另一条对话方向。RPC 的 fork 只接受“可 fork 的用户消息 entryId”，所以先
 * get_fork_messages 取列表，再按“从末尾数第几个用户消息”对上这一轮。 */
static bool_t s_fork_wait_msgs = FALSE;
static bool_t s_fork_note_pending = FALSE;
static char* s_fork_user_text = NULL;
static char* s_fork_name_pending = NULL;
static int32_t s_fork_users_after = 0;

static bool_t fork_text_eq(const char* a, const char* b) {
  size_t la, lb;
  if (a == NULL || b == NULL) return a == b;
  while (*a == ' ' || *a == '\t' || *a == '\r' || *a == '\n') a++;
  while (*b == ' ' || *b == '\t' || *b == '\r' || *b == '\n') b++;
  la = strlen(a);
  lb = strlen(b);
  while (la > 0 && (a[la - 1] == ' ' || a[la - 1] == '\t' || a[la - 1] == '\r' || a[la - 1] == '\n')) la--;
  while (lb > 0 && (b[lb - 1] == ' ' || b[lb - 1] == '\t' || b[lb - 1] == '\r' || b[lb - 1] == '\n')) lb--;
  return la == lb && (la == 0 || memcmp(a, b, la) == 0);
}

static void on_chat_fork(item_t* assistant_it) {
  int32_t i;
  int32_t idx = -1;
  int32_t ui = -1;
  int32_t users_after = 0;
  item_t* user = NULL;
  if (assistant_it == NULL) return;
  if (s_fork_wait_msgs) return; /* 上一次点 Fork 还在等 pi 回话，别连着发 */
  if (a.pi == NULL || !pi_is_alive(a.pi)) {
    add_system_item(TR("pi is not running; cannot fork"));
    return;
  }
  if (a.streaming) {
    add_system_item(TR("Wait until the current turn finishes before forking"));
    return;
  }
  for (i = 0; i < a.tr.n; i++) {
    if (a.tr.v[i] == assistant_it) {
      idx = i;
      break;
    }
  }
  if (idx < 0) return;
  /* 点在回复 R 末尾的 Fork = 从 R 之后分叉（新会话要保留到 R 为止）。
   * pi 的 fork 只能“在某条用户消息之前”分叉，所以取 R 之后的那条用户消息 U：
   * fork before U 正好留下到 R 为止的历史。R 已经是最后一条回复（后面没有用户消息）时
   * 用 clone（复制当前活动分支）。 */
  for (i = idx + 1; i < a.tr.n; i++) {
    if (a.tr.v[i] != NULL && a.tr.v[i]->type == IT_USER) {
      ui = i;
      user = a.tr.v[i];
      break;
    }
  }
  if (user == NULL) {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd == NULL) return;
    cJSON_AddStringToObject(cmd, "type", "clone");
    log_debug("piGui: 请求分叉（最后一条回复 → clone）\n");
    pi_send(a.pi, cmd, "clone");
    return;
  }
  for (i = ui + 1; i < a.tr.n; i++) {
    if (a.tr.v[i] != NULL && a.tr.v[i]->type == IT_USER) users_after++;
  }
  TKMEM_FREE(s_fork_user_text);
  s_fork_user_text = xstrdup(sb_str(&user->text));
  s_fork_users_after = users_after;
  s_fork_wait_msgs = TRUE;
  log_debug("piGui: 请求分叉（下一条用户消息之后还有 %d 条用户消息）\n", (int)users_after);
  pi_send_simple(a.pi, "get_fork_messages");
}

static void fork_handle_messages(cJSON* data) {
  cJSON* msgs = data == NULL ? NULL : JGET(data, "messages");
  int32_t n = cJSON_IsArray(msgs) ? cJSON_GetArraySize(msgs) : 0;
  int32_t want = n - 1 - s_fork_users_after;
  int32_t chosen = -1;
  int32_t i;
  const char* entry_id = NULL;
  if (!s_fork_wait_msgs) return;
  s_fork_wait_msgs = FALSE;
  if (n <= 0) {
    add_system_item(TR("Cannot fork here"));
    return;
  }
  if (want >= 0 && want < n) {
    cJSON* m = cJSON_GetArrayItem(msgs, want);
    if (fork_text_eq(jstr(m, "text"), s_fork_user_text)) chosen = want;
  }
  if (chosen < 0) {
    /* 文本对不上（换行/附件拼法不同）：从预期位置往两边找同样的文字 */
    int32_t from = (want >= 0 && want < n) ? want : n - 1;
    for (i = from; i >= 0; i--) {
      cJSON* m = cJSON_GetArrayItem(msgs, i);
      if (fork_text_eq(jstr(m, "text"), s_fork_user_text)) {
        chosen = i;
        break;
      }
    }
    for (i = from + 1; chosen < 0 && i < n; i++) {
      cJSON* m = cJSON_GetArrayItem(msgs, i);
      if (fork_text_eq(jstr(m, "text"), s_fork_user_text)) {
        chosen = i;
        break;
      }
    }
  }
  if (chosen < 0 && want >= 0 && want < n) chosen = want; /* 至少按位置兜底 */
  if (chosen < 0) {
    add_system_item(TR("Cannot fork here"));
    return;
  }
  entry_id = jstr(cJSON_GetArrayItem(msgs, chosen), "entryId");
  if (entry_id == NULL || *entry_id == '\0') {
    add_system_item(TR("Cannot fork here"));
    return;
  }
  {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd == NULL) return;
    cJSON_AddStringToObject(cmd, "type", "fork");
    cJSON_AddStringToObject(cmd, "entryId", entry_id);
    pi_send(a.pi, cmd, "fork");
  }
}

static void fork_handle_response(cJSON* data) {
  bool_t cancelled = data != NULL && jbool(data, "cancelled");
  const char* text = data == NULL ? NULL : jstr(data, "text");
  if (cancelled) {
    add_system_item(TR("Fork cancelled by an extension"));
    return;
  }
  /* 分叉出来的新会话命名成 fork_<原会话名>（原会话名优先取显示名/本地标题） */
  {
    const char* base = a.session_name;
    session_info_t* s = NULL;
    if ((base == NULL || *base == '\0') && a.session_path != NULL &&
        catalog_find_session_host(a.session_path, a.session_host, &s) && s != NULL)
      base = s->title;
    if (base == NULL || *base == '\0') base = "session";
    {
      char* fname = xstrdupf("fork_%s", base);
      if (fname != NULL) {
        cJSON* cmd = cJSON_CreateObject();
        if (cmd != NULL) {
          cJSON_AddStringToObject(cmd, "type", "set_session_name");
          cJSON_AddStringToObject(cmd, "name", fname);
          pi_send(a.pi, cmd, "rename");
        }
        TKMEM_FREE(a.session_name);
        a.session_name = xstrdup(fname);
        TKMEM_FREE(s_fork_name_pending);
        s_fork_name_pending = xstrdup(fname);
        update_header();
        TKMEM_FREE(fname);
      }
    }
  }
  /* pi 已经把活动会话切成新的分叉文件了：旧转录先清掉，再重新拉历史和状态 */
  queue_undo_clear();
  a.hint_new_session = FALSE;
  TKMEM_FREE(a.session_path);
  a.session_path = NULL;
  tr_clear(&(a.tr));
  a.cur_assistant = NULL;
  chat_rebuild(&(a.chat));
  (void)text; /* RPC fork 返回的是“被分叉那条用户消息”的文本；这里是从回复之后分叉，不往输入框塞 */
  if (a.input != NULL) widget_set_focused(a.input, TRUE);
  s_fork_note_pending = TRUE;
  cmd_get_messages();
  cmd_get_state();
  cmd_get_models();
  cmd_get_stats();
  cmd_get_commands();
  a.sidebar_dirty = TRUE;
}

static void on_record(void* ctx, cJSON* rec) {
  worker_t* w = (worker_t*)ctx;
  const char* type = jstr(rec, "type");
  if (type == NULL) return;
  /* 后台进程的记录：不碰界面，只更新它自己的状态 */
  if (w != NULL && !w->fg) {
    on_record_bg(w, rec);
    return;
  }
  log_debug("piGui: +%lldms 记录 %s %s\n", (long long)(now_ms() - s_app_started_ms), type,
            (type != NULL && tk_str_eq(type, "extension_ui_request"))
                ? (jstr(rec, "method") == NULL ? "?" : jstr(rec, "method"))
                : "");

  if (tk_str_eq(type, "response")) {
    const char* command = jstr(rec, "command");

    bool_t ok = jbool(rec, "success");
    cJSON* data = JGET(rec, "data");
    if (!ok) {
      const char* err = jstr(rec, "error");
      if (command != NULL && tk_str_eq(command, "clear_queue") && s_q_promote_pending) {
        queue_undo_finish_promote(); /* 清队列失败也照样中断当前任务并重发 */
      }
      if (command != NULL && tk_str_eq(command, "abort") && s_q_interrupt_pending) {
        queue_undo_finish_interrupt();
      }
      if (command != NULL && tk_str_eq(command, "get_entries")) {
        /* 老版本 pi / 远程旧 agent 不认识 get_entries：静默退回 get_messages */
        cmd_get_messages_legacy();
        return;
      }
      if (err != NULL) add_system_item(err);
      if (command != NULL) {
        if (tk_str_eq(command, "set_model")) {
          cmd_get_state();
        } else if (tk_str_eq(command, "switch_session") || tk_str_eq(command, "new_session")) {
          /* 切换失败时 open_session 已经乐观地改过当前会话；必须按 pi 的真实状态拉回来，
             否则界面以为自己已经在这个会话上，再点同一行会被“本来就在看”直接忽略 */
          if (err == NULL) add_system_item(TR("Failed to start the session process"));
          cmd_get_state();
          cmd_get_messages();
        }
      }
      return;
    }
    if (command == NULL) return;

    if (tk_str_eq(command, "get_state")) {
      cJSON* model = JGET(data, "model");

      const char* level = jstr(data, "thinkingLevel");
      const char* file = jstr(data, "sessionFile");
      const char* name = jstr(data, "sessionName");
      bool_t streaming = jbool(data, "isStreaming");
      if (model != NULL) apply_model(model);
      if (level != NULL) {
        TKMEM_FREE(a.thinking_level);
        a.thinking_level = xstrdup(level);
        update_thinking_button();
      }
      {
        bool_t file_changed =
            (file != NULL && (a.session_path == NULL || !path_same(a.session_path, file))) ? TRUE : FALSE;
        if (file != NULL) {
          TKMEM_FREE(a.session_path);
          a.session_path = xstrdup(file);
          if (a.session_host != NULL && a.session_host[0] != '\0')
            remote_catalog_refresh_soon();
          catalog_ensure_session(a.session_path);
          if (s_fork_name_pending != NULL) {
            session_info_t* fs = NULL;
            if (catalog_find_session_host(a.session_path, a.session_host, &fs) && fs != NULL) {
              TKMEM_FREE(fs->title);
              fs->title = xstrdup(s_fork_name_pending);
            }
            TKMEM_FREE(s_fork_name_pending);
            a.sidebar_dirty = TRUE;
          }
        }
        if (name != NULL) {
          TKMEM_FREE(a.session_name);
          a.session_name = xstrdup(name);
        } else if (file_changed) {
          /* pi 没给 sessionName（普通旧会话）：按真实会话文件重新对齐标题，
             避免切换失败回滚后头部还显示着刚才那个没切过去的会话名 */
          session_info_t* fs = NULL;
          TKMEM_FREE(a.session_name);
          a.session_name = NULL;
          if (catalog_find_session_host(a.session_path, a.session_host, &fs) && fs != NULL &&
              fs->title != NULL && fs->title[0] != '\0')
            a.session_name = xstrdup(fs->title);
        }
      }
      a.streaming = streaming;
      if (!streaming) {
        int32_t si;
        a.run_started_ms = 0;
        for (si = a.tr.n - 1; si >= 0; si--) {
          item_t* it = a.tr.v[si];
          if (it == NULL) continue;
          if (it->type == IT_USER) break;
          if (it->type != IT_THINKING && it->type != IT_TOOL && it->type != IT_ASSISTANT) continue;
          if (it->streaming || (!it->settled && it->status == ST_RUNNING) ||
              it->status == ST_RUNNING) {
            it->streaming = FALSE;
            it->settled = TRUE;
            if (it->status == ST_RUNNING) it->status = ST_DONE;
            if (it->end_ms == 0 && it->start_ms > 0) it->end_ms = now_ms();
            it->dirty = TRUE;
          }
        }
        a.tr.pending = 0;
        chat_tick_live(&(a.chat), FALSE, 0, 0);
        mark_chat_dirty();
      } else {
        if (a.run_started_ms <= 0) a.run_started_ms = now_ms();
        chat_tick_live(&(a.chat), TRUE, a.run_started_ms, 0);
      }
      worker_fg_sync();
      a.state_ready = TRUE;
      set_state(streaming ? TR("· working") : TR("· ready"));
      update_header();
    } else if (tk_str_eq(command, "get_available_models")) {
      cJSON* models = JGET(data, "models");
      cJSON* m = NULL;
      models_free();
      if (cJSON_IsArray(models)) {
        cJSON_ArrayForEach(m, models) {
          if (a.n_models >= MAX_MODELS) break;
          {
            const char* provider = jstr(m, "provider");
            const char* id = jstr(m, "id");
            model_entry_t* e = &(a.models[a.n_models++]);
            e->provider = xstrdup(provider == NULL ? "?" : provider);
            e->id = xstrdup(id == NULL ? "?" : id);
            e->label = xstrdupf("%s/%s", e->provider, e->id);
            e->reasoning = jbool(m, "reasoning");
          }
        }
      }
      update_model_button();
      if (a.n_models == 0) prompt_no_models_dialog();
      cmd_get_state();
    } else if (tk_str_eq(command, "get_available_thinking_levels")) {
      cJSON* levels = JGET(data, "levels");
      cJSON* v = NULL;
      levels_free();
      if (cJSON_IsArray(levels)) {
        cJSON_ArrayForEach(v, levels) {
          if (a.n_levels >= MAX_LEVELS) break;
          if (cJSON_IsString(v)) a.levels[a.n_levels++] = xstrdup(v->valuestring);
        }
      }
      update_thinking_button();
    } else if (tk_str_eq(command, "get_session_stats")) {
      cJSON* ctx = JGET(data, "contextUsage");
      cJSON* tokens = JGET(data, "tokens");
      sb_t s, stot;
      sb_init(&s);
      sb_init(&stot);
      if (cJSON_IsObject(ctx)) {
        cJSON* v_tok = cJSON_GetObjectItemCaseSensitive(ctx, "tokens");
        cJSON* v_pct = cJSON_GetObjectItemCaseSensitive(ctx, "percent");
        double win = jnum(ctx, "contextWindow", 0);
        if (win > 0) {
          if (cJSON_IsNumber(v_tok)) {
            double used = v_tok->valuedouble;
            double pct = cJSON_IsNumber(v_pct) ? v_pct->valuedouble : (used * 100.0 / win);
            sb_appendf(&s, TR("context %.0f%% (%.0fk/%.0fk)"), pct, used / 1000.0, win / 1000.0);
          } else {
            /* 压缩刚结束或尚未收到带 usage 的 assistant 回复时 pi 返回 tokens=null，不伪造 0% */
            sb_appendf(&s, "context \xe2\x80\x94 (%.0fk)", win / 1000.0);
          }
        }
      }
      if (cJSON_IsObject(tokens)) {
        double total = jnum(tokens, "total", 0);
        sb_appendf(&stot, TR("total %.0fk"), total / 1000.0);
      }
      TKMEM_FREE(a.usage_text);
      a.usage_text = xstrdup(sb_str(&s));
      TKMEM_FREE(a.usage_total_text);
      a.usage_total_text = xstrdup(sb_str(&stot));
      sb_free(&s);
      sb_free(&stot);
      update_header();
    } else if (tk_str_eq(command, "get_commands")) {
      cJSON* cmds = JGET(data, "commands");
      a.n_commands = cJSON_IsArray(cmds) ? cJSON_GetArraySize(cmds) : 0;
      update_header();
    } else if (tk_str_eq(command, "get_entries")) {
      cJSON* entries = data == NULL ? NULL : JGET(data, "entries");
      cJSON* msgs = NULL;
      if (cJSON_IsArray(entries)) {
        msgs = messages_from_entries(entries, data == NULL ? NULL : jstr(data, "leafId"));
      }
      if (msgs != NULL) {
        log_debug("piGui: get_entries 还原完整历史 %d 条\n", cJSON_GetArraySize(msgs));
        load_messages(msgs);
        cJSON_Delete(msgs);
        if (s_fork_note_pending) {
          s_fork_note_pending = FALSE;
          add_system_item(TR("Forked into a new session."));
        }
      } else {
        cmd_get_messages_legacy();
      }
    } else if (tk_str_eq(command, "get_messages")) {
      load_messages(JGET(data, "messages"));
      if (s_fork_note_pending) {
        s_fork_note_pending = FALSE;
        add_system_item(TR("Forked into a new session."));
      }
    } else if (tk_str_eq(command, "get_fork_messages")) {
      fork_handle_messages(data);
    } else if (tk_str_eq(command, "fork") || tk_str_eq(command, "clone")) {
      fork_handle_response(data);
    } else if (tk_str_eq(command, "clear_queue")) {
      if (s_q_promote_pending) queue_undo_finish_promote();
      else if (s_q_clear_pending) queue_undo_restore_then_clear();
      else queue_undo_clear();
    } else if (tk_str_eq(command, "switch_session") || tk_str_eq(command, "new_session")) {
      queue_undo_clear();
      if (data != NULL && jbool(data, "cancelled")) add_system_item(TR("Session switch cancelled by an extension"));
      cmd_get_messages();
      cmd_get_state();
      cmd_get_models();
      cmd_get_stats();
      cmd_get_commands();
    } else if (tk_str_eq(command, "set_model")) {
      cJSON* m = data == NULL ? NULL : JGET(data, "model");
      if (m != NULL) {
        apply_model(m);
      } else if (data != NULL && (jstr(data, "id") != NULL || jstr(data, "provider") != NULL)) {
        apply_model(data);
      }
      cmd_get_state();
      cmd_get_thinking_levels();
    } else if (tk_str_eq(command, "prompt") || tk_str_eq(command, "follow_up")) {
      /* 消息正文由事件流负责显示。disposition 是 pi 自己说的：started=已经开跑，
         queued=确实在跑、排着队，handled=被扩展命令/输入处理器直接吃掉了（不起新轮）。
         只在 pi 说 queued 时提醒一句（这句文案是真的“当前这轮结束后自动开始”，不是本地猜的）。 */
      const char* disp = data == NULL ? NULL : jstr(data, "disposition");
      bool_t was_steer = s_q_steer;
      if (a.session_host != NULL && a.session_host[0] != '\0') remote_catalog_refresh_soon();
      queue_undo_on_disposition(disp);
      if (disp != NULL && tk_str_eq(disp, "queued")) {
        add_system_item(was_steer ? TR("Steering: starts before the next model call")
                                  : TR("Queued: starts after the current turn"));
      } else if (disp != NULL && tk_str_eq(disp, "handled")) {
        /* 扩展命令（如 /pick）当场处理完，不会来 agent_start/agent_settled：
           把发送时亮起的“等回复”行收掉，否则会一直转下去 */
        a.streaming = FALSE;
        a.run_started_ms = 0;
        chat_tick_live(&(a.chat), FALSE, 0, 0);
        worker_fg_sync();
        set_state(TR("· ready"));
      }
    } else if (tk_str_eq(command, "abort")) {
      a.streaming = FALSE;
      a.run_started_ms = 0;
      chat_tick_live(&(a.chat), FALSE, 0, 0);
      worker_fg_sync();
      set_state(TR("· ready"));
      if (s_q_interrupt_pending && s_q_owner == a.pi) queue_undo_finish_interrupt();
    }
    return;
  }

  if (tk_str_eq(type, "extension_ui_request")) {
    show_ext_ui(a.pi, rec);
    return;
  }

  if (tk_str_eq(type, "__hub_resync")) {
    log_info("piGui: 收到 __hub_resync，重新拉取会话状态与历史\n");
    cmd_get_state();
    cmd_get_messages();
    return;
  }

  if (tk_str_eq(type, "__approval_request")) {
    const char* aid = jstr(rec, "approvalId");
    const char* rp = jstr(rec, "requestedPath");
    const char* aop = jstr(rec, "op");
    remote_approval_prompt(aid == NULL ? "" : aid, rp == NULL ? "" : rp,
                           aop == NULL ? "rt_read" : aop);
    return;
  }

  if (tk_str_eq(type, "__process_exit")) {
    char buf[1024];
    const char* err_detail = jstr(rec, "stderr");
    if (s_q_armed && !s_q_clear_pending) queue_undo_clear();
    if (err_detail != NULL && err_detail[0] != '\0') {
      tk_snprintf(buf, sizeof(buf), "%s: %s",
                  TR("pi exited"), err_detail);
    } else {
      tk_snprintf(buf, sizeof(buf), TR("pi exited (code %d)"), (int)jnum(rec, "exitCode", 0));
    }
    add_system_item(buf);
    q_cancel_for_pi(a.pi);
    a.streaming = FALSE;
    a.run_started_ms = 0;
    chat_tick_live(&(a.chat), FALSE, 0, 0);
    worker_fg_sync();
    set_state(TR("· disconnected"));
    return;
  }

  /* 会话事件 */
  if (tk_str_eq(type, "agent_start")) {
    /* 新一轮开始：之前排队的那条要么已开始执行、要么已经不在队列里，撤回机会作废 */
    if (a.session_host != NULL && a.session_host[0] != '\0') remote_catalog_refresh_soon();
    queue_undo_clear();
    a.streaming = TRUE;
    worker_fg_sync();
    if (a.run_started_ms <= 0) a.run_started_ms = now_ms();
    set_state(TR("· working"));
    chat_tick_live(&(a.chat), TRUE, a.run_started_ms, 0);
  } else if (tk_str_eq(type, "agent_settled")) {
    int32_t si;
    if (a.session_host != NULL && a.session_host[0] != '\0') remote_catalog_refresh_soon();
    if (s_q_armed && !s_q_clear_pending) queue_undo_clear();
    a.streaming = FALSE;
    a.run_started_ms = 0;
    worker_fg_sync();
    if (a.cur_assistant != NULL) {
      a.cur_assistant->streaming = FALSE;
      a.cur_assistant->settled = TRUE;
      a.cur_assistant->status = ST_DONE;
      a.cur_assistant->dirty = TRUE;
      a.cur_assistant = NULL;
    }
    /* 把本轮所有未收尾的思考/工具/助手项全部置为完成，防止前面某一步漏了 end 事件导致
       proc_live 永远为 TRUE、过程组无法自动折叠。 */
    for (si = a.tr.n - 1; si >= 0; si--) {
      item_t* it = a.tr.v[si];
      if (it == NULL) continue;
      if (it->type == IT_USER) break;
      if (it->type != IT_THINKING && it->type != IT_TOOL && it->type != IT_ASSISTANT) continue;
      if (it->streaming || !it->settled || it->status == ST_RUNNING) {
        it->streaming = FALSE;
        it->settled = TRUE;
        if (it->status == ST_RUNNING) it->status = ST_DONE;
        if (it->end_ms == 0 && it->start_ms > 0) it->end_ms = now_ms();
        it->dirty = TRUE;
      }
    }
    a.tr.pending = 0;
    chat_tick_live(&(a.chat), FALSE, 0, 0);
    mark_chat_dirty();
    set_state(jbool(rec, "aborted") ? TR("· stopped") : TR("· ready"));
    cmd_get_stats();
  } else if (tk_str_eq(type, "message_start")) {
    if (a.session_host != NULL && a.session_host[0] != '\0') remote_catalog_refresh_soon();
    {
      char* raw = cJSON_PrintUnformatted(rec);
      log_debug("piGui: message_start 原始 %.400s\n", NZ(raw));
      TKMEM_FREE(raw);
    }
    on_message_start(rec);
  } else if (tk_str_eq(type, "message_update")) {
    on_message_update(rec);
  } else if (tk_str_eq(type, "message_end")) {
    on_message_end(rec);
  } else if (tk_str_eq(type, "tool_execution_start")) {
    const char* id = jstr(rec, "toolCallId");
    const char* name = jstr(rec, "toolName");
    item_t* tool = ensure_tool_item(id, name);
    if (tool != NULL) on_tool_start(tool, name, JGET(rec, "args"), now_ms());
  } else if (tk_str_eq(type, "tool_execution_update")) {
    cJSON* partial = JGET(rec, "partialResult");
    item_t* tool = tr_find(&(a.tr), jstr(rec, "toolCallId"));
    if (tool != NULL && partial != NULL) {
      sb_t txt;
      sb_init(&txt);
      content_to_text(JGET(partial, "content"), &txt);
      if (txt.len > 0) sb_set(&(tool->result), sb_str(&txt));
      sb_free(&txt);
      tool->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "tool_execution_end")) {
    item_t* tool = tr_find(&(a.tr), jstr(rec, "toolCallId"));
    if (tool != NULL)
      on_tool_end(tool, JGET(rec, "result"), jbool(rec, "isError"), jnum(rec, "durationMs", 0));
  } else if (tk_str_eq(type, "queue_update")) {
    cJSON* steering = JGET(rec, "steering");
    cJSON* follow = JGET(rec, "followUp");
    a.queue_count = (cJSON_IsArray(steering) ? cJSON_GetArraySize(steering) : 0) +
                    (cJSON_IsArray(follow) ? cJSON_GetArraySize(follow) : 0);
    queue_undo_on_queue_update(rec);
    update_header();
  } else if (tk_str_eq(type, "compaction_start")) {
    add_system_item(TR("Compacting context…"));
  } else if (tk_str_eq(type, "compaction_end")) {
    cJSON* result = JGET(rec, "result");
    char buf[160];
    if (jbool(rec, "aborted")) {
      tk_snprintf(buf, sizeof(buf), "%s", TR("Compaction cancelled"));
    } else if (result != NULL) {
      tk_snprintf(buf, sizeof(buf), TR("Compacted context: %dk -> about %dk"),
                  (int)(jnum(result, "tokensBefore", 0) / 1000.0),
                  (int)(jnum(result, "estimatedTokensAfter", 0) / 1000.0));
    } else {
      const char* err = jstr(rec, "errorMessage");
      tk_snprintf(buf, sizeof(buf), TR("Compaction failed: %s"), err == NULL ? TR("unknown error") : err);
    }
    add_system_item(buf);
    cmd_get_stats();
  } else if (tk_str_eq(type, "auto_retry_start")) {
    char buf[200];
    tk_snprintf(buf, sizeof(buf), TR("Auto retry %d/%d: %s"), (int)jnum(rec, "attempt", 0),
                (int)jnum(rec, "maxAttempts", 0), jstr(rec, "errorMessage"));
    add_system_item(buf);
  } else if (tk_str_eq(type, "auto_retry_end")) {
    add_system_item(jbool(rec, "success") ? TR("Retry succeeded") : TR("Retry failed"));
  } else if (tk_str_eq(type, "session_info_changed")) {
    const char* name = jstr(rec, "name");
    TKMEM_FREE(a.session_name);
    a.session_name = (name == NULL) ? NULL : xstrdup(name);
    update_header();
  } else if (tk_str_eq(type, "thinking_level_changed")) {
    const char* level = jstr(rec, "level");
    if (level != NULL) {
      TKMEM_FREE(a.thinking_level);
      a.thinking_level = xstrdup(level);
      update_thinking_button();
    }
  } else if (tk_str_eq(type, "extension_error")) {
    char buf[300];
    tk_snprintf(buf, sizeof(buf), TR("Extension error: %s"), jstr(rec, "error"));
    add_system_item(buf);
  } else if (tk_str_eq(type, "turn_end")) {
    cmd_get_stats();
  } else if (tk_str_eq(type, "agent_end")) {
    cmd_get_state();
    cmd_get_stats();
  } else if (tk_str_eq(type, "turn_start") || tk_str_eq(type, "entry_appended")) {
    /* 暂不单独显示 */
  }
}

/* ------------------------------------------------------------ 扩展 UI */

static widget_t* top_dialog(const char* name) {
  return widget_lookup(window_manager(), name, FALSE);
}

static ret_t on_close_dialog(void* ctx, event_t* e) {
  widget_t* btn = WIDGET(e->target);
  widget_t* dlg = widget_get_window(btn);
  (void)ctx;
  if (dlg != NULL) window_close(dlg);
  return RET_OK;
}

static void set_dialog_text(widget_t* dlg, const char* name, const char* text) {
  widget_t* w = widget_lookup(dlg, name, TRUE);
  if (w != NULL) widget_set_text_utf8(w, text == NULL ? "" : text);
}

#define MAX_STATUS 8
typedef struct _status_entry {
  char key[64];
  char text[220];
} status_entry_t;
static status_entry_t s_status[MAX_STATUS];

static void update_side_foot(void) {
  sb_t s;
  int32_t i;

  if (a.lb_side_foot == NULL) return;
  sb_init(&s);
  for (i = 0; i < MAX_STATUS; i++) {
    if (s_status[i].key[0] == '\0') continue;
    if (s.len > 0) sb_append(&s, "  ·  ");
    sb_append(&s, s_status[i].text);
  }
  {
    /* 有会话在跑就一直带上这个提示（扩展的 setStatus 会占脚注，不能把它挤掉）。
       用 busy_count_all() 而不是 bg_running()：前台在跑的也算，否则脚注会说“没人在跑”。 */
    int32_t n_bg = busy_count_all();
    char bg[128] = "";
    if (n_bg > 0) {
      tk_snprintf(bg, sizeof(bg), "  ·  ");
      tk_snprintf(bg + strlen(bg), sizeof(bg) - strlen(bg), TR("%d sessions running"), n_bg);
    }
    if (s.len > 0) {
      sb_append(&s, bg);
      widget_set_text_utf8(a.lb_side_foot, sb_str(&s));
    } else {
      char foot[200];
      tk_snprintf(foot, sizeof(foot), TR("%d projects · %d sessions%s"), (int)a.catalog.n,
                  (int)a.catalog.total, bg);
      widget_set_text_utf8(a.lb_side_foot, foot);
    }
  }
  sb_free(&s);
}

static void status_set(const char* key, const char* text) {
  int32_t i;

  if (key == NULL) key = "ext";
  for (i = 0; i < MAX_STATUS; i++) {
    if (s_status[i].key[0] != '\0' && tk_str_eq(s_status[i].key, key)) {
      if (text == NULL || *text == '\0') {
        s_status[i].key[0] = '\0';
        s_status[i].text[0] = '\0';
      } else {
        tk_strncpy(s_status[i].text, text, sizeof(s_status[i].text) - 1);
      }
      update_side_foot();
      return;
    }
  }
  if (text != NULL && *text != '\0') {
    for (i = 0; i < MAX_STATUS; i++) {
      if (s_status[i].key[0] == '\0') {
        tk_strncpy(s_status[i].key, key, sizeof(s_status[i].key) - 1);
        tk_strncpy(s_status[i].text, text, sizeof(s_status[i].text) - 1);
        break;
      }
    }
  }
  update_side_foot();
}

static void show_ext_ui(pi_t* pi, cJSON* rec) {
  const char* method = jstr(rec, "method");
  const char* id = jstr(rec, "id");
  const char* title = jstr(rec, "title");
  const char* message;

  if (method == NULL) return;

  if (tk_str_eq(method, "notify")) {
    const char* kind = jstr(rec, "notifyType");
    const char* msg = jstr(rec, "message");
    if (msg != NULL) {
      if (kind != NULL && tk_str_eq(kind, "error"))
        add_system_item(msg);
      else if (kind != NULL && tk_str_eq(kind, "warning"))
        add_system_item(msg);
      else
        add_system_item(msg);
    }
    return;
  }
  if (tk_str_eq(method, "setStatus")) {
    const char* key = jstr(rec, "statusKey");
    const char* text = jstr(rec, "statusText");
    status_set(key == NULL ? "ext" : key, text);
    return;
  }
  if (tk_str_eq(method, "set_editor_text") || tk_str_eq(method, "setEditorText")) {
    const char* text = jstr(rec, "text");
    if (a.input != NULL) {
      widget_set_text_utf8(a.input, text == NULL ? "" : text);
      widget_set_focused(a.input, TRUE);
    }
    return;
  }
  if (tk_str_eq(method, "setTitle")) {
    const char* text = jstr(rec, "title");
    if (a.win != NULL && text != NULL) widget_set_text_utf8(a.win, text);
    return;
  }
  if (tk_str_eq(method, "setWidget")) {
    cJSON* lines = JGET(rec, "widgetLines");
    if (cJSON_IsArray(lines)) {
      sb_t s;
      cJSON* line = NULL;
      sb_init(&s);
      cJSON_ArrayForEach(line, lines) {
        if (cJSON_IsString(line)) {
          if (s.len > 0) sb_append_char(&s, '\n');
          sb_append(&s, line->valuestring);
        }
      }
      if (s.len > 0) {
        item_t* it = add_item(IT_SYSTEM, NULL);
        if (it != NULL) {
          sb_set(&(it->text), sb_str(&s));
          it->settled = TRUE;
        }
      }
      sb_free(&s);
    }
    return;
  }

  /* 需要应答的（select/confirm/input/editor）：不弹窗，往聊天区发一张提问卡片。
     选项点 chip；自由输入走底部输入框的回车（见 send_current_text / q_try_answer_text）。 */
  if (id == NULL) return;

  if (tk_str_eq(method, "confirm")) {
    message = jstr(rec, "message");
    q_ask(pi, id, "confirm", title == NULL ? TR("Confirm") : title, message, NULL);
    return;
  }

  if (tk_str_eq(method, "input") || tk_str_eq(method, "editor")) {
    bool_t is_editor = tk_str_eq(method, "editor");
    const char* prefill = jstr(rec, is_editor ? "prefill" : "placeholder");
    q_ask(pi, id, is_editor ? "editor" : "input",
          title == NULL ? TR("Question") : title, prefill, NULL);
    return;
  }

  if (tk_str_eq(method, "select")) {
    cJSON* options = JGET(rec, "options");
    char* json = NULL;
    int32_t n = cJSON_IsArray(options) ? cJSON_GetArraySize(options) : 0;
    if (n > 0) json = cJSON_PrintUnformatted(options);
    if (n == 0 || json == NULL) {
      TKMEM_FREE(json);
      respond_value_to(pi, id, NULL);
      return;
    }
    q_ask(pi, id, "select", title == NULL ? TR("Choose") : title, NULL, json);
    TKMEM_FREE(json);
  }
}

/* ------------------------------------------------------------ 会话与进程 */

static void refresh_sidebar_now(void);

static bool_t start_process_host(const char* dir, const char* host_id) {
  char* err = NULL;
  worker_t* w;
  worker_t* old = fg_worker();
  if (dir == NULL) return FALSE;
  /* 前台正在跑就别杀，转后台继续；闲着才收掉，免得攒一堆进程 */
  if (old != NULL) {
    if (old->streaming || a.streaming)
      worker_demote();
    else
      worker_close(old);
  }
  w = worker_slot(dir, NULL, host_id);
  if (w == NULL) {
    app_logf("步骤：启动 pi 失败：进程位已满（%d 个）", (int)worker_alive_count());
    add_system_item_f(TR("Already %d sessions running; stop one before starting another"), (int)worker_alive_count());
    return FALSE;
  }
  if (worker_launch(w, &err)) {
    install_bar_hide();
    w->fg = TRUE;
    a.pi = w->pi;
    queue_bar_update();
    if (host_id == NULL || host_id[0] == '\0') {
      TKMEM_FREE(a.last_dir);
      a.last_dir = xstrdup(dir);
    }
    TKMEM_FREE(a.session_path);
    a.session_path = NULL;
    TKMEM_FREE(a.session_host);
    a.session_host = (host_id != NULL && host_id[0] != '\0') ? xstrdup(host_id) : NULL;
    tr_clear(&(a.tr));
    a.cur_assistant = NULL;
    a.streaming = FALSE;
    a.queue_count = 0;
    chat_rebuild(&(a.chat));
    add_system_item_f(TR("Started pi in %s"), dir_basename(dir));
    set_state(TR("· starting"));
    update_header();
    composer_take_over();
    cmd_get_state();
    cmd_get_models();
    cmd_get_commands();
    cmd_get_stats();
    cmd_get_messages();
    return TRUE;
  }
  worker_close(w);
  set_state(TR("· start failed"));
  app_logf("步骤：在 %s 启动 pi 失败：%s", dir, err == NULL ? "未知原因" : err);
  add_system_item(err == NULL ? TR("Failed to start pi") : err);
  if (!installer_pi_installed()) {
    install_bar_show(dir);
  }
  TKMEM_FREE(err);
  return FALSE;
}

static bool_t start_process(const char* dir) {
  return start_process_host(dir, NULL);
}

/* 点会话：**绝不打断正在跑的**。
 * 已有该会话的进程 → 切过去看（那边继续跑）；前台进程闲着 → 复用它的进程 switch_session；
 * 前台正忙 → 前台转后台，另起一个进程绑到这个会话文件。 */
static void open_session(session_info_t* s) {
  worker_t* w;
  worker_t* fg;
  session_route_input_t ri;
  session_route_t route;
  if (s == NULL || s->path == NULL) return;
  if (s->damaged) {
    const char* msg = TR("Session file is damaged (missing header) and cannot be opened. You can delete it from the sidebar.");
    log_warn("piGui: 拒绝打开缺头损坏会话 %s\n", s->path);
    state_flash(msg);
    add_system_item(msg);
    return;
  }
  a.side_focus_row = TRUE; /* 人主动切会话才滚到那一行（刷新时别老自动滚，见 refresh_sidebar_now） */
  a.hint_new_session = FALSE; /* 这是打开已有会话，不该带“新会话”提示 */
  log_debug("piGui: 打开会话 path=%s cwd=%s host=%s\n", s->path, s->cwd == NULL ? "?" : s->cwd,
            s->host_id == NULL ? "local" : s->host_id);
  worker_fg_sync();

  w = worker_find_host(s->path, s->host_id);
  fg = fg_worker();
  memset(&ri, 0, sizeof(ri));
  ri.has_target = TRUE;
  ri.target_is_fg = (w != NULL && w->fg) ? TRUE : FALSE;
  ri.target_has_bg_alive = (w != NULL && !w->fg) ? TRUE : FALSE;
  ri.fg_exists = fg != NULL ? TRUE : FALSE;
  ri.fg_alive = (fg != NULL && pi_is_alive(fg->pi)) ? TRUE : FALSE;
  ri.fg_busy = (fg_turn_active() || (fg != NULL && fg->streaming)) ? TRUE : FALSE;
  ri.fg_same_project = (host_same_id(s->host_id, a.session_host) && s->cwd != NULL &&
                        a.cwd != NULL && path_same(a.cwd, s->cwd))
                           ? TRUE
                           : FALSE;
  route = session_route_decide(&ri);
  if (route == SESSION_ROUTE_IGNORE || route == SESSION_ROUTE_NOOP) return;
  if (route == SESSION_ROUTE_PROMOTE) {
    if (w != NULL) worker_promote(w);
    return;
  }

  /* 若当前前台连接经由 Session Hub，不复用旧 Hub 发 switch_session（避免多端共享时串台），
   * 直接按目标 sessionPath 订阅独立的 Hub。 */
  if (route == SESSION_ROUTE_REUSE_SWITCH && fg != NULL && pi_is_hub(fg->pi)) {
    route = SESSION_ROUTE_SPAWN_BOUND;
  }
  if (route == SESSION_ROUTE_REUSE_SWITCH && fg != NULL) {
    /* 前台空闲、同一个项目：复用它的进程（没有东西在跑，不会打断什么） */
    queue_undo_clear(); /* 同一个进程换成另一个会话，旧会话的排队撤回状态不能带过去 */
    cJSON* cmd = cJSON_CreateObject();
    if (cmd == NULL) return;
    char* id = NULL;
    cJSON_AddStringToObject(cmd, "type", "switch_session");
    cJSON_AddStringToObject(cmd, "sessionPath", s->path);
    id = pi_send(a.pi, cmd, "switch");
    if (id == NULL) {
      add_system_item(TR("Failed to start the session process"));
      return;
    }
    TKMEM_FREE(id);
    TKMEM_FREE(a.session_path);
    a.session_path = xstrdup(s->path);
    TKMEM_FREE(a.session_host);
    a.session_host = (s->host_id != NULL && s->host_id[0] != '\0') ? xstrdup(s->host_id) : NULL;
    worker_set_session_here(fg, s->path);
    TKMEM_FREE(a.session_name);
    a.session_name = s->title == NULL ? NULL : xstrdup(s->title);
    update_header();
    set_state(TR("· opening session…"));
    mark_sidebar_dirty();
    return;
  }

  if (route == SESSION_ROUTE_START_SWITCH) {
    /* 本机与远端会话均走 Session Hub：直接按 sessionPath 订阅，确保与其它端共享同一 Hub */
    route = SESSION_ROUTE_SPAWN_BOUND;
  }

  if (route == SESSION_ROUTE_SPAWN_BOUND) {
    /* 前台正在跑（或跨项目）：转后台继续，另起进程绑目标会话 */
    char* err = NULL;
    worker_t* nw;
    log_debug("piGui: 前台还在跑/跨项目 → 转后台（不打断），另起进程绑 %s\n", s->path);
    worker_demote();
    w = worker_find_host(s->path, s->host_id);
    if (w != NULL && pi_is_alive(w->pi)) {
      /* 降下来之后才发现这个会话本来就有一个进程在跑：直接接回它，不再起第二个 */
      worker_promote(w);
      return;
    }
    nw = worker_slot(s->cwd == NULL ? a.cwd : s->cwd, s->path, s->host_id);
    if (nw != NULL && worker_launch(nw, &err)) {
      nw->fg = TRUE;
      a.pi = nw->pi;
      queue_bar_update();
      log_debug("piGui: 新进程已起（会话 %s），前台进程数=%d\n", s->path, (int)worker_alive_count());
      TKMEM_FREE(a.session_path);
      a.session_path = xstrdup(s->path);
      TKMEM_FREE(a.session_host);
      a.session_host = (s->host_id != NULL && s->host_id[0] != '\0') ? xstrdup(s->host_id) : NULL;
      TKMEM_FREE(a.session_name);
      a.session_name = s->title == NULL ? NULL : xstrdup(s->title);
      a.streaming = FALSE;
      a.queue_count = 0;
      tr_clear(&(a.tr));
      a.cur_assistant = NULL;
      chat_rebuild(&(a.chat));
      set_state(TR("· ready"));
      update_header();
      cmd_get_state();
      cmd_get_models();
      cmd_get_commands();
      cmd_get_stats();
      cmd_get_messages();
      mark_sidebar_dirty();
      TKMEM_FREE(err);
      return;
    }
    if (nw == NULL && err == NULL) {
      add_system_item(TR("Too many sessions running at once (max 10): stop one first"));
    } else {
      add_system_item(err == NULL ? TR("Failed to start the session process") : err);
    }
    TKMEM_FREE(err);
    if (nw != NULL) worker_close(nw);
    if (fg != NULL) worker_promote(fg); /* 起不来就把前台还回去 */
    return;
  }

  /* 没有活着的进程：不管是不是同一个项目，都要先起进程再切过去 */
  if (!pi_is_alive(a.pi) || (s->cwd != NULL && (a.cwd == NULL || !path_same(a.cwd, s->cwd)))) {
    const char* dir = (s->cwd != NULL && s->cwd[0] != '\0') ? s->cwd : a.cwd;
    if (dir == NULL || !start_process(dir)) return;
  }
  if (!pi_is_alive(a.pi)) return;
  {
    cJSON* cmd = cJSON_CreateObject();
    char* id = NULL;
    if (cmd == NULL) return;
    cJSON_AddStringToObject(cmd, "type", "switch_session");
    cJSON_AddStringToObject(cmd, "sessionPath", s->path);
    id = pi_send(a.pi, cmd, "switch");
    if (id == NULL) {
      add_system_item(TR("Failed to start the session process"));
      return;
    }
    TKMEM_FREE(id);
  }
  TKMEM_FREE(a.session_path);
  a.session_path = xstrdup(s->path);
  TKMEM_FREE(a.session_host);
  a.session_host = NULL;
  worker_fg_sync();
  TKMEM_FREE(a.session_name);
  a.session_name = s->title == NULL ? NULL : xstrdup(s->title);
  update_header();
  set_state(TR("· opening session…"));
  mark_sidebar_dirty();
}

/* 新建：前台正在跑时不打断它（转后台），另起一个进程开新会话 */
static void new_chat(void) {
  worker_t* fg = fg_worker();
  if (!pi_is_alive(a.pi)) {
    if (a.cwd == NULL) {
      add_system_item(TR("Pick a project folder first"));
      return;
    }
    if (!start_process_host(a.cwd, a.session_host)) return;
    return;
  }
  if ((fg_turn_active() || (fg != NULL && pi_is_hub(fg->pi))) && fg != NULL) {
    char* err = NULL;
    char* saved_cwd = fg->cwd == NULL ? NULL : xstrdup(fg->cwd);
    char* saved_host = fg->host_id == NULL ? NULL : xstrdup(fg->host_id);
    bool_t was_busy = fg_turn_active();
    bool_t close_old_hub = (!was_busy && pi_is_hub(fg->pi)) ? TRUE : FALSE;
    worker_t* nw = NULL;
    /* 保持 fg->fg == TRUE 直到新 worker 分配且启动成功，这样即使 worker_slot 满槽回收后台槽位，
     * 也绝不会把当前 fg 误回收；任何一步失败都不会破坏旧前台会话。 */
    nw = worker_slot(saved_cwd, NULL, saved_host); /* pi 自己新建会话文件 */
    if (nw != NULL && worker_launch(nw, &err)) {
      if (close_old_hub && fg != nw) {
        worker_close(fg);
        fg = NULL;
      } else {
        worker_demote();
      }
      nw->fg = TRUE;
      a.pi = nw->pi;
      queue_bar_update();
      a.streaming = FALSE;
      a.queue_count = 0;
      TKMEM_FREE(a.session_path);
      a.session_path = NULL;
      TKMEM_FREE(a.session_host);
      a.session_host = saved_host;
      saved_host = NULL;
      TKMEM_FREE(a.session_name);
      a.session_name = NULL;
      TKMEM_FREE(a.usage_text);
      a.usage_text = NULL;
      TKMEM_FREE(a.usage_total_text);
      a.usage_total_text = NULL;
      tr_clear(&(a.tr));
      a.cur_assistant = NULL;
      chat_rebuild(&(a.chat));
      set_state(TR("· starting"));
      update_header();
      cmd_get_state();
      cmd_get_models();
      cmd_get_commands();
      cmd_get_stats();
      mark_sidebar_dirty();
      composer_take_over();
      TKMEM_FREE(saved_cwd);
      TKMEM_FREE(err);
      return;
    }
    add_system_item(err == NULL ? TR("Failed to start the session process") : err);
    TKMEM_FREE(saved_cwd);
    TKMEM_FREE(saved_host);
    TKMEM_FREE(err);
    if (nw != NULL) worker_close(nw);
    return;
  }
  queue_undo_clear(); /* 同一进程开新会话：旧会话的排队消息状态不能沿用 */
  if (!pi_send_simple(a.pi, "new_session")) {
    add_system_item(TR("Failed to start the session process"));
    return;
  }
  TKMEM_FREE(a.session_path);
  a.session_path = NULL;
  TKMEM_FREE(a.session_name);
  a.session_name = NULL;
  /* 上面发的是 new_session：pi 那边转录已经清空了，这边不跟着清就会把旧会话的内容
     接着显示在新会话里（看着像“点了没反应”）。 */
  tr_clear(&(a.tr));
  a.cur_assistant = NULL;
  chat_rebuild(&(a.chat));
  worker_fg_sync();
  cmd_get_state();
  update_header();
  composer_take_over();
}

/* 在指定文件夹下新建一个会话（侧栏项目行右边的「+」）。
 * 规则和别处一样：正在跑的那个进程不能被打断。
 * 1) 就是当前项目 → 在当前进程上发 new_session；
 * 2) 这个文件夹已经有活着的进程 → 先升前台，再在它上面 new_session；
 * 3) 还没有 → 起一个不绑会话文件的进程（pi 自己新建会话文件），前台照旧转后台继续跑。 */
static void new_chat_in_folder(const char* dir, const char* host_id) {
  worker_t* w;
  if (dir == NULL) return;
  catalog_add_project_host(&(a.catalog), dir, host_id); /* 手动添加的项目/刚打开的项目都要保证侧栏里有这一组 */
  a.sidebar_dirty = TRUE;
  if (a.cwd != NULL && host_same_id(a.session_host, host_id) && path_same(a.cwd, dir) &&
      pi_is_alive(a.pi)) {
    new_chat();
    return;
  }
  w = worker_for_cwd_host(dir, host_id);
  if (w != NULL) {
    worker_promote(w);
    new_chat();
    return;
  }
  start_process_host(dir, host_id);
}

/* 「打开」：弹一个系统“选文件夹”对话框，选了就在里面起 pi + 开新会话。
 * 左边竖栏只有这一个“开”的按钮（以前还有个「新建」，干的是一样的事，多了反而让人迷）。
 * 以前用 AWTK 的 file_chooser，但本项目没带 folder_chooser 这套界面资源：
 * window_open 失败，file_chooser_choose_folder 却仍然返 RET_OK + 空路径，
 * 于是点按钮什么反应都没（“新建”按下去不会报错也不会弹框）。现在走原生对话框。 */
static void pick_folder_and_open(void) {
  char* dir;
  log_debug("piGui: 弹系统「选文件夹」框（初始=%s）\n", a.last_dir == NULL ? "(无)" : a.last_dir);
  dir = platform_pick_folder(a.last_dir);
  if (dir == NULL) {
    log_debug("piGui: 没选文件夹（用户取消，或系统弹框失败）\n");
    return;
  }
  log_debug("piGui: 选了项目文件夹 %s\n", dir);
  catalog_add_project(&(a.catalog), dir);
  start_process(dir);
  refresh_sidebar_now();
  TKMEM_FREE(dir);
}

