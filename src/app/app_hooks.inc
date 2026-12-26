/* 开发用自动点击/自动删除测试钩子（仅 PIGUI_ENABLE_TEST_HOOKS） */
#ifdef PIGUI_ENABLE_TEST_HOOKS
/* ==================== 以下全部是开发用自动点击/自动删除测试钩子 ==========
 * 只在 -DPIGUI_TEST_HOOKS=ON 的开发者构建里编译；发布版不带（PIGUI_DELTEST
 * 会跳过确认框直接删会话，绝不能随发布二进制分发）。 */

/* 开发用：PIGUI_SEND2=文本 + PIGUI_SEND2_MS=毫秒：隔一会儿再发一条，
 * 用来验证「上一轮还在跑时提交 → 排队，不打断」 */
static char* s_pending_send2 = NULL;

static ret_t send2_timer(const timer_info_t* timer) {
  (void)timer;
  if (s_pending_send2 != NULL && a.input != NULL) {
    widget_set_text_utf8(a.input, s_pending_send2);
    log_debug("piGui: 测试：第二条提交（正在跑=%d）\n", (int)a.streaming);
    on_send_click(NULL, NULL);
    TKMEM_FREE(s_pending_send2);
    s_pending_send2 = NULL;
  }
  return RET_REMOVE;
}

/* 开发用：PIGUI_CLICK=N 自动“点击”侧栏第 N 个会话行，验证打开历史会话链路 */
static int32_t s_test_click = -1;

static ret_t click_test_cb(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  int32_t* idx = (int32_t*)ctx;
  (void)w;
  if (w->name != NULL && tk_str_eq(w->name, "srow")) {
    if (*idx <= 0) {
      /* 呯真点击：向行控件发按下/抬起，list_item 会在“按下且未拖动”时发 EVT_CLICK */
      pointer_event_t pe;
      log_debug("piGui: 测试点击 srow\n");
      pointer_event_init(&pe, EVT_POINTER_DOWN, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      pointer_event_init(&pe, EVT_POINTER_UP, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      return RET_STOP;
    }
    {
      widget_t* lb = widget_lookup(w, "label", FALSE);
      char txt[96] = {0};
      if (lb != NULL) widget_get_text_utf8(lb, txt, sizeof(txt));
      /* 行里那颗标题控件没起名，widget_lookup("label") 认不到；直接看行身上的 spath */
      log_debug("piGui: 测试跳过第 %d 行 srow：%s | %s\n", *idx, txt,
                widget_get_prop_str(w, "spath", "?"));
    }
    (*idx)--;
  }
  return RET_OK;
}

static ret_t about_test_timer(const timer_info_t* timer) {
  (void)timer;
  on_btn_about(NULL, NULL);
  return RET_REMOVE;
}

/* 开发用：PIGUI_SELTEST=会话路径子串。复现用户报的那个：“会话列表很长，多选勾一条，
 * 列表刷新一下还跳回开头”。做法：先把侧栏滚到中间，记下 yoff，再对目标行发一发点击
 * （走 on_session_row_click -> sel_toggle -> sel_refresh 这条真路），最后把前后 yoff 打出来。 */
/* 开发用：PIGUI_JUMPTEST=1 给“回到底部”那颗发一发点击，验证它真接上了。 */
static ret_t jump_test_timer(const timer_info_t* timer) {
  (void)timer;
  if (s_lbJump != NULL) {
    pointer_event_t pe;
    widget_set_visible(s_lbJump, TRUE);
    log_debug("piGui: 测试点“回到底部” visible=%d sensitive=%d clickable=%d\n",
              s_lbJump->visible, s_lbJump->sensitive, s_lbJump->enable);
    pointer_event_init(&pe, EVT_POINTER_DOWN, s_lbJump, s_lbJump->w / 2, s_lbJump->h / 2);
    pe.e.size = sizeof(pointer_event_t);
    widget_dispatch(s_lbJump, &pe.e);
    pointer_event_init(&pe, EVT_POINTER_UP, s_lbJump, s_lbJump->w / 2, s_lbJump->h / 2);
    pe.e.size = sizeof(pointer_event_t);
    widget_dispatch(s_lbJump, &pe.e);
  }
  return RET_REMOVE;
}

/* 开发用：PIGUI_DELTEST=路径子串。把 catalog 里路径含这个子串的会话全勾上，然后直接
 * do_delete（跳过确认框），用来测“删一批 → 列表要更新 → 再点剩下的行不能崩”。
 * 只在测试用的一次性会话目录上跑，别在真会话上用。 */
static ret_t del_test_timer(const timer_info_t* timer) {
  char* needle = platform_get_env("PIGUI_DELTEST");
  int32_t i, j, n = 0;
  (void)timer;
  if (needle == NULL) return RET_REMOVE;
  sel_clear();
  s_sel_mode = TRUE;
  for (i = 0; i < a.catalog.n; i++) {
    project_t* pj = a.catalog.v[i];
    if (pj == NULL) continue;
    for (j = 0; j < pj->n; j++) {
      session_info_t* sess = pj->items[j];
      if (sess != NULL && sess->path != NULL && strstr(sess->path, needle) != NULL && n < MAX_SEL) {
        s_sel[n++] = xstrdup(sess->path);
        s_sel_n = n;
      }
    }
  }
  log_debug("piGui: 删除测试：勾了 %d 个（关键字=%s）\n", (int)n, needle);
  if (n > 0) do_delete(s_sel, n);
  log_debug("piGui: 删除测试：catalog 现在 %d 个项目 / %d 个会话\n", (int)a.catalog.n,
            (int)a.catalog.total);
  TKMEM_FREE(needle);
  return RET_REMOVE;
}

static ret_t sel_test_visit(void* ctx, const void* data) {
  widget_t* w = WIDGET(data);
  const char* needle = (const char*)ctx;
  if (w->name != NULL && tk_str_eq(w->name, "srow")) {
    const char* sp = widget_get_prop_str(w, "spath", NULL);
    if (sp != NULL && strstr(sp, needle) != NULL) {
      pointer_event_t pe;
      log_debug("piGui: 多选测试：点行 %s y=%d\n", sp, w->y);
      pointer_event_init(&pe, EVT_POINTER_DOWN, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      pointer_event_init(&pe, EVT_POINTER_UP, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      return RET_STOP;
    }
  }
  return RET_OK;
}

static ret_t sel_test_timer(const timer_info_t* timer) {
  widget_t* sv = a.sv_sessions;
  char* needle = platform_get_env("PIGUI_SELTEST");
  int32_t before = 0;
  int32_t after = 0;
  (void)timer;
  if (needle == NULL) return RET_REMOVE;
  if (sv == NULL) {
    TKMEM_FREE(needle); /* env_get 返新串，早退也要释放 */
    return RET_REMOVE;
  }
  s_sel_mode = TRUE; /* 多选模式里点行 = 勾选，不是打开会话 */
  scroll_view_set_offset(sv, 0, 400);
  before = (int32_t)SCROLL_VIEW(sv)->yoffset;
  widget_foreach(sv, sel_test_visit, (void*)needle);
  after = (int32_t)SCROLL_VIEW(sv)->yoffset;
  log_debug("piGui: 多选测试 yoff %d -> %d（虚拟高=%d 勾了=%d）\n", before, after,
            (int32_t)SCROLL_VIEW(sv)->virtual_h, (int)s_sel_n);
  TKMEM_FREE(needle);
  return RET_REMOVE;
}

/* 开发用：PIGUI_CLICK_TEXT=子串（默认 13 秒后）按标题点会话行
 * （验证"点回正在后台跑的会话 = 接回它自己的进程"） */
static char s_test_click_text[128] = {0};

static ret_t click_text_visit(void* ctx, const void* data) {
  widget_t* w = WIDGET(data);
  const char* needle = (const char*)ctx;
  if (w->name != NULL && tk_str_eq(w->name, "srow")) {
    widget_t* lb = widget_get_child(w, 0);
    char txt[256] = {0};
    const char* sp = widget_get_prop_str(w, "spath", NULL);
    if (lb != NULL) widget_get_text_utf8(lb, txt, sizeof(txt));
    if (platform_env_get_bool("PIGUI_ROWS"))
      log_debug("piGui: 测试找标题：孩子=%s 文本=[%s] 路径=%s\n", lb == NULL ? "(无)" : lb->name, txt,
                sp == NULL ? "?" : sp);
    /* 也按会话文件路径匹：环境变量递中文会被系统码页弄乱（PowerShell/GBK），
       测试脚本拿 ASCII 路径子串（如 2026-12-07T12-05）点行更靠谱。 */
    if (sp != NULL && strstr(sp, needle) != NULL) {
      pointer_event_t pe;
      log_debug("piGui: 测试按路径点击：%s\n", sp);
      pointer_event_init(&pe, EVT_POINTER_DOWN, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      pointer_event_init(&pe, EVT_POINTER_UP, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      return RET_STOP;
    }
    if (txt[0] != '\0' && strstr(txt, needle) != NULL) {
      pointer_event_t pe;
      log_debug("piGui: 测试按标题点击：%s\n", txt);
      pointer_event_init(&pe, EVT_POINTER_DOWN, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      pointer_event_init(&pe, EVT_POINTER_UP, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      return RET_STOP;
    }
  }
  return RET_OK;
}

static int32_t s_test_click_b = -1; /* PIGUI_CLICK2 用（第二个点击） */

static ret_t click2_test_timer(const timer_info_t* timer) {
  if (a.sv_sessions != NULL && (s_test_click_b >= 0 || s_test_click_text[0] != '\0')) {
    if (s_test_click_text[0] != '\0') {
      widget_foreach(a.sv_sessions, click_text_visit, s_test_click_text);
      s_test_click_text[0] = '\0';
    } else {
      int32_t idx = s_test_click_b;
      log_debug("piGui: 测试第二次点击 idx=%d\n", idx);
      widget_foreach(a.sv_sessions, click_test_cb, &idx);
      s_test_click_b = -1;
    }
  }
  (void)timer;
  return RET_REMOVE;
}

/* 开发用：PIGUI_CLICK_MANY=2,3,5,7,9 每 4 秒按编号点一个会话行（压进程池） */
static int32_t s_many[16];
static int32_t s_many_n = 0;
static int32_t s_many_i = 0;

static ret_t click_many_timer(const timer_info_t* timer) {
  if (s_many_i < s_many_n && a.sv_sessions != NULL) {
    int32_t idx = s_many[s_many_i++];
    log_debug("piGui: 测试连点 %d/%d idx=%d\n", s_many_i, s_many_n, idx);
    widget_foreach(a.sv_sessions, click_test_cb, &idx);
    return RET_REPEAT;
  }
  log_debug("piGui: 连点结束，活着的进程数=%d\n", (int)worker_alive_count());
  fflush(stdout);
  (void)timer;
  return RET_REMOVE;
}

static ret_t click_test_timer(const timer_info_t* timer) {
  if (s_test_click >= 0 && a.sv_sessions != NULL) {
    int32_t idx = s_test_click;
    widget_foreach(a.sv_sessions, click_test_cb, &idx);
    s_test_click = -1;
  }
  (void)timer;
  return RET_REMOVE;
}

/* 开发用：PIGUI_CLICK_PLUS=N 或 "0,1,0"：隔 PIGUI_CLICK_PLUS_MS（默认 2.5s）点一个项目行右边的「+」
 * （从窗口层发按下/抬起，走完整命中测试：子按钮拿到事件、list_item 不会顺手折叠） */
static int32_t s_plus[16];
static int32_t s_plus_n = 0;
static int32_t s_plus_i = 0;

static ret_t click_plus_visit(void* ctx, const void* data) {
  widget_t* w = WIDGET(data);
  int32_t* idx = (int32_t*)ctx;
  if (w->name != NULL && tk_str_eq(w->name, "pnew")) {
    if (*idx <= 0) {
      widget_t* row = w->parent;
      widget_t* root = a.win;
      if (row != NULL && root != NULL) {
        pointer_event_t pe;
        point_t p = {w->w / 2, w->h / 2};
        widget_to_global(w, &p); /* 指针事件的坐标在顶层（窗口）空间 */
        log_debug("piGui: 测试点项目行「+」 x=%d y=%d\n", p.x, p.y);
        pointer_event_init(&pe, EVT_POINTER_DOWN, root, p.x, p.y);
        pe.pressed = TRUE;
        widget_on_pointer_down(root, &pe);
        pointer_event_init(&pe, EVT_POINTER_UP, root, p.x, p.y);
        pe.pressed = TRUE;
        widget_on_pointer_up(root, &pe);
      }
      return RET_STOP;
    }
    (*idx)--;
  }
  return RET_OK;
}

static ret_t click_plus_test_timer(const timer_info_t* timer) {
  if (s_plus_i < s_plus_n && a.sv_sessions != NULL) {
    int32_t idx = s_plus[s_plus_i++];
    log_debug("piGui: 测试点「+」 %d/%d idx=%d 活进程=%d\n", s_plus_i, s_plus_n, idx,
              (int)worker_alive_count());
    widget_foreach(a.sv_sessions, click_plus_visit, &idx);
    return RET_REPEAT;
  }
  (void)timer;
  return RET_REMOVE;
}

/* 开发用：PIGUI_PICK=1 自动按「打开」（弹选文件夹框）。原生模态框会停住主循环，
 * 所以只能外部（SendKeys / 鼠标）把它关掉，适合同时截图看框子。 */
static ret_t pick_test_timer(const timer_info_t* timer) {
  (void)timer;
  log_debug("piGui: 测试：弹选文件夹框\n");
  on_btn_folder(NULL, NULL);
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (send2/click/del/sel/pick 一族自动钩子) */

/* （PIGUI_POS 控件树打印不是自动操作，不隔离） */

/* 开发用：PIGUI_POS=1 打控件树（名字/类型/中心坐标），坐标就是 --clickwin 能用的那种。
 * 用真鼠标测的时候不用猜位置（侧栏行是动态建的，只能这样拿）。 */
/* 文案也带上（测的时候要靠文案认出是哪一行 —— 侧栏行、菜单项都没有名字）；
 * 只截前 60 字节，并且别把一个 UTF-8 字符切一半。 */
static void pos_text(widget_t* w, char* out, size_t size) {
  char raw[256];
  size_t i, n;
  out[0] = '\0';
  if (w == NULL) return;
  raw[0] = '\0';
  widget_get_text_utf8(w, raw, sizeof(raw));
  n = strlen(raw);
  if (n == 0) return;
  if (n > 60) {
    n = 60;
    while (n > 0 && ((unsigned char)raw[n - 1] & 0xC0) == 0x80) n--; /* 砍掉断开的续字节 */
    if (n > 0 && (unsigned char)raw[n - 1] >= 0xC0) n--;             /* 还有半个头字节也砍掉 */
  }
  for (i = 0; i < n && i + 1 < size; i++) out[i] = (raw[i] == '\n' || raw[i] == '\r') ? ' ' : raw[i];
  out[i] = '\0';
}

static ret_t pos_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  point_t p;
  char txt[80];
  (void)ctx;
  if (w == NULL || !w->visible) return RET_OK;
  p.x = w->w / 2;
  p.y = w->h / 2;
  widget_to_global(w, &p);
  pos_text(w, txt, sizeof(txt));
  log_debug("piGui: 位置 %s type=%s 中心=%d,%d 尺=%dx%d 可见=%d%s%s\n", w->name == NULL ? "?" : w->name,
            (w->vt != NULL && w->vt->type != NULL) ? w->vt->type : "?", p.x, p.y, w->w, w->h,
            (int)w->visible, txt[0] == '\0' ? "" : " text=", txt);
  return RET_OK;
}

static ret_t pos_test_timer(const timer_info_t* timer) {
  (void)timer;
  if (a.win != NULL) {
    log_debug("piGui: 测试：打控件树位置\n");
    widget_foreach(a.win, pos_visit, NULL);
  }
  /* PIGUI_POSLOOP=1 就一直打（两秒一遍）：界面上多了/挪了东西（多选那条、右键菜单）
     也能拿到新坐标，测的时候不用猜。 */
  return platform_env_get_bool("PIGUI_POSLOOP") ? RET_REPEAT : RET_REMOVE;
}

/* 开发用：弹窗也打一遍位（--clickwin 可以直接拿这些坐标点） */
static ret_t pos_dlg_timer(const timer_info_t* timer) {
  widget_t* dlg = timer == NULL ? NULL : (widget_t*)timer->ctx;
  if (dlg != NULL) {
    log_debug("piGui: 测试：打弹窗控件树位置 %s\n", dlg->name == NULL ? "?" : dlg->name);
    widget_foreach(dlg, pos_visit, NULL);
  }
  return RET_REMOVE;
}

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_LANG_PICK=xx 几秒后换成那门语言（走与点列表项同一条路，不存盘） */
static ret_t lang_pick_test_timer(const timer_info_t* timer) {
  char* code = platform_get_env("PIGUI_LANG_PICK");
  (void)timer;
  if (code == NULL || code[0] == '\0') return RET_REMOVE;
  log_debug("piGui: 测试：换语言 %s\n", code);
  if (i18n_set_lang(code)) {
    i18n_refresh_ui();
  } else {
    log_warn("piGui: 测试：换语言 %s 没换成\n", code);
  }
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (lang_pick) */

static void app_mark_chat_dirty_hook(void) {
  mark_chat_dirty();
}

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_TOP=1 几秒后把聊天区滚到顶，验证“自动加载更早消息” */
static ret_t scroll_top_test_timer(const timer_info_t* timer) {
  if (a.sv_chat != NULL) {
    log_debug("piGui: 测试：滚到顶\n");
    scroll_view_set_offset(a.sv_chat, 0, 0);
    a.chat.follow = FALSE; /* 真实滚轮滚动会走 EVT_SCROLL 更新 follow，这里模拟一下 */
  }
  (void)timer;
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (scroll_top) */

/* on_jump_click 已合并进 on_jump_to_bottom（cache_layout_widgets 里统一绑） */

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_ZOOM=N 从 3s 起每 1.2s 缩放一次，方叫一正一负来回切，用于复现即时缩放问题 */
static int32_t s_test_zoom_left = 0;
static int32_t s_test_zoom_sign = 1;

/* 开发用：PIGUI_ZOOM_AT=<百分数> 在 2.5s 后把用户倍数一次到位，用来核对“运行时字号真的变了没” */
static int32_t s_test_zoom_at = 0;

static ret_t zoom_at_timer(const timer_info_t* timer) {
  int32_t pct = s_test_zoom_at;
  int32_t cur = (int32_t)(s_user_zoom * 100.0f + 0.5f);
  float delta = (pct - cur) / 100.0f;
  if (delta != 0) scale_zoom(delta);
  scale_percent_write_file(100); /* 测完恢复默认，别污染环境 */
  (void)timer;
  return RET_REMOVE;
}

static ret_t zoom_test_timer(const timer_info_t* timer) {
  if (s_test_zoom_left > 0) {
    float before = s_user_zoom;
    /* 整个区间来回扫（和真人一直按 Ctrl+= 到底再往回一样），不是 1.0/1.1 来回切 */
    scale_zoom(0.1f * s_test_zoom_sign);
    if (s_user_zoom == before) s_test_zoom_sign = -s_test_zoom_sign;
    s_test_zoom_left--;
    if (s_test_zoom_left == 0) scale_percent_write_file(100); /* 测完把设置恢复，别污染环境 */
    return RET_REPEAT;
  }
  (void)timer;
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (zoom) */

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：测试准备关窗时，往 PIGUI_QUIT_TRIGGER 指向的文件写点东西，
 * 定时器看到后走真实关窗事件 EVT_REQUEST_QUIT_APP（验证退出保留服务提示）。 */
static char s_quit_trigger_fired = 0;
static ret_t quit_trigger_timer(const timer_info_t* timer) {
  char* p = platform_get_env("PIGUI_QUIT_TRIGGER");
  bool_t exists = FALSE;
  (void)timer;
  if (p == NULL || p[0] == '\0') {
    TKMEM_FREE(p);
    return RET_REMOVE;
  }
  exists = path_exists(p);
  TKMEM_FREE(p);
  if (!exists) return RET_REPEAT;
  if (s_quit_trigger_fired) return RET_REMOVE;
  s_quit_trigger_fired = 1;
  {
    event_t e = event_init(EVT_REQUEST_QUIT_APP, NULL);
    widget_dispatch(window_manager(), &e);
  }
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (quit trigger) */
