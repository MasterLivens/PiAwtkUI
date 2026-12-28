/* 侧栏渲染、跑马灯、多选工具条与删除撤销条 */
/* ------------------------------------------------------------ 侧栏 */

/* 行上的身份记在控件属性里（会话行 spath、项目行 pdir），点击时现查 catalog。
 * 不能再拿当初挂上去的 ctx（session_info_t* / project_t*）用：catalog_scan 是整表
 * free 再重扫的（sessions.c:371），删会话、停进程、撤销删除、每 3 秒的补扫都会触发它，
 * 之后老指针就是废的 —— 一点就崩（用户实测：删掉某个目录里 29 条之后列表还挂着那些行，
 * 再点其中一条直接崩）。 */
static const char* row_prop_path(widget_t* w, const char* prop) {
  widget_t* p = w;
  while (p != NULL) {
    const char* v = widget_get_prop_str(p, prop, NULL);
    if (v != NULL && *v != '\0') return v;
    p = p->parent;
  }
  return NULL;
}

static session_info_t* ev_session(event_t* e) {
  session_info_t* s = NULL;
  widget_t* w = e == NULL ? NULL : WIDGET(e->target);
  const char* host = row_prop_path(w, "shost");
  catalog_find_session_host(row_prop_path(w, "spath"), host, &s);
  return s;
}
static project_t* ev_project(event_t* e) {
  widget_t* w = e == NULL ? NULL : WIDGET(e->target);
  return catalog_find_project_host(&(a.catalog), row_prop_path(w, "pdir"),
                                   row_prop_path(w, "phost"));
}

static ret_t on_project_row_click(void* ctx, event_t* e) {
  project_t* p = ev_project(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (p == NULL) return RET_OK;
  project_toggle_collapsed(p);
  log_debug("piGui: 点了项目名 %s：折叠=%d\n", p->name, (int)p->collapsed);
  mark_sidebar_dirty(); /* 下一拍再重建，别在行点击事件里销毁正在派发的控件 */
  return RET_OK;
}

/* 项目行右边的「+」：在这个文件夹下新建一个会话。
 * 返回 RET_STOP 很关键：按下/抬起都落在子按钮身上，不挡住的话 list_item
 * 自己还会补发一次 EVT_CLICK，项目会顺手被折叠/展开。 */
static ret_t on_project_row_new(void* ctx, event_t* e) {
  project_t* p = ev_project(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (p == NULL) return RET_OK;
  log_debug("piGui: 项目行「+」：%s 下新建会话\n", p->dir == NULL ? "?" : p->dir);
  new_chat_in_folder(p->dir, p->host_id);
  return RET_STOP;
}

/* ==================== 右键删会话（可多选批量删） ====================
 * 这份 AWTK 里 SDL 的右键不是 pointer 事件，而是 EVT_CONTEXT_MENU
 * （main_loop_sdl.c 里右键抬起时发；widget_on_context_menu_children 会往下找到
 * 最里面那个控件，所以挂在行上的处理函数会收到，行自己返 RET_STOP 就不会再往上冒）。
 * 于是「右键会话行 → 小菜单」不用改 AWTK。
 *
 * 删不是真删：会话文件挪到
 *     %LOCALAPPDATA%\piGui\trash\<年月日-时分秒>\<项目名>\<文件名>
 * （见 sessions_delete_file），确认框里写着去哪儿找回；想真删只有 PIGUI_PURGE=1。
 * 正在跑的会话先停掉它那个 pi 进程再删（确认框里也说清楚）。
 */
#define MAX_SEL 128
#define MAX_ROW_ACT 32 /* 菜单项 + 分区线（远程主机可能较多） */
#define MAX_UNDO 64

/* 上一次删掉的那批（撤销用）：from = 原来在会话目录里的路径，to = 回收里现在的路径。
 * 只存最近一批；重启就忘（回收目录本身还在，手动拷回去也认）。 */
typedef struct _undo_pair {
  char* from;
  char* to;
  char* host; /* NULL/空 = 本机；否则远端主机名 */
} undo_pair_t;
static undo_pair_t s_undo[MAX_UNDO];
static int32_t s_undo_n = 0;

static void undo_clear(void) {
  int32_t i = 0;
  for (i = 0; i < s_undo_n; i++) {
    TKMEM_FREE(s_undo[i].from);
    TKMEM_FREE(s_undo[i].to);
    TKMEM_FREE(s_undo[i].host);
    s_undo[i].from = NULL;
    s_undo[i].to = NULL;
    s_undo[i].host = NULL;
  }
  s_undo_n = 0;
}

static void undo_add_host(const char* from, const char* to, const char* host) {
  if (from == NULL || to == NULL || s_undo_n >= MAX_UNDO) return;
  s_undo[s_undo_n].from = xstrdup(from);
  s_undo[s_undo_n].to = xstrdup(to);
  s_undo[s_undo_n].host = (host != NULL && host[0] != '\0') ? xstrdup(host) : NULL;
  if (s_undo[s_undo_n].from != NULL && s_undo[s_undo_n].to != NULL) s_undo_n++;
}

static bool_t s_sel_mode = FALSE;
static char* s_sel[MAX_SEL]; /* 存路径不存 session_info_t*：catalog 一重扫指针就废了 */
static int32_t s_sel_n = 0;
/* Shift+点 的锚点、键盘↑↓的焦点行：都存路径（重扫后指针会废） */
static char s_sel_anchor[1024] = "";
static char s_focus_path[1024] = "";
/* AWTK 给 pointer 事件不填 ctrl/shift（main_loop_sdl.c 只填坐标和按钮），
   但 key 事件里有（main_loop_sdl2_set_key_event_mod）→ 自己在按键里镜像一份。 */
static bool_t s_mod_ctrl = FALSE;
static bool_t s_mod_shift = FALSE;

static ret_t on_sel_bar_done(void* ctx, event_t* e);
static ret_t on_sel_bar_del(void* ctx, event_t* e);
static ret_t on_sel_bar_stop(void* ctx, event_t* e);
static void ask_delete(char** paths, int32_t n);

/* 菜单每一项带的动作。picker 的 ctx 只装得下一个短 id，所以数据搁这儿，id 就是编号。 */
typedef struct _row_act {
  char id[8]; /* d1=删这个 s1=多选这个 sm=进多选 sp=选这个项目的项目 dp=这个项目全删
                 dd=删选中的 fn=退出多选 -（一个连字符）=分区线 */
  char* path;
  char* dir;
  char kbd[16]; /* 项右边那小一栁快捷键提示（Del / Ctrl+Z）。不是 i18n 文案，按原样画 */
  bool_t dis;   /* 灰掉不能点（原因放 tips） */
} row_act_t;
static row_act_t s_row_act[MAX_ROW_ACT];
static int32_t s_row_act_n = 0;
static char* s_menu_items[MAX_ROW_ACT]; /* 给菜单显示的文案（自己 alloc，下次建菜单前放） */
static widget_t* s_menu_w[MAX_ROW_ACT]; /* 建出来的菜单项控件：键盘 ↑↓ 要碰它们 */
static bool_t s_menu_danger[MAX_ROW_ACT];
static bool_t s_menu_dis[MAX_ROW_ACT]; /* 灰掉的那项（↑↓ 跳过它） */
static pick_ctx_t* s_menu_ctx[MAX_ROW_ACT];
static int32_t s_menu_n = 0;   /* 上一栁建了几行（= s_menu_w 里几个） */
static int32_t s_menu_focus = -1; /* 键盘选中的那行，-1 = 没有 */

static void relayout_window(void);

static void row_acts_free(void) {
  int32_t i;
  for (i = 0; i < s_row_act_n; i++) {
    TKMEM_FREE(s_row_act[i].path);
    TKMEM_FREE(s_row_act[i].dir);
  }
  s_row_act_n = 0;
}

static row_act_t* row_act_add(const char* id, const char* path, const char* dir) {
  row_act_t* a = NULL;
  if (s_row_act_n >= MAX_ROW_ACT) return NULL;
  a = &(s_row_act[s_row_act_n]);
  memset(a, 0, sizeof(*a));
  tk_snprintf(a->id, sizeof(a->id), "%s", id);
  a->path = path == NULL ? NULL : xstrdup(path);
  a->dir = dir == NULL ? NULL : xstrdup(dir);
  s_row_act_n++;
  return a;
}

static row_act_t* row_act_find(const char* id) {
  int32_t i;
  if (id == NULL) return NULL;
  for (i = 0; i < s_row_act_n; i++) {
    if (tk_str_eq(s_row_act[i].id, id)) return &(s_row_act[i]);
  }
  return NULL;
}

static void menu_add(const char* id, const char* label, const char* path, const char* dir) {
  row_act_t* a = row_act_add(id, path, dir);
  if (a == NULL) return;
  s_menu_items[s_row_act_n - 1] = xstrdup(label);
}

/* 带快捷键提示的菜单项。提示本身不是文案（Del 在哪都叫 Del），不走 i18n。 */
static void menu_add_kbd(const char* id, const char* label, const char* path, const char* dir,
                         const char* kbd) {
  row_act_t* a = row_act_add(id, path, dir);
  if (a == NULL) return;
  tk_snprintf(a->kbd, sizeof(a->kbd), "%s", kbd == NULL ? "" : kbd);
  s_menu_items[s_row_act_n - 1] = xstrdup(label);
}

/* 灰掉的那项：状态不对（文件没了、没东西可停）。不画成“不能点所以没反应”：
   点它会给个原因（和 M01 走查里说的一样）。 */
static void menu_add_dis(const char* id, const char* label, const char* path, const char* dir,
                        const char* kbd, const char* why) {
  row_act_t* a = row_act_add(id, path, dir);
  if (a == NULL) return;
  a->dis = TRUE;
  tk_snprintf(a->kbd, sizeof(a->kbd), "%s", kbd == NULL ? "" : kbd);
  s_menu_items[s_row_act_n - 1] = xstrdup(label);
  if (why != NULL) a->path = xstrdup(why); /* 没路径可用，拿它装“为什么” */
}

/* 分区线（打开 / 停止 / 删除 / 多选 之间一条 1px hairline）。 */
static void menu_sep(void) {
  if (s_row_act_n == 0 || s_row_act_n >= MAX_ROW_ACT) return;
  if (tk_str_eq(s_row_act[s_row_act_n - 1].id, "-")) return; /* 不连着来两条 */
  row_act_add("-", NULL, NULL);
  s_menu_items[s_row_act_n - 1] = NULL;
}

/* ---------- 选中的会话 ---------- */
static bool_t sel_has(const char* path) {
  int32_t i;
  if (path == NULL) return FALSE;
  for (i = 0; i < s_sel_n; i++) {
    if (s_sel[i] != NULL && path_same(s_sel[i], path)) return TRUE;
  }
  return FALSE;
}

static void sel_add(const char* path) {
  if (path == NULL || s_sel_n >= MAX_SEL || sel_has(path)) return;
  s_sel[s_sel_n++] = xstrdup(path);
}

static void sel_remove_at(int32_t i) {
  if (i < 0 || i >= s_sel_n) return;
  TKMEM_FREE(s_sel[i]);
  s_sel[i] = s_sel[s_sel_n - 1];
  s_sel_n--;
  s_sel[s_sel_n] = NULL;
}

static void sel_drop(const char* path) {
  int32_t i;
  for (i = 0; i < s_sel_n; i++) {
    if (s_sel[i] != NULL && path_same(s_sel[i], path)) {
      sel_remove_at(i);
      return;
    }
  }
}

static void sel_clear(void) {
  while (s_sel_n > 0) sel_remove_at(s_sel_n - 1);
  s_sel_anchor[0] = '\0';
}

static bool_t sel_session_visible(const session_info_t* s) {
  if (s == NULL || s->path == NULL) return FALSE;
  if (a.filter_text != NULL && *a.filter_text != '\0' &&
      (s->title == NULL || !str_contains_ci(s->title, a.filter_text)))
    return FALSE;
  return TRUE;
}

static bool_t s_local_collapsed = FALSE;
static bool_t s_remote_all_collapsed = FALSE;

static void sel_ordered_add_project(project_t* p, char** list, int32_t* n, int32_t max) {
  int32_t j;
  if (p == NULL || p->collapsed) return;
  for (j = 0; j < p->n && *n < max; j++) {
    session_info_t* s = p->items[j];
    if (sel_session_visible(s)) list[(*n)++] = s->path;
  }
}

/* 按侧栏真正显示的顺序把可见会话路径列出来（Shift 连选、Ctrl+A、↑↓ 都要这个顺序）：
 * 本机项目在前，远端按主机分组；跳过折叠的项目/远端主机，也跳过被过滤框隐藏的会话。 */
static int32_t sel_ordered_paths(char*** out_paths, int32_t max) {
  int32_t i, k, n = 0;
  char** list = NULL;
  if (out_paths == NULL) return 0;
  list = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)(max > 0 ? max : 1));
  if (list == NULL) return 0;
  if (!s_local_collapsed) {
    for (i = 0; i < a.catalog.n && n < max; i++) {
      project_t* p = a.catalog.v[i];
      if (p == NULL || (p->host_id != NULL && p->host_id[0] != '\0')) continue;
      sel_ordered_add_project(p, list, &n, max);
    }
  }
  if (!s_remote_all_collapsed) {
    for (i = 0; i < a.catalog.n && n < max; i++) {
      project_t* p = a.catalog.v[i];
      bool_t seen = FALSE;
      if (p == NULL || p->host_id == NULL || p->host_id[0] == '\0') continue;
      if (remote_host_is_collapsed(p->host_id)) continue;
      for (k = 0; k < i; k++) {
        project_t* prev = a.catalog.v[k];
        if (prev != NULL && prev->host_id != NULL && tk_str_eq(prev->host_id, p->host_id)) {
          seen = TRUE;
          break;
        }
      }
      if (seen) continue;
      for (k = 0; k < a.catalog.n && n < max; k++) {
        project_t* q = a.catalog.v[k];
        if (q != NULL && q->host_id != NULL && tk_str_eq(q->host_id, p->host_id))
          sel_ordered_add_project(q, list, &n, max);
      }
    }
  }
  *out_paths = list;
  return n;
}

/* Shift+点：从上次锚点到这一行全勾上（锚点丢了就当单勾） */
static void sel_range_to(const char* path) {
  char** list = NULL;
  int32_t n = sel_ordered_paths(&list, MAX_SEL * 4), i, a = -1, b = -1;
  if (path == NULL) return;
  for (i = 0; i < n; i++) {
    if (list[i] != NULL && path_same(list[i], path)) b = i;
    if (s_sel_anchor[0] != '\0' && list[i] != NULL && path_same(list[i], s_sel_anchor)) a = i;
  }
  if (a < 0) a = b;
  if (b < 0) {
    TKMEM_FREE(list);
    sel_add(path);
    s_sel_mode = TRUE;
    return;
  }
  s_sel_mode = TRUE;
  for (i = tk_min(a, b); i <= tk_max(a, b); i++) sel_add(list[i]);
  tk_snprintf(s_sel_anchor, sizeof(s_sel_anchor), "%s", path);
  TKMEM_FREE(list);
}

/* 文件已经不在了（外面删的、或者刚才删过）就别留在选中里 */
static void sel_prune(void) {
  int32_t i;
  for (i = s_sel_n - 1; i >= 0; i--) {
    bool_t exists = FALSE;
    if (s_sel[i] != NULL) {
      exists = path_exists(s_sel[i]);
      if (!exists) {
        const char* host = session_host_of_path(s_sel[i]);
        if (host != NULL && host[0] != '\0') exists = TRUE; /* 远端文件不在本机磁盘 */
      }
    }
    if (!exists) sel_remove_at(i);
  }
}

/* 所勾选里：真在跑的几个（要确认）/ 进程活着的几个（「停止」按钮可不可用） */
static int32_t sel_busy(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_sel_n; i++) {
    if (session_state_auto(s_sel[i]) == SS_BUSY) n++;
  }
  return n;
}

static int32_t sel_open(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_sel_n; i++) {
    if (session_state_auto(s_sel[i]) != SS_IDLE) n++;
  }
  return n;
}

static const char* sel_mark(bool_t on) {
  static int32_t cached = -1;
  if (cached < 0) cached = fonts_text_covers("\xe2\x98\x91") ? 1 : 0; /* ☑ */
  if (!cached) return on ? "[x]" : "[ ]";
  return on ? "\xe2\x98\x91" : "\xe2\x98\x90"; /* ☑ / ☐ */
}

/* ==================== 侧栏会话标题悬停跑马灯滚动 ====================
 * 标题超出可视宽时，鼠标移入会话行后文字从右往左平滑滚动，方便看全长标题；
 * 鼠标移出或侧栏重建时立即复位并恢复省略号。 */
static widget_t* s_mq_lb = NULL;
static uint32_t s_mq_timer = TK_INVALID_ID;
static int32_t s_mq_off = 0;
static int32_t s_mq_max = 0;
static int32_t s_mq_wait = 0;
static int32_t s_mq_base_w = 0;

static void marquee_stop(void) {
  if (s_mq_timer != TK_INVALID_ID) {
    timer_remove(s_mq_timer);
    s_mq_timer = TK_INVALID_ID;
  }
  if (s_mq_lb != NULL) {
    widget_t* lb = s_mq_lb;
    s_mq_lb = NULL;
    widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
    widget_move_resize(lb, 0, 0, s_mq_base_w > 0 ? s_mq_base_w : lb->w, lb->h);
    if (lb->parent != NULL) widget_invalidate_force(lb->parent, NULL);
  }
  s_mq_off = 0;
  s_mq_max = 0;
  s_mq_wait = 0;
  s_mq_base_w = 0;
}

static ret_t on_marquee_lb_destroy(void* ctx, event_t* e) {
  (void)ctx;
  if (e != NULL && WIDGET(e->target) == s_mq_lb) {
    if (s_mq_timer != TK_INVALID_ID) {
      timer_remove(s_mq_timer);
      s_mq_timer = TK_INVALID_ID;
    }
    s_mq_lb = NULL;
    s_mq_off = 0;
    s_mq_max = 0;
    s_mq_wait = 0;
    s_mq_base_w = 0;
  }
  return RET_OK;
}

static ret_t marquee_tick(const timer_info_t* timer) {
  int32_t step;
  (void)timer;
  if (s_mq_lb == NULL || s_mq_max <= 0) {
    s_mq_timer = TK_INVALID_ID;
    return RET_REMOVE;
  }
  if (s_mq_wait > 0) {
    s_mq_wait--;
    if (s_mq_wait == 0 && s_mq_off >= s_mq_max) {
      /* 滚到末尾停顿完毕：回到开头，停一会儿再滚下一轮 */
      s_mq_off = 0;
      s_mq_wait = 16;
      widget_move(s_mq_lb, 0, 0);
      if (s_mq_lb->parent != NULL) widget_invalidate_force(s_mq_lb->parent, NULL);
    }
    return RET_REPEAT;
  }
  step = tk_max(1, SC(2));
  s_mq_off += step;
  if (s_mq_off >= s_mq_max) {
    s_mq_off = s_mq_max;
    s_mq_wait = 32; /* 末尾停顿 ~960ms，方便看清结尾 */
  }
  widget_move(s_mq_lb, -s_mq_off, 0);
  if (s_mq_lb->parent != NULL) widget_invalidate_force(s_mq_lb->parent, NULL);
  return RET_REPEAT;
}

static void marquee_start(widget_t* row) {
  widget_t* clip;
  widget_t* lb;
  int32_t vis_w;
  int32_t full_w;
  marquee_stop();
  if (row == NULL) return;
  clip = widget_lookup(row, "tclip", TRUE);
  lb = widget_lookup(row, "title", TRUE);
  if (clip == NULL || lb == NULL || clip->w <= 0) return;
  vis_w = clip->w;
  widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, FALSE);
  if (label_resize_to_content(lb, 0, 0xffff, 0, SIDEBAR_ROW_H) != RET_OK) {
    widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
    widget_move_resize(lb, 0, 0, vis_w, SIDEBAR_ROW_H);
    return;
  }
  full_w = lb->w;
  if (full_w <= vis_w + 2) {
    /* 本身就显示全了，不滚 */
    widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
    widget_move_resize(lb, 0, 0, vis_w, SIDEBAR_ROW_H);
    return;
  }
  widget_move_resize(lb, 0, 0, full_w + SC(6), SIDEBAR_ROW_H);
  s_mq_lb = lb;
  s_mq_base_w = vis_w;
  s_mq_max = (full_w + SC(6)) - vis_w;
  s_mq_off = 0;
  s_mq_wait = 12; /* 移入后先停 ~360ms 再开始左滚 */
  s_mq_timer = timer_add(marquee_tick, NULL, 30);
}

/* 鼠标进到会话行：时间那一列换成状态词（已打开/未打开），行首那个槽画出空框，
   长标题启动从右向左跑马灯滚动。 */
static ret_t on_row_enter(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  widget_t* row = e == NULL ? NULL : WIDGET(e->target);
  (void)ctx;
  widget_t* lb2 = row == NULL ? NULL : widget_lookup(row, "time", TRUE);
  widget_t* cbx = row == NULL ? NULL : widget_lookup(row, "cbx", TRUE);
  if (s == NULL || lb2 == NULL) return RET_OK;
  if (s->damaged) {
    set_text_safe(lb2, TR("damaged"));
  } else {
    set_text_safe(lb2, session_state_word(session_state_host(s->path, s->host_id)));
  }
  widget_invalidate_force(lb2, NULL);
  if (cbx != NULL && !s_sel_mode) {
    set_text_safe(cbx, sel_mark(FALSE));
    widget_invalidate_force(cbx, NULL);
  }
  marquee_start(row);
  return RET_OK;
}

static ret_t on_row_leave(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  widget_t* row = e == NULL ? NULL : WIDGET(e->target);
  (void)ctx;
  widget_t* lb2 = row == NULL ? NULL : widget_lookup(row, "time", TRUE);
  widget_t* cbx = row == NULL ? NULL : widget_lookup(row, "cbx", TRUE);
  char when[64];
  marquee_stop();
  if (s == NULL || lb2 == NULL) return RET_OK;
  if (s->damaged)
    tk_snprintf(when, sizeof(when), "%s", TR("damaged"));
  else if (session_state_host(s->path, s->host_id) == SS_BUSY)
    tk_snprintf(when, sizeof(when), "%s", TR("running"));
  else format_relative_time(s->mtime_ms, when, sizeof(when));
  set_text_safe(lb2, when);
  widget_invalidate_force(lb2, NULL);
  if (cbx != NULL && !s_sel_mode) {
    widget_set_text_utf8(cbx, "");
    widget_invalidate_force(cbx, NULL);
  }
  return RET_OK;
}

/* 勾/去勾一条会话（复选框、Ctrl+点、Space 三条路都走这儿） */
static void sel_toggle(session_info_t* s, const char* how) {
  if (s == NULL || s->path == NULL) return;
  if (sel_has(s->path))
    sel_drop(s->path);
  else
    sel_add(s->path);
  s_sel_mode = TRUE;
  tk_snprintf(s_sel_anchor, sizeof(s_sel_anchor), "%s", s->path);
  log_debug("piGui: 勾选切换 %s（现在 %d 个，方式=%s）\n", s->path, (int)s_sel_n, how);
  sel_refresh();
}

/* 行首那个复选框。为什么不靠“坐标落在行左边多少像素”判断：AWTK 里 label 也是敏感控件，
   冒泡到行的点击事件带的是**那个 label 自己坐标系**的坐标，算下来会误判（实测把行中间
   点成了勾选）。一人一个控件、各接各的点击，比猜坐标靠谱。 */
static ret_t on_cbox_click(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  sel_toggle(s, "复选框");
  return RET_STOP; /* 别让这一发再冒泡到行上去（不然顺手把会话也打开了） */
}

static ret_t on_session_row_click(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (s == NULL) return RET_OK;
  /* Ctrl+点 / Shift+点：EVT_CLICK 是 list_item 自己造的，不带修饰键；
     直接读 AWTK 输入设备状态里的真实按键状态。 */
  {
    /* 用 AWTK 记着的真实按键状态，别用窗口事件里镜像的那份：
       对话框/原生窗口丢一次 keyup，镜像就会一直停在 Ctrl/Shift 上，之后点谁都变成勾选 */
    bool_t ctrl = s_mod_ctrl;
    bool_t shift = s_mod_shift;
    widget_t* wm = window_manager();
    input_device_status_t* ids =
        wm != NULL ? window_manager_get_input_device_status(wm) : NULL;
    if (ids != NULL) {
      ctrl = ids->ctrl ? TRUE : FALSE;
      shift = ids->shift ? TRUE : FALSE;
    }
    if (ctrl) {
      sel_toggle(s, "Ctrl+点");
      return RET_OK;
    }
    if (shift) {
      sel_range_to(s->path);
      s_sel_mode = TRUE;
      log_debug("piGui: Shift 连选到 %s（现在 %d 个）\n", s->path, (int)s_sel_n);
      sel_refresh();
      return RET_OK;
    }
  }
  if (s_sel_mode) {
    /* 多选模式里点行 = 勾/去勾，不是打开会话 */
    sel_toggle(s, "点行");
    return RET_OK;
  }
  tk_snprintf(s_focus_path, sizeof(s_focus_path), "%s", s->path);
  open_session(s);
  return RET_OK;
}

/* 标题/列表里的文本可能含当前字体画不出的字符 → 先洗一遍再显示 */
static void set_text_safe(widget_t* w, const char* text) {
  sb_t clean;
  if (w == NULL) return;
  if (text == NULL) {
    widget_set_text_utf8(w, "");
    return;
  }
  sb_init(&clean);
  fonts_sanitize(text, &clean);
  widget_set_text_utf8(w, sb_str(&clean));
  sb_free(&clean);
}

/* 折叠标记：画得出三角就用三角（“+”现在只表示“新建会话”），画不出就退回以前的 +/-。
   结果缓存：侧栏每次刷新都要用，不要每次都去查 cmap。 */
static const char* project_mark(bool_t collapsed) {
  static int32_t cached = -1;
  if (cached < 0) cached = fonts_text_covers("\xe2\x96\xb8") ? 1 : 0; /* U+25B8 */
  if (!cached) return collapsed ? "+" : "-";
  return collapsed ? "\xe2\x96\xb8" : "\xe2\x96\xbe"; /* U+25B8 / U+25BE */
}

#define REMOTE_HOST_COLLAPSE_MAX 32
typedef struct _remote_host_collapse_t {
  char name[128];
  bool_t collapsed;
} remote_host_collapse_t;
static remote_host_collapse_t s_host_collapse[REMOTE_HOST_COLLAPSE_MAX];

static bool_t remote_host_is_collapsed(const char* host_id) {
  int32_t i, free_i = -1;
  if (host_id == NULL || host_id[0] == '\0') return FALSE;
  for (i = 0; i < REMOTE_HOST_COLLAPSE_MAX; i++) {
    if (s_host_collapse[i].name[0] != '\0' && tk_str_eq(s_host_collapse[i].name, host_id)) {
      return s_host_collapse[i].collapsed;
    }
    if (free_i < 0 && s_host_collapse[i].name[0] == '\0') free_i = i;
  }
  return FALSE;
}

static void remote_host_toggle_collapse(const char* host_id) {
  int32_t i, free_i = -1;
  if (host_id == NULL || host_id[0] == '\0') return;
  for (i = 0; i < REMOTE_HOST_COLLAPSE_MAX; i++) {
    if (s_host_collapse[i].name[0] != '\0' && tk_str_eq(s_host_collapse[i].name, host_id)) {
      s_host_collapse[i].collapsed = s_host_collapse[i].collapsed ? FALSE : TRUE;
      return;
    }
    if (free_i < 0 && s_host_collapse[i].name[0] == '\0') free_i = i;
  }
  if (free_i >= 0) {
    tk_strncpy(s_host_collapse[free_i].name, host_id, sizeof(s_host_collapse[free_i].name) - 1);
    s_host_collapse[free_i].collapsed = TRUE;
  }
}

static ret_t on_local_section_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_local_collapsed = s_local_collapsed ? FALSE : TRUE;
  log_debug("piGui: 点了本机标签：折叠=%d\n", (int)s_local_collapsed);
  mark_sidebar_dirty();
  return RET_OK;
}

static ret_t on_remote_section_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_remote_all_collapsed = s_remote_all_collapsed ? FALSE : TRUE;
  log_debug("piGui: 点了远端主机标签：折叠=%d\n", (int)s_remote_all_collapsed);
  mark_sidebar_dirty();
  return RET_OK;
}

static ret_t on_remote_host_row_click(void* ctx, event_t* e) {
  widget_t* w = e == NULL ? NULL : WIDGET(e->target);
  const char* host = w == NULL ? NULL : row_prop_path(w, "phost");
  (void)ctx;
  if (host == NULL || host[0] == '\0') return RET_OK;
  s_focus_path[0] = '\0';
  remote_host_toggle_collapse(host);
  mark_sidebar_dirty();
  return RET_OK;
}

static void sidebar_add_section_toggle(widget_t* sv, int32_t* y, const char* name,
                                       const char* text, const char* label_style,
                                       bool_t collapsed, int32_t count, event_func_t on_click) {
  int32_t h = SC(24);
  int32_t row_w = sv->w - SC(20);
  widget_t* row = list_item_create(sv, SC(10), *y, row_w, h);
  if (row != NULL) {
    widget_t* lb;
    widget_t* cnt;
    char buf[160];
    if (name != NULL) widget_set_name(row, name);
    widget_use_style(row, "side_section_row");
    if (on_click != NULL) widget_on(row, EVT_CLICK, on_click, NULL);
    lb = label_create(row, SC(4), 0, tk_max(SC(20), row_w - SC(38)), h);
    if (lb != NULL) {
      widget_use_style(lb, label_style);
      widget_set_sensitive(lb, FALSE);
      tk_snprintf(buf, sizeof(buf), "%s %s", project_mark(collapsed), text == NULL ? "" : text);
      set_text_safe(lb, buf);
    }
    if (count >= 0) {
      char cbuf[24];
      cnt = label_create(row, row_w - SC(34), 0, SC(28), h);
      if (cnt != NULL) {
        widget_use_style(cnt, "side_section_count");
        widget_set_sensitive(cnt, FALSE);
        tk_snprintf(cbuf, sizeof(cbuf), "%d", (int)count);
        widget_set_text_utf8(cnt, cbuf);
      }
    }
  }
  *y += h + SC(2);
}

static widget_t* sidebar_add_remote_panel(widget_t* sv, int32_t y) {
  int32_t x = SC(17);
  widget_t* line = view_create(sv, x, y, 1, SC(20));
  if (line == NULL) return NULL;
  widget_set_name(line, "phost_tree_line");
  widget_use_style(line, "side_tree_line_remote");
  widget_set_sensitive(line, FALSE);
  return line;
}

static void sidebar_finish_remote_panel(widget_t* panel, int32_t y, int32_t h) {
  if (panel == NULL) return;
  if (h <= SC(36)) {
    widget_set_visible(panel, FALSE);
    return;
  }
  widget_move_resize(panel, SC(19), y + SC(30), 1, tk_max(1, h - SC(34)));
}

static void sidebar_add_project_row(widget_t* sv, int32_t* y, project_t* p, bool_t remote) {
  int32_t row_x = remote ? SC(26) : SC(10);
  int32_t row_w = sv->w - row_x - SC(10);
  int32_t h = SC(30);
  int32_t btn = SC(22);
  bool_t open = !p->collapsed;
  widget_t* row = list_item_create(sv, row_x, *y, row_w, h);
  widget_t* chev;
  widget_t* icon = NULL;
  widget_t* lb;
  widget_t* plus;
  int32_t text_x;
  char head[256];

  if (row == NULL) return;
  chev = label_create(row, SC(4), 0, SC(14), h);
  if (chev != NULL) {
    widget_use_style(chev, remote ? "side_remote_chev" : "side_project_chev");
    widget_set_sensitive(chev, FALSE);
    set_text_safe(chev, project_mark(p->collapsed));
  }
  if (!remote) {
    icon = view_create(row, SC(20), (h - SC(16)) / 2, SC(16), SC(16));
    if (icon != NULL) {
      widget_set_sensitive(icon, FALSE);
      widget_on(icon, EVT_AFTER_PAINT, on_side_folder_paint, (void*)(intptr_t)(open ? 1 : 0));
    }
    text_x = SC(40);
  } else {
    text_x = SC(20);
  }
  tk_snprintf(head, sizeof(head), "%s%s", p->name == NULL ? "?" : p->name,
              p->n == 0 ? TR("(no sessions)") : "");
  lb = label_create(row, text_x, 0, tk_max(SC(30), row_w - text_x - btn - SC(6)), h);
  widget_set_name(row, "prow");
  if (p->dir != NULL) widget_set_prop_str(row, "pdir", p->dir);
  if (p->host_id != NULL && p->host_id[0] != '\0') widget_set_prop_str(row, "phost", p->host_id);
  if (remote) {
    widget_use_style(row, open ? "side_project_row_remote_open" : "side_project_row_remote");
  } else {
    widget_use_style(row, open ? "side_project_row_open" : "side_project_row");
  }
  if (lb != NULL) {
    widget_use_style(lb, remote ? "side_remote_project"
                                : (open ? "side_project_open" : "side_project"));
    widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
    set_text_safe(lb, head);
  }
  widget_on(row, EVT_CLICK, on_project_row_click, p);
  widget_on(row, EVT_CONTEXT_MENU, on_project_context, p);

  plus = button_create(row, row_w - btn - SC(4), (h - btn) / 2, btn, btn);
  if (plus != NULL) {
    widget_set_name(plus, "pnew");
    widget_use_style(plus, remote ? "side_remote_plus" : "side_plus");
    widget_set_prop_bool(plus, WIDGET_PROP_FOCUSABLE, FALSE);
    widget_set_text_utf8(plus, "+");
    widget_on(plus, EVT_CLICK, on_project_row_new, p);
  }
  *y += h + SC(2);
}

/* 远程主机分组标题：扁平树行 + 青绿色服务器矢量图标 + Remote 胶囊 */
static void sidebar_add_remote_host_header(widget_t* sv, int32_t* y, const char* host_id) {
  int32_t row_x = SC(10);
  int32_t row_w = sv->w - row_x - SC(10);
  int32_t h = SC(30);
  bool_t collapsed = remote_host_is_collapsed(host_id);
  widget_t* row = list_item_create(sv, row_x, *y, row_w, h);
  widget_t* chev;
  widget_t* srv;
  widget_t* name;
  widget_t* badge;
  if (row == NULL || host_id == NULL) return;
  widget_set_name(row, "phost_row");
  widget_set_prop_str(row, "phost", host_id);
  widget_use_style(row, "side_remote_head");
  widget_on(row, EVT_CLICK, on_remote_host_row_click, NULL);
  chev = label_create(row, SC(4), 0, SC(14), h);
  if (chev != NULL) {
    widget_use_style(chev, "side_remote_chev");
    widget_set_sensitive(chev, FALSE);
    set_text_safe(chev, project_mark(collapsed));
  }
  srv = view_create(row, SC(20), (h - SC(16)) / 2, SC(16), SC(16));
  if (srv != NULL) {
    widget_set_sensitive(srv, FALSE);
    widget_on(srv, EVT_AFTER_PAINT, on_side_server_paint, (void*)(intptr_t)0);
  }
  name = label_create(row, SC(40), 0, tk_max(SC(30), row_w - SC(40) - SC(58)), h);
  if (name != NULL) {
    widget_set_name(name, "phost_name");
    widget_use_style(name, "side_remote_host_name");
    widget_set_prop_bool(name, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_sensitive(name, FALSE);
    set_text_safe(name, host_id);
  }
  badge = label_create(row, row_w - SC(54), (h - SC(20)) / 2, SC(50), SC(20));
  if (badge != NULL) {
    widget_set_name(badge, "phost_badge");
    widget_use_style(badge, "side_remote_badge");
    widget_set_sensitive(badge, FALSE);
    set_text_safe(badge, TR("Remote"));
  }
  *y += h + SC(2);
}

static void sidebar_add_project_entries(widget_t* sv, int32_t* y, int32_t* row_no, project_t* p,
                                        widget_t** cur_row, bool_t remote) {
  int32_t j;
  int32_t tree_y0;
  int32_t shown = 0;
  if (p != NULL) p->collapsed = project_is_collapsed(p);
  sidebar_add_project_row(sv, y, p, remote);
  if (platform_env_get_bool("PIGUI_ROWS"))
    log_debug("piGui: 侧栏行 %d = 项目 %s%s 会话数=%d 目录=%s%s\n", (*row_no)++, p->name,
              remote ? TR(" (remote)") : "", p->n, p->dir == NULL ? "?" : p->dir,
              p->added ? TR("(added)") : "");
  if (p->collapsed) {
    *y += SC(2);
    return;
  }
  tree_y0 = *y;
  for (j = 0; j < p->n; j++) {
    session_info_t* s = p->items[j];
    char label[512];
    char when[64];
    const char* title;
    session_state_t st;
    bool_t is_cur;
    int32_t rx, rw, h, tw, bar, dot_x, dot_w, xt, title_w, left_w;
    bool_t show_sel, show_focus;
    widget_t* row;
    widget_t* lbcb = NULL;
    widget_t* lbdot;
    widget_t* tclip;
    widget_t* lb;
    widget_t* lb2;
    if (a.filter_text != NULL && *a.filter_text != '\0' &&
        (s->title == NULL || !str_contains_ci(s->title, a.filter_text)))
      continue;
    shown++;
    title = (s->title != NULL && *s->title != '\0') ? s->title : TR("(untitled session)");
    st = session_state_host(s->path, s->host_id);
    if (s->damaged) {
      tk_snprintf(when, sizeof(when), "%s", TR("damaged"));
      tk_snprintf(label, sizeof(label), "[%s] %s", TR("damaged"), title);
    } else if (st == SS_BUSY) {
      tk_snprintf(when, sizeof(when), "%s", TR("running"));
      tk_snprintf(label, sizeof(label), "%s", title);
    } else {
      format_relative_time(s->mtime_ms, when, sizeof(when));
      tk_snprintf(label, sizeof(label), "%s", title);
    }
    {
      const char* badge = agent_kind_badge(s->agent_kind);
      if (badge[0] != '\0') {
        char lbuf[640];
        tk_snprintf(lbuf, sizeof(lbuf), "%s %s", badge, label);
        tk_strncpy(label, lbuf, sizeof(label) - 1);
        label[sizeof(label) - 1] = '\0';
      }
    }
    is_cur = (a.session_path != NULL && path_same(a.session_path, s->path) &&
              host_same_id(a.session_host, s->host_id))
                 ? TRUE
                 : FALSE;
    rx = remote ? SC(40) : SC(24);
    rw = sv->w - rx - SC(10);
    h = SC(28);
    show_sel = s_sel_mode ? TRUE : FALSE;
    show_focus = (!show_sel && s_focus_path[0] != '\0' && path_same(s_focus_path, s->path))
                     ? TRUE
                     : FALSE;
    left_w = (show_sel || show_focus) ? SC(16) : 0;
    dot_x = SC(8) + left_w;
    dot_w = SC(14);
    xt = dot_x + dot_w;
    tw = SC(68);
    bar = SC(8);
    title_w = tk_max(SC(30), rw - xt - tw - bar);

    row = list_item_create(sv, rx, *y, rw, h);
    if (row == NULL) return;
    widget_set_name(row, "srow");
    if (show_sel) {
      lbcb = label_create(row, SC(5), 0, SC(16), h);
      widget_set_name(lbcb, "cbx");
      widget_use_style(lbcb, "side_cbox");
      widget_on(lbcb, EVT_CLICK, on_cbox_click, s);
    } else if (show_focus) {
      lbcb = label_create(row, SC(4), 0, SC(14), h);
      widget_set_name(lbcb, "focusmark");
      widget_use_style(lbcb, "side_cbox");
      set_text_safe(lbcb, project_mark(TRUE));
    }
    lbdot = label_create(row, dot_x, 0, dot_w, h);
    tclip = clip_view_create(row, xt, 0, title_w, h);
    lb = label_create(tclip != NULL ? tclip : row, tclip != NULL ? 0 : xt, 0, title_w, h);
    lb2 = label_create(row, rw - tw - bar, 0, tw, h);
    if (tclip != NULL) {
      widget_set_name(tclip, "tclip");
      widget_set_sensitive(tclip, FALSE);
    }
    if (lb != NULL) widget_set_name(lb, "title");
    if (s->path != NULL) widget_set_prop_str(row, "spath", s->path);
    if (s->host_id != NULL && s->host_id[0] != '\0') widget_set_prop_str(row, "shost", s->host_id);
    widget_use_style(row, remote ? (is_cur ? "side_remote_item_active" : "side_remote_item")
                                 : (is_cur ? "side_item_active" : "side_item"));
    if (lbdot != NULL) {
      widget_set_name(lbdot, "dot");
      if (s->damaged) {
        widget_use_style(lbdot, "dot_open");
        set_text_safe(lbdot, "!");
      } else {
        widget_use_style(lbdot, session_dot_style(st));
        set_text_safe(lbdot, session_dot_mark(st));
      }
    }
    if (lb != NULL) {
      widget_use_style(lb, remote ? (is_cur ? "side_remote_session_active" : "side_remote_session")
                                  : (is_cur ? "side_session_active" : "side_session"));
      widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
      set_text_safe(lb, label);
      widget_on(lb, EVT_DESTROY, on_marquee_lb_destroy, NULL);
    }
    if (lb2 != NULL) {
      widget_set_name(lb2, "time");
      if (st == SS_BUSY) {
        widget_use_style(lb2, "side_time_busy");
      } else {
        widget_use_style(lb2, remote ? (is_cur ? "side_remote_time_active" : "side_remote_time")
                                     : (is_cur ? "side_time_active" : "side_time"));
      }
      widget_set_prop_bool(lb2, WIDGET_PROP_ELLIPSES, TRUE);
      widget_set_text_utf8(lb2, when);
    }
    if (is_cur) *cur_row = row;
    if (show_sel && lbcb != NULL) set_text_safe(lbcb, sel_mark(sel_has(s->path)));
    widget_on(row, EVT_CLICK, on_session_row_click, s);
    widget_on(row, EVT_CONTEXT_MENU, on_session_context, s);
    widget_on(row, EVT_POINTER_ENTER, on_row_enter, s);
    widget_on(row, EVT_POINTER_LEAVE, on_row_leave, s);
    if (platform_env_get_bool("PIGUI_ROWS"))
      log_debug("piGui: 侧栏行 %d = 会话 %s%s 状态=%s 时间=%s\n", (*row_no)++, title,
                remote ? TR(" (remote)") : "", session_state_word(st), when);
    *y += h + SC(1);
  }
  if (shown > 0 && *y > tree_y0 + SC(4)) {
    widget_t* line = view_create(sv, remote ? SC(33) : SC(18), tree_y0 + SC(2), 1,
                                 tk_max(1, *y - tree_y0 - SC(6)));
    if (line != NULL) {
      widget_use_style(line, "side_tree_line");
      widget_set_sensitive(line, FALSE);
    }
  }
  *y += SC(4);
}

/* ---------- 那条多选工具条 ---------- */
/* 按钮该多宽：拿文案实测（widget_measure_text 走控件自己的样式字体，已经是按 DPI 换算过的像素）。
 * 以前这里写死 SC(70)/SC(52)/SC(52)：200% 或者德语那种长文案时，整排宽度比侧栅行还宽，
 * 就会从左边顶出去、“已选 N 项”被压在按钮底下 —— 看上去就是“按钮没跟左右边对齐”。 */
static int32_t btn_pref_w(widget_t* b, int32_t min_w) {
  const wchar_t* ws = NULL;
  float_t w = 0.0f;
  if (b == NULL) return min_w;
  ws = widget_get_text(b);
  if (ws == NULL || ws[0] == 0) return min_w;
  if (b->need_update_style) widget_update_style(b);
  w = widget_measure_text(b, ws);
  /* 按钮左右内边距留足余地，避免英文/长译文顶出边框 */
  return tk_max(min_w, (int32_t)(w + SC(22) + 0.5f));
}

static void sel_bar_ensure(void) {
  if (s_wSelBar != NULL || s_wSidebar == NULL) return;
  s_wSelBar = view_create(s_wSidebar, SC(14), SC(86), SC(260), SC(34));
  if (s_wSelBar == NULL) return;
  widget_set_name(s_wSelBar, "selbar");
  s_lbSelCount = label_create(s_wSelBar, 0, 0, 80, 30);
  if (s_lbSelCount != NULL) {
    widget_set_name(s_lbSelCount, "lb_sel_count"); /* 起了名才进得了 PIGUI_POS 日志，测试能查它有没有被按钮压住 */
    widget_use_style(s_lbSelCount, "side_action");
    widget_set_prop_bool(s_lbSelCount, WIDGET_PROP_ELLIPSES, TRUE);
  }
  s_btnSelDone = button_create(s_wSelBar, 0, 0, 60, 30);
  if (s_btnSelDone != NULL) {
    widget_set_name(s_btnSelDone, "btn_sel_done");
    widget_use_style(s_btnSelDone, "chip");
    widget_set_prop_bool(s_btnSelDone, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_text_utf8(s_btnSelDone, TR("Done"));
    widget_on(s_btnSelDone, EVT_CLICK, on_sel_bar_done, NULL);
  }
  s_btnSelDel = button_create(s_wSelBar, 0, 0, 60, 30);
  if (s_btnSelDel != NULL) {
    widget_set_name(s_btnSelDel, "btn_sel_del");
    widget_use_style(s_btnSelDel, "chip");
    widget_set_prop_bool(s_btnSelDel, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_text_utf8(s_btnSelDel, TR("Delete"));
    widget_on(s_btnSelDel, EVT_CLICK, on_sel_bar_del, NULL);
  }
  /* 「停止」：停进程不删会话（和删除是两件事）。所勾选里没进程时置灰。 */
  s_btnSelStop = button_create(s_wSelBar, 0, 0, 60, 30);
  if (s_btnSelStop != NULL) {
    widget_set_name(s_btnSelStop, "btn_sel_stop");
    widget_use_style(s_btnSelStop, "chip");
    widget_set_prop_bool(s_btnSelStop, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_text_utf8(s_btnSelStop, TR("Stop"));
    widget_on(s_btnSelStop, EVT_CLICK, on_sel_bar_stop, NULL);
  }
  widget_set_visible(s_wSelBar, FALSE);
  widget_set_sensitive(s_wSelBar, FALSE);
  style_scale_apply_tree(s_wSelBar); /* 动态建的控件得自己补一遍字号缩放 */
}

/* 条里给“已选 N 项”留的那段到底放得下吗（relayout 里算，放不下就撑到「Sessions」标题上） */
static bool_t s_sel_lab_fit = TRUE;
/* 我们接过的那些「Sessions」标题文案（只自己还原，不抓别人的修改） */
static char s_title_override[160] = {0};

static void sel_bar_text(void) {
  char buf[160];
  widget_t* title = a.win == NULL ? NULL : widget_lookup(a.win, "lb_side_title", TRUE);

  if (s_lbSelCount != NULL && s_sel_lab_fit) {
    tk_snprintf(buf, sizeof(buf), TR("%d selected"), (int)s_sel_n);
    set_text_safe(s_lbSelCount, buf);
  }
  /* 200% 或德语那种长文案下，三颗按钮就把一行占满了，计数会被挤掉。
   * 不能干脆不说——搬到侧栅顶部「Sessions」那颗标题上，信息不丢。 */
  if (title == NULL) return;
  if (s_sel_mode && !s_sel_lab_fit) {
    tk_snprintf(buf, sizeof(buf), TR("Sessions (%d selected)"), (int)s_sel_n);
    set_text_safe(title, buf);
    tk_strncpy(s_title_override, buf, sizeof(s_title_override) - 1);
  } else if (s_title_override[0] != '\0') {
    char cur[190] = {0};
    widget_get_text_utf8(title, cur, sizeof(cur));
    if (tk_str_eq(cur, s_title_override)) set_text_safe(title, TR("Sessions"));
    s_title_override[0] = '\0';
  }
}

/* 只把每行行首那个勾重画一遍（不重建整列）。长列表里点一次勾就重建几百行控件，既卡，
 * 又会把滚动位置弄没（见 refresh_sidebar_now 里 keep_off 那段），实测就是「在中间勾一条，
 * 列表跳回开头」。行的会话路径记在控件身上的 spath 属性，所以能按行还原该显示什么。 */
static ret_t sel_mark_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  widget_t* cbx = NULL;
  const char* path = NULL;
  (void)ctx;
  if (w == NULL || w->name == NULL || !tk_str_eq(w->name, "srow")) return RET_OK;
  cbx = widget_lookup(w, "cbx", FALSE);
  if (cbx == NULL) return RET_OK;
  path = widget_get_prop_str(w, "spath", NULL);
  if (path == NULL) return RET_OK;
  if (s_sel_mode) {
    set_text_safe(cbx, sel_mark(sel_has(path)));
  } else if (s_focus_path[0] != '\0' && path_same(s_focus_path, path)) {
    set_text_safe(cbx, project_mark(TRUE));
  } else {
    set_text_safe(cbx, "");
  }
  return RET_OK;
}

static void sel_paint_marks(void) {
  if (a.sv_sessions == NULL) return;
  widget_foreach(a.sv_sessions, sel_mark_visit, NULL);
}

static void sel_refresh(void) {
  bool_t bar_was = (s_wSelBar != NULL) ? s_wSelBar->visible : FALSE;
  log_debug("piGui: 多选模式=%d 已选=%d\n", s_sel_mode ? 1 : 0, (int)s_sel_n);
  sel_prune();
  /* 一个都没选中就自动退出多选：否则再点会话行仍然是“勾选”而不是“打开”，
     看起来就是怎么点都切不过去 */
  s_sel_mode = session_sel_mode_keep(s_sel_mode, s_sel_n);
  sel_bar_ensure();
  if (s_wSelBar != NULL) {
    widget_set_visible(s_wSelBar, s_sel_mode);
    widget_set_sensitive(s_wSelBar, s_sel_mode);
  }
  sel_bar_text();
  if (s_btnSelStop != NULL) widget_set_enable(s_btnSelStop, sel_open() > 0);
  /* 进入/退出多选：工具条要重排（占 34 像素，会话列表 y 要挪），并且侧栏行要重建一次：
     正常模式的行没有新建 cbx（勾选槽）控件，只重画 cbx 根本找不到控件，界面看起来就
     跟普通模式一样、没有勾选框。用 mark_sidebar_dirty 延后一拍重建，避免正在派发
     点击的行被当场销毁；单纯在某一行勾/取消勾不用重建，sel_paint_marks 改字即可。 */
  if (bar_was != s_sel_mode) {
    relayout_window();
    mark_sidebar_dirty();
  }
  sel_paint_marks();
}

static ret_t on_sel_bar_done(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  log_debug("piGui: 按了多选的「好了」（退出多选）\n");
  s_sel_mode = FALSE;
  sel_clear();
  sel_refresh();
  return RET_STOP;
}

static ret_t on_sel_bar_del(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_sel_n <= 0) return RET_STOP;
  log_debug("piGui: 按了多选的「删除」（%d 个）\n", (int)s_sel_n);
  delete_or_ask(s_sel, s_sel_n);
  return RET_STOP;
}

static ret_t on_sel_bar_stop(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_sel_n <= 0) return RET_STOP;
  log_debug("piGui: 按了多选的「停止」（%d 个，在跑的 %d 个）\n", (int)s_sel_n, (int)sel_busy());
  if (sel_busy() > 0)
    ask_stop(s_sel, s_sel_n); /* 含正在跑的 → M03 确认 */
  else
    do_stop(s_sel, s_sel_n, TRUE);
  return RET_STOP;
}

/* ---------- F02：删完飘在输入框上方那条「撤销」 ----------
   可逆的动作不弹确认框，代价是必须给得回：删完行直接没，这里飘一条告诉你能拿回来。
   10 秒；鼠标在条上/输入框有焦点时不倒计时；新删除重置。 */
#define UNDO_MS 10000
static widget_t* s_wUndo = NULL;
static widget_t* s_lbUndo = NULL;
static widget_t* s_btnUndo = NULL;
static widget_t* s_wInstallBar = NULL;
static widget_t* s_lbInstall = NULL;
static widget_t* s_btnInstall = NULL;
static installer_task_t* s_pi_inst = NULL;
static int32_t s_install_mode = 0; /* 1=正在装 Node.js, 2=正在装 pi(npm), 3=正在装 pi(官方脚本兜底) */
static int64_t s_install_uid = 0;
static char s_install_dir[1024] = "";
static char s_node_install_dir[256] = "";
static bool_t s_no_model_prompted = FALSE;
static int32_t s_undo_left = 0;
static bool_t s_undo_paused = FALSE;

static ret_t on_btn_undo(void* ctx, event_t* e);
static ret_t on_undo_hover_in(void* ctx, event_t* e);
static ret_t on_undo_hover_out(void* ctx, event_t* e);

static void undo_bar_ensure(void) {
  widget_t* content = a.win == NULL ? NULL : widget_lookup(a.win, "content", TRUE);
  if (s_wUndo != NULL || content == NULL) return;
  s_wUndo = view_create(content, SC(12), SC(12), SC(420), SC(38));
  if (s_wUndo == NULL) return;
  widget_set_name(s_wUndo, "undo_bar");
  widget_use_style(s_wUndo, "undo");
  s_lbUndo = label_create(s_wUndo, SC(12), 0, SC(240), SC(38));
  if (s_lbUndo != NULL) {
    widget_set_name(s_lbUndo, "lb_undo");
    widget_use_style(s_lbUndo, "side_action");
    widget_set_prop_bool(s_lbUndo, WIDGET_PROP_ELLIPSES, TRUE);
  }
  s_btnUndo = button_create(s_wUndo, 0, SC(3), SC(76), SC(32));
  if (s_btnUndo != NULL) {
    widget_set_name(s_btnUndo, "btn_undo");
    widget_use_style(s_btnUndo, "chip");
    widget_set_prop_bool(s_btnUndo, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_text_utf8(s_btnUndo, TR("Undo"));
    widget_on(s_btnUndo, EVT_CLICK, on_btn_undo, NULL);
  }
  /* 鼠标在条上就别倒计时：不然人读到一半、“撤销”自己过期了 */
  widget_on(s_wUndo, EVT_POINTER_ENTER, on_undo_hover_in, NULL);
  widget_on(s_wUndo, EVT_POINTER_LEAVE, on_undo_hover_out, NULL);
  widget_set_visible(s_wUndo, FALSE);
  widget_set_sensitive(s_wUndo, FALSE);
  style_scale_apply_tree(s_wUndo);
  widget_invalidate_force(s_wUndo, NULL);
}

static void undo_bar_show(const char* msg) {
  undo_bar_ensure();
  if (s_wUndo == NULL) return;
  set_text_safe(s_lbUndo, msg == NULL ? "" : msg);
  s_undo_left = UNDO_MS;
  s_undo_paused = FALSE;
  widget_set_visible(s_wUndo, TRUE);
  widget_set_sensitive(s_wUndo, TRUE);
  relayout_window();
  widget_invalidate_force(s_wUndo, NULL);
}

static void undo_bar_hide(void) {
  if (s_wUndo != NULL) {
    widget_set_visible(s_wUndo, FALSE);
    widget_set_sensitive(s_wUndo, FALSE);
  }
}

