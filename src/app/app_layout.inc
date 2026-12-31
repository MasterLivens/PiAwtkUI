/* 快捷键、滚动条、主窗口自适应布局、定时泵、DPI/字号缩放与对话框排版 */
static ret_t on_key_shortcut(void* ctx, event_t* e) {
  key_event_t* evt = key_event_cast(e);
  (void)ctx;
  if (evt == NULL) return RET_OK;
  if (platform_env_get_bool("PIGUI_KEYDEBUG"))
    log_debug("piGui: 按键(窗口) key=%d ctrl=%d shift=%d alt=%d\n", evt->key, evt->ctrl, evt->shift,
              evt->alt);
  s_mod_ctrl = evt->ctrl;
  s_mod_shift = evt->shift; /* 鼠标点的时候要看这两个（pointer 事件不带） */
  if (evt->alt && !evt->ctrl && evt->key == TK_KEY_q) {
    if (queue_undo_withdraw()) return RET_STOP;
    return RET_OK;
  }
  if (evt->alt && !evt->ctrl && evt->key == TK_KEY_i) {
    if (queue_undo_promote()) return RET_STOP;
    return RET_OK;
  }
  if (evt->ctrl && !evt->alt) {
    /* 缩放快捷键不限制 Shift（美式键盘 Ctrl++ 即 Ctrl+Shift+=） */
    switch (evt->key) {
      case TK_KEY_EQUAL:
      case TK_KEY_PLUS:
        scale_zoom(0.1f);
        return RET_STOP;
      case TK_KEY_MINUS:
        scale_zoom(-0.1f);
        return RET_STOP;
      case TK_KEY_0:
        scale_reset();
        return RET_STOP;
      default:
        break;
    }
  }
  if (evt->ctrl && !evt->alt && !evt->shift) {
    bool_t typing = ui_is_typing();
    if (platform_env_get_bool("PIGUI_KEYDEBUG")) {
      widget_t* t = ui_focus_widget();
      log_debug("piGui: Ctrl+键 时焦点=%s / %s 打字中=%d\n", t == NULL ? "-" : widget_get_type(t),
                t == NULL ? "-" : t->name, (int)typing);
    }
    switch (evt->key) {
      case TK_KEY_n:
        /* 在输入框/过滤框打字时不截胡快捷键，避免打字或误触时突然清屏新建会话 */
        if (!typing) {
          new_chat();
          return RET_STOP;
        }
        break;
      case TK_KEY_o:
        if (!typing) {
          add_folder_start();
          return RET_STOP;
        }
        break;
      case TK_KEY_k:
        if (!typing && pi_is_alive(a.pi)) {
          pi_send_simple(a.pi, "compact");
          return RET_STOP;
        }
        break;
      case TK_KEY_r:
        if (!typing) {
          catalog_rescan();
          return RET_STOP;
        }
        break;
      case TK_KEY_z:
        /* 仅在非打字状态下用 Ctrl+Z 撤销会话删除，避免劫持输入框里的文本撤回 */
        if (!typing && s_undo_n > 0) {
          log_debug("piGui: Ctrl+Z 撤销刚才的删除（%d 个）\n", (int)s_undo_n);
          undo_last_delete();
          return RET_STOP;
        }
        return RET_OK;
      case TK_KEY_a:
        if (!typing) {
          char** list = NULL;
          int32_t n = sel_ordered_paths(&list, MAX_SEL), i;
          s_sel_mode = TRUE;
          for (i = 0; i < n; i++) sel_add(list[i]);
          TKMEM_FREE(list);
          log_debug("piGui: Ctrl+A 全选（%d 个）\n", (int)s_sel_n);
          sel_refresh();
          return RET_STOP;
        }
        break;
      case TK_KEY_c:
        /* 聊天区有选区才接管：焦点在输入框/过滤框时让 mledit/edit 自己复制它自己的选区 */
        if (!typing && chat_has_selection(&a.chat)) {
          if (chat_copy_selection(&a.chat)) {
            log_debug("piGui: Ctrl+C 已复制聊天选区\n");
            state_flash(TR("Copied to clipboard"));
          }
          return RET_STOP;
        }
        break;
      default:
        break;
    }
    return RET_OK;
  }

  /* 没摁 Ctrl 的列表键盘：Esc 退多选、Del 删、↑↓ 走焦点行。
     勾选/多选只靠鼠标（点复选框、Ctrl+点、Shift+点、右键菜单「多选…」）——
     空格不当多选开关：在列表里按下空格却把一整列变成勾选态，误触了还不知道怎么退。
     在输入框/过滤框里打字时不抢这些键。 */
  if (ui_is_typing()) return RET_OK;
  switch (evt->key) {
    case TK_KEY_ESCAPE:
      if (s_sel_mode) {
        log_debug("piGui: Esc：退出多选\n");
        s_sel_mode = FALSE;
        sel_clear();
        sel_refresh();
        return RET_STOP;
      }
      if (s_wUndo != NULL && s_wUndo->visible) {
        undo_bar_hide();
        return RET_STOP;
      }
      if (chat_has_selection(&a.chat)) {
        log_debug("piGui: Esc：清掉聊天区选区\n");
        chat_clear_selection();
        if (a.sv_chat != NULL) widget_invalidate_force(a.sv_chat, NULL);
        return RET_STOP;
      }
      return RET_OK;
    case TK_KEY_DELETE:
      /* 仅多选模式或焦点明确在会话行/会话列表本身（非项目头/按钮）时才允许 Delete 删会话，
       * 且键盘删除一律弹确认防误删。 */
      if (s_sel_mode && s_sel_n > 0) {
        log_debug("piGui: Del：删所勾选 %d 个\n", (int)s_sel_n);
        ask_delete(s_sel, s_sel_n);
        return RET_STOP;
      }
      {
        widget_t* t = ui_focus_widget();
        const char* target_path = NULL;
        bool_t on_non_session_row = FALSE;
        while (t != NULL) {
          if (t->name != NULL) {
            if (tk_str_eq(t->name, "srow")) {
              const char* sp = widget_get_prop_str(t, "spath", NULL);
              target_path = (sp != NULL && sp[0] != '\0') ? sp : s_focus_path;
              break;
            }
            if (tk_str_eq(t->name, "prow") || tk_str_eq(t->name, "pnew") ||
                tk_str_eq(t->name, "phost_row") || tk_str_eq(t->name, "sec_local") ||
                tk_str_eq(t->name, "sec_remote")) {
              on_non_session_row = TRUE;
              break;
            }
          }
          if (t == a.sv_sessions && !on_non_session_row && s_focus_path[0] != '\0') {
            target_path = s_focus_path;
            break;
          }
          t = t->parent;
        }
        if (target_path != NULL && target_path[0] != '\0') {
          char* one[1];
          one[0] = (char*)target_path;
          log_debug("piGui: Del：确认删焦点行 %s\n", target_path);
          ask_delete(one, 1);
          return RET_STOP;
        }
      }
      return RET_OK;
    case TK_KEY_F2:
      if (s_focus_path[0] != '\0') {
        rename_session_open(s_focus_path);
        return RET_STOP;
      }
      return RET_OK;
    case TK_KEY_UP:
    case TK_KEY_DOWN:
      focus_row_move(evt->key == TK_KEY_DOWN ? 1 : -1);
      return RET_OK;
    default:
      break;
  }
  return RET_OK;
}

/* 抬键也要镜像修饰键：松开 Ctrl 后掩码里就没它了，不然 Ctrl+点会一直有 Ctrl */
static ret_t on_key_mod(void* ctx, event_t* e) {
  key_event_t* evt = key_event_cast(e);
  (void)ctx;
  if (evt == NULL) return RET_OK;
  s_mod_ctrl = evt->ctrl;
  s_mod_shift = evt->shift;
  return RET_OK;
}

/* 窗口去后台了（Alt+Tab 走）修饰键可能是错的：清掉 */
static ret_t on_win_bg(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_mod_ctrl = FALSE;
  s_mod_shift = FALSE;
  return RET_OK;
}

/* 界面上正在打字吗（输入框/过滤框）：在打字就别抢方向键/Delete */
/* “正在打字”看哪个控件在接文字：IME 目标（点输入框只会设它，不会设 key_target）。
   光看 a.win->key_target 会错：实测点在输入框上，key_target 是个 view，
   于是“在框里 Ctrl+A”被当成“全选会话”。 */
static widget_t* ui_focus_widget(void) {
  input_method_t* im = input_method();
  widget_t* t = (im != NULL) ? im->widget : NULL;
  if (t == NULL && a.win != NULL) t = a.win->key_target;
  return t;
}

static bool_t ui_is_typing(void) {
  widget_t* t = ui_focus_widget();
  const char* type;
  if (t == NULL) return FALSE;
  if (t == a.input) return TRUE;
  /* 输入框之外还可能落在别的可打字控件上（过滤框、下拉框里的编辑区）：
     那些地方 Ctrl+A/C 这类键得留给控件自己，不然“在框里全选”会变成“全选会话”。 */
  type = widget_get_type(t);
  if (type != NULL && (tk_str_eq(type, WIDGET_TYPE_EDIT) || tk_str_eq(type, WIDGET_TYPE_MLEDIT) ||
                       tk_str_eq(type, WIDGET_TYPE_EDIT_EX) ||
                       tk_str_eq(type, WIDGET_TYPE_COMBO_BOX) ||
                       tk_str_eq(type, WIDGET_TYPE_COMBO_BOX_EX) ||
                       tk_str_eq(type, WIDGET_TYPE_SPIN_BOX))) {
    return TRUE;
  }
  return FALSE;
}

/* ↑↓ 移动焦点行（不需要控件焦点：窗口层接键，自己记路径） */
static void focus_row_move(int32_t dir) {
  char** list = NULL;
  int32_t n = sel_ordered_paths(&list, MAX_SEL * 4), i, at = -1;
  if (n <= 0) return;
  for (i = 0; i < n; i++) {
    if (list[i] != NULL && path_same(list[i], s_focus_path)) at = i;
  }
  if (at < 0) at = dir > 0 ? -1 : 0;
  at = tk_max(0, tk_min(n - 1, at + dir));
  tk_snprintf(s_focus_path, sizeof(s_focus_path), "%s", list[at] == NULL ? "" : list[at]);
  TKMEM_FREE(list);
  log_debug("piGui: 焦点行 -> %s\n", s_focus_path);
  refresh_sidebar_now();
}

#if 1 /* 只在 PIGUI_WHEEL_DEBUG=1 时才注册，留着方便查滚轮问题 */
static ret_t on_wheel_debug(void* ctx, event_t* e) {
  wheel_event_t* w = (wheel_event_t*)e;
  log_debug("piGui: 滚轮事件 dy=%d x=%d y=%d target=%p\n", w->dy, (int)w->x, (int)w->y,
            (void*)w->e.target);
  return RET_OK;
}

static ret_t on_wheel_before_debug(void* ctx, event_t* e) {
  wheel_event_t* w = (wheel_event_t*)e;
  log_debug("piGui: 到达聊天滚动视图 dy=%d x=%d y=%d\n", w->dy, (int)w->x, (int)w->y);
  return RET_OK;
}

static ret_t on_pointer_move_debug(void* ctx, event_t* e) {
  pointer_event_t* p = (pointer_event_t*)e;
  log_debug("piGui: 指针 x=%d y=%d\n", (int)p->x, (int)p->y);
  return RET_OK;
}
#endif /* PIGUI_DEBUG_BUILD */

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_WHEEL=N 从 3s 起每 400ms 往窗口管理器注入一个滚轮事件（先上后下交替），
 * 走的是和真实滚轮一样的路由（window_manager_dispatch_input_event），
 * 用来验证 scroll_bar / 滚动视图那条链路，不依赖系统前台。 */
static int32_t s_test_wheel_left = 0;
static int32_t s_test_wheel_dir = -1;

static ret_t wheel_test_timer(const timer_info_t* timer) {
  wheel_event_t evt;
  event_t* e;
  int32_t cx = 0;
  int32_t cy = 0;
  (void)timer;
  if (a.sv_chat != NULL) {
    widget_t* p = a.sv_chat;
    while (p != NULL && p != a.win) {
      cx += p->x;
      cy += p->y;
      p = p->parent;
    }
    cx += a.sv_chat->w / 2;
    cy += a.sv_chat->h / 2;
  } else {
    cx = 500;
    cy = 300;
  }
  if (s_test_wheel_left <= 0) return RET_REMOVE;
  s_test_wheel_left--;
  /* PIGUI_WHEEL_DIR=1 才向下滚（默认向上，验证“看前面的历史”） */
  {
    char* d = platform_get_env("PIGUI_WHEEL_DIR");
    if (d != NULL) {
      s_test_wheel_dir = atoi(d) > 0 ? 1 : -1;
      TKMEM_FREE(d);
    }
  }
  {
    /* 先“动一下鼠标”：input_device_status 会把滚轮事件的 x/y 改成最后一次指针位置，
     * 不先给指针事件的话滚轮会落到 (0,0) 那个控件上，测出来就是“滚轮没用”。 */
    pointer_event_t pe;
    event_t* p = pointer_event_init(&pe, EVT_POINTER_MOVE, a.win, cx, cy);
    if (p != NULL) window_manager_dispatch_input_event(window_manager(), p);
  }
  e = wheel_event_init(&evt, EVT_WHEEL, window_manager(), s_test_wheel_dir * 120);
  if (e == NULL) return RET_REMOVE;
  evt.x = cx;
  evt.y = cy;
  log_debug("piGui: 注入滚轮 dy=%d x=%d y=%d\n", evt.dy, (int)evt.x, (int)evt.y);
  window_manager_dispatch_input_event(window_manager(), e);
  log_debug("piGui: 注入后 dy=%d x=%d y=%d yoff=%d virtual=%d\n", evt.dy, (int)evt.x, (int)evt.y, a.sv_chat == NULL ? -1 : (int32_t)SCROLL_VIEW(a.sv_chat)->yoffset,
            a.sv_chat == NULL ? -1 : (int32_t)SCROLL_VIEW(a.sv_chat)->virtual_h);
  return s_test_wheel_left > 0 ? RET_REPEAT : RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (wheel 注入测试钩子) */

/* 滚轮兜底：AWTK 里滚轮是靠 scroll_bar 在父控件上注册的 EVT_WHEEL_BEFORE_CHILDREN 处理
 * （scroll_bar_m 那个 mobile 变体压根没注册），实测某些情况下事件到了滚动视图也没滚。
 * 这里自己接一层：scroll_bar 已经处理过会返回 RET_STOP，我们的处理器就不会被调到，
 * 只有它没接住时才由我们滚，避免重复滚动。 */
static ret_t on_scroll_view_wheel(void* ctx, event_t* e) {
  wheel_event_t* w = (wheel_event_t*)e;
  widget_t* sv = WIDGET(ctx);
  int32_t step = tk_max(24, (int32_t)(90 * s_scale));
  int32_t off = 0;
  int32_t max_off = 0;
  if (sv == NULL || w == NULL || w->dy == 0) return RET_OK;
  if (w->ctrl || w->alt || w->shift) return RET_OK; /* 带修饰键留给别处用 */
  max_off = tk_max(0, (int32_t)SCROLL_VIEW(sv)->virtual_h - sv->h);
  if (max_off <= 0) return RET_OK;
  off = (int32_t)SCROLL_VIEW(sv)->yoffset;
  off += (w->dy > 0 ? -step : step);
  off = tk_max(0, tk_min(off, max_off));
  if (off == (int32_t)SCROLL_VIEW(sv)->yoffset) return RET_STOP; /* 到头了，别再冒泡 */
  log_debug("piGui: 滚轮兜底 dy=%d -> yoff=%d/%d\n", w->dy, off, max_off);
  scroll_view_set_offset(sv, 0, off);
  if (sv == a.sv_chat) chat_follow_note(); /* 往上滚了就别再自动跟底部（滑块由 EVT_PAGE_CHANGING 补） */
  return RET_STOP;
}

static ret_t on_chat_scroll(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  chat_follow_note(); /* 拖内容滚的那条路：EVT_SCROLL 会发，跟追底部一起更新 */
  log_debug("piGui: 滚动 yoff=%d total=%d follow=%d\n", (int32_t)SCROLL_VIEW(a.sv_chat)->yoffset,
            a.chat.total_h, (int)a.chat.follow);
  return RET_OK;
}

/* AWTK 的 x/y 表达式只支持 c/m/r/b 与绝对值，不支持 "r-76" 这类偏移；
 * 主窗口的动态布局统一在这里按当前窗口尺寸算。 */
/* 左侧竖栏的宽：那四个都是通用图标（不写字），所以不用跟着语言拉长。 */
#define RAIL_W ((int32_t)(52 * app_scale()))
#define HEADER_H ((int32_t)(50 * app_scale()))
#define COMPOSER_H ((int32_t)(128 * app_scale()))
#define PAD_X ((int32_t)(24 * app_scale()))

static widget_t* s_wRail = NULL;
static widget_t* s_wContent = NULL;
static widget_t* s_wHeader = NULL;
static widget_t* s_btnAbout = NULL;
static widget_t* s_edFilter = NULL;
static widget_t* s_lbJump = NULL;
static void pin_move_resize(widget_t* w, xy_t x, xy_t y, wh_t width, wh_t height);
static widget_t* s_btnFolder = NULL;
static widget_t* s_btnRefresh = NULL;
static widget_t* s_btnLang = NULL;
static widget_t* s_btnRemote = NULL;
static widget_t* s_btnGroup = NULL;
static widget_t* s_lbSideTitle = NULL;
static widget_t* s_wSideFootSep = NULL;

/* 未打开会话时的居中空态浮层（对齐新设计稿：图标盒 + 标题 + 副标题 + 两个动作按钮） */
static widget_t* s_wEmpty = NULL;
static widget_t* s_wEmptyIcon = NULL;
static widget_t* s_lbEmptyTitle = NULL;
static widget_t* s_lbEmptySub = NULL;
static widget_t* s_btnEmptyFolder = NULL;
static widget_t* s_btnEmptyRescan = NULL;

static ret_t on_empty_open_folder(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  add_folder_start();
  return RET_STOP;
}

static ret_t on_empty_rescan(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  catalog_rescan();
  remote_catalog_refresh_async();
  return RET_STOP;
}

static void empty_state_ensure(void) {
  if (s_wEmpty != NULL || s_wContent == NULL) return;
  s_wEmpty = view_create(s_wContent, 0, HEADER_H, SC(420), SC(240));
  if (s_wEmpty == NULL) return;
  widget_set_name(s_wEmpty, "empty_state");
  s_wEmptyIcon = view_create(s_wEmpty, 0, 0, SC(52), SC(52));
  if (s_wEmptyIcon != NULL) {
    widget_set_name(s_wEmptyIcon, "empty_icon");
    widget_use_style(s_wEmptyIcon, "empty_icon_box");
    widget_set_sensitive(s_wEmptyIcon, FALSE);
    widget_on(s_wEmptyIcon, EVT_AFTER_PAINT, on_empty_icon_paint, NULL);
  }
  s_lbEmptyTitle = label_create(s_wEmpty, 0, 0, SC(320), SC(30));
  if (s_lbEmptyTitle != NULL) {
    widget_set_name(s_lbEmptyTitle, "lb_empty_title");
    widget_use_style(s_lbEmptyTitle, "empty_title");
    widget_set_sensitive(s_lbEmptyTitle, FALSE);
    widget_set_text_utf8(s_lbEmptyTitle, TR("No session open"));
  }
  s_lbEmptySub = label_create(s_wEmpty, 0, 0, SC(420), SC(24));
  if (s_lbEmptySub != NULL) {
    widget_set_name(s_lbEmptySub, "lb_empty_sub");
    widget_use_style(s_lbEmptySub, "empty_sub");
    widget_set_sensitive(s_lbEmptySub, FALSE);
    widget_set_text_utf8(
        s_lbEmptySub,
        TR("Select a project folder from the left sidebar to start, or rescan sessions."));
  }
  s_btnEmptyFolder = button_create(s_wEmpty, 0, 0, SC(124), SC(36));
  if (s_btnEmptyFolder != NULL) {
    widget_set_name(s_btnEmptyFolder, "btn_empty_folder");
    widget_use_style(s_btnEmptyFolder, "empty_btn");
    widget_set_prop_bool(s_btnEmptyFolder, WIDGET_PROP_FOCUSABLE, FALSE);
    widget_set_text_utf8(s_btnEmptyFolder, TR("Open Folder"));
    widget_on(s_btnEmptyFolder, EVT_CLICK, on_empty_open_folder, NULL);
  }
  s_btnEmptyRescan = button_create(s_wEmpty, 0, 0, SC(148), SC(36));
  if (s_btnEmptyRescan != NULL) {
    widget_set_name(s_btnEmptyRescan, "btn_empty_rescan");
    widget_use_style(s_btnEmptyRescan, "empty_btn");
    widget_set_prop_bool(s_btnEmptyRescan, WIDGET_PROP_FOCUSABLE, FALSE);
    widget_set_text_utf8(s_btnEmptyRescan, TR("Rescan Sessions"));
    widget_on(s_btnEmptyRescan, EVT_CLICK, on_empty_rescan, NULL);
  }
  widget_set_visible(s_wEmpty, FALSE);
  widget_set_sensitive(s_wEmpty, FALSE);
  style_scale_apply_tree(s_wEmpty);
}

static void empty_state_layout(void) {
  int32_t ew, eh, ex, ey;
  int32_t box_sz, b1w, b2w, bh, gap, bx;
  if (s_wEmpty == NULL || a.sv_chat == NULL) return;
  ew = tk_min(SC(520), tk_max(SC(260), a.sv_chat->w - SC(48)));
  eh = SC(210);
  ex = a.sv_chat->x + tk_max(0, (a.sv_chat->w - ew) / 2);
  ey = a.sv_chat->y + tk_max(SC(12), (a.sv_chat->h - eh) / 2 - SC(10));
  widget_move_resize(s_wEmpty, ex, ey, ew, eh);
  box_sz = SC(52);
  if (s_wEmptyIcon != NULL)
    widget_move_resize(s_wEmptyIcon, (ew - box_sz) / 2, SC(4), box_sz, box_sz);
  if (s_lbEmptyTitle != NULL)
    widget_move_resize(s_lbEmptyTitle, 0, SC(68), ew, SC(30));
  if (s_lbEmptySub != NULL)
    widget_move_resize(s_lbEmptySub, 0, SC(102), ew, SC(36));
  bh = SC(36);
  gap = SC(12);
  b1w = btn_pref_w(s_btnEmptyFolder, SC(112));
  b2w = btn_pref_w(s_btnEmptyRescan, SC(136));
  if (b1w + gap + b2w > ew) {
    b1w = tk_max(SC(80), (ew - gap) / 2);
    b2w = b1w;
  }
  bx = (ew - (b1w + gap + b2w)) / 2;
  if (s_btnEmptyFolder != NULL) widget_move_resize(s_btnEmptyFolder, bx, SC(150), b1w, bh);
  if (s_btnEmptyRescan != NULL)
    widget_move_resize(s_btnEmptyRescan, bx + b1w + gap, SC(150), b2w, bh);
}

static void empty_state_sync(void) {
  bool_t show = (a.cwd == NULL && a.tr.n == 0 &&
                 (s_wInstallBar == NULL || !s_wInstallBar->visible))
                    ? TRUE
                    : FALSE;
  if (show) empty_state_ensure();
  if (s_wEmpty == NULL) return;
  if (s_lbEmptyTitle != NULL) widget_set_text_utf8(s_lbEmptyTitle, TR("No session open"));
  if (s_lbEmptySub != NULL)
    widget_set_text_utf8(
        s_lbEmptySub,
        TR("Select a project folder from the left sidebar to start, or rescan sessions."));
  if (s_btnEmptyFolder != NULL) widget_set_text_utf8(s_btnEmptyFolder, TR("Open Folder"));
  if (s_btnEmptyRescan != NULL) widget_set_text_utf8(s_btnEmptyRescan, TR("Rescan Sessions"));
  widget_set_visible(s_wEmpty, show);
  widget_set_sensitive(s_wEmpty, show);
  if (show) {
    empty_state_layout();
    widget_invalidate_force(s_wEmpty, NULL);
  }
}

static void layout_header_widgets(void) {
  int32_t cw, pill_h, pill_y, right_x, proj_w, sess_x, sess_w;
  if (s_wHeader == NULL) return;
  cw = s_wHeader->w;
  if (cw <= 0) return;
  pill_h = SC(26);
  pill_y = (HEADER_H - pill_h) / 2;
  right_x = cw - PAD_X;

  if (a.lb_state != NULL) {
    int32_t sw = tk_min(SC(200), btn_pref_w(a.lb_state, SC(88)));
    right_x -= sw;
    pin_move_resize(a.lb_state, right_x, pill_y, sw, pill_h);
    right_x -= SC(8);
  }
  if (a.lb_total != NULL && a.lb_total->visible) {
    int32_t tw = tk_min(SC(150), btn_pref_w(a.lb_total, SC(86)));
    if (right_x - tw > SC(260)) {
      right_x -= tw;
      pin_move_resize(a.lb_total, right_x, pill_y, tw, pill_h);
      right_x -= SC(8);
    } else {
      widget_set_visible(a.lb_total, FALSE);
    }
  }
  if (a.lb_usage != NULL && a.lb_usage->visible) {
    int32_t uw = tk_min(SC(240), btn_pref_w(a.lb_usage, SC(120)));
    if (right_x - uw > SC(220)) {
      right_x -= uw;
      pin_move_resize(a.lb_usage, right_x, pill_y, uw, pill_h);
      right_x -= SC(10);
    } else {
      widget_set_visible(a.lb_usage, FALSE);
    }
  }

  proj_w = SC(140);
  if (a.lb_project != NULL) {
    const wchar_t* ws = widget_get_text(a.lb_project);
    if (ws != NULL && ws[0] != 0) {
      if (a.lb_project->need_update_style) widget_update_style(a.lb_project);
      proj_w = (int32_t)(widget_measure_text(a.lb_project, ws) + SC(8) + 0.5f);
    }
    proj_w = tk_max(SC(64), tk_min(SC(220), proj_w));
    if (proj_w > right_x - SC(24)) proj_w = tk_max(SC(40), right_x - SC(24));
    pin_move_resize(a.lb_project, SC(20), 0, proj_w, HEADER_H);
  }
  sess_x = SC(20) + proj_w + SC(6);
  sess_w = tk_max(SC(40), right_x - sess_x - SC(6));
  if (a.lb_session != NULL) {
    widget_set_style_str(a.lb_session, "normal:text_align_v", "middle");
    pin_move_resize(a.lb_session, sess_x, 0, sess_w, HEADER_H);
  }
  if (s_wSidebar != NULL && a.lb_side_remote != NULL && a.lb_side_remote->visible) {
    int32_t rw = tk_min(SC(144), btn_pref_w(a.lb_side_remote, SC(88)));
    int32_t rx = s_wSidebar->w - SC(14) - rw;
    pin_move_resize(a.lb_side_remote, rx, SC(13), rw, SC(22));
  }
}

static void cache_layout_widgets(void) {
  if (a.win == NULL) return;
  s_wRail = widget_lookup(a.win, "rail", TRUE);
  s_wSidebar = widget_lookup(a.win, "sidebar", TRUE);
  s_wContent = widget_lookup(a.win, "content", TRUE);
  s_wHeader = widget_lookup(a.win, "header", TRUE);
  s_wComposer = widget_lookup(a.win, "composer", TRUE);
  s_btnAbout = widget_lookup(a.win, "btn_about", TRUE);
  s_btnFolder = widget_lookup(a.win, "btn_folder", TRUE);
  s_btnRefresh = widget_lookup(a.win, "btn_refresh", TRUE);
  s_btnLang = widget_lookup(a.win, "btn_lang", TRUE);
  s_btnRemote = widget_lookup(a.win, "btn_remote", TRUE);
  s_btnGroup = widget_lookup(a.win, "btn_group", TRUE);
  s_lbSideTitle = widget_lookup(a.win, "lb_side_title", TRUE);
  s_wSideFootSep = widget_lookup(a.win, "side_foot_sep", TRUE);
  s_edFilter = widget_lookup(a.win, "filter", TRUE);
  if (a.sv_sessions != NULL) {
    /* 右键侧栏空白处 = 一个通用菜单（进多选 / 删选中的） */
    widget_on(a.sv_sessions, EVT_CONTEXT_MENU, on_side_context, NULL);
  }
  s_btnStop = widget_lookup(a.win, "btn_stop", TRUE);
  s_btnClip = widget_lookup(a.win, "btn_clip", TRUE);
  s_btnClipX = widget_lookup(a.win, "btn_clip_x", TRUE);
  s_lbAttach = widget_lookup(a.win, "lb_attach", TRUE);
  s_lbJump = widget_lookup(a.win, "lb_jump", TRUE);
  if (s_lbJump != NULL) {
    /* 按下就响应（浮动按钮手感），抬起那发也接一次：两条路哪条先到都算。
       重复触发无害——on_jump_to_bottom 就是“滚到底 + 重新跟底”。 */
    widget_on(s_lbJump, EVT_POINTER_DOWN, on_jump_to_bottom, NULL);
    widget_on(s_lbJump, EVT_CLICK, on_jump_to_bottom, NULL);
  }
}

/* “回到底部”那颗：以前只是显示/隐藏，没人接点击，看着能点其实点了没反应。 */
static ret_t on_jump_to_bottom(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (a.sv_chat == NULL) return RET_OK;
  a.chat.follow = TRUE;
  chat_scroll_to_bottom(&(a.chat));
  update_jump_hint();
  log_debug("piGui: 点了回到底部\n");
  return RET_STOP;
}

/* 清除 main.xml 留在控件上的 self_layout，避免高分屏/缩放下 widget_layout() 把控件拍回 XML 里的固定基准像素 */
static void pin_move_resize(widget_t* w, xy_t x, xy_t y, wh_t width, wh_t height) {
  if (w == NULL) return;
  if (w->self_layout != NULL) widget_set_self_layout_params(w, "n", "n", "n", "n");
  widget_move_resize(w, x, y, width, height);
}

/* 滚动条是 XML 建的子控件，改变滚动区大小后它不会跟着走（会跑到左边把图标栏压住） */
static void relayout_scroll_bar(widget_t* sv) {
  widget_t* bar = sv_bar_of(sv);
  if (sv == NULL || bar == NULL) return;
  if (bar->parent == sv) {
    pin_move_resize(bar, sv->w - bar->w, 0, bar->w, sv->h);
  } else {
    /* 条子在 scroll_view 的父容器里：贴右边、高度跟滚动区一致 */
    pin_move_resize(bar, sv->x + sv->w - bar->w, sv->y, bar->w, sv->h);
  }
  /* 高度变了滑块尺寸也要重算（sv_sync_bar 顺带把 virtual_size 写回去） */
  sv_sync_bar(sv, (int32_t)SCROLL_VIEW(sv)->virtual_h);
}

/* ---------- 滚动条：自己接线 ----------
 * AWTK 里普通 scroll_view 和它身上的 scroll_bar 之间没有线：全库只有 list_view /
 * mledit / rich_text_view 会去 scroll_bar_set_params 并监听它的 EVT_VALUE_CHANGED。
 * 聊天区/侧栅那个 scroll_bar_d 因此 virtual_size 一直是 0：滑块撑满整条、拖了没反应
 * （scroll_bar.c:254/306：virtual_size 不超过控件高就算不出滑块、也不吃滚轮），能滚
 * 全靠我们自己那层 on_scroll_view_wheel。这里把线接上：
 *   · 内容或偏移一变 → sv_sync_bar 把 virtual_size 和滑块位置写回去
 *   · 拖滑块 → EVT_VALUE_CHANGED → 换算成 yoffset 写回滚动视图
 *   · 滑块自己的滚轮关掉（scroll_bar_set_wheel_scroll FALSE），滚轮只走
 *     on_scroll_view_wheel 那一层，免得一次滚轮滚两下。
 * value 域是 0..virtual_size，yoffset 域是 0..virtual_size-h，换算照 mledit
 * （mledit.c:1144 与 mledit.c:1177）：value = off*vh/(vh-h)、off = value*(vh-h)/vh。 */
static int32_t sv_wheel_step(void) {
  return tk_max(24, (int32_t)(90 * app_scale()));
}

static widget_t* sv_bar_of(widget_t* sv) {
  const char* name = NULL;
  if (sv == NULL) return NULL;
  if (sv == a.sv_chat) name = "bar_chat";
  else if (sv == a.sv_sessions) name = "bar_sessions";
  else if (sv->name != NULL && tk_str_eq(sv->name, "rf_list")) name = "bar_rf";
  if (name != NULL && sv->parent != NULL) {
    widget_t* bar = widget_child(sv->parent, name);
    if (bar != NULL) return bar;
  }
  /* 老结构（条子挂在 scroll_view 里面）还认，免得哪里没改到直接空指针 */
  return widget_lookup(sv, "scroll_bar", FALSE);
}

static void sv_sync_bar(widget_t* sv, int32_t virtual_h) {
  widget_t* bar = sv_bar_of(sv);
  int32_t vh = 0;
  int32_t off = 0;
  if (sv == NULL || bar == NULL) return;
  vh = tk_max(virtual_h, sv->h);
  scroll_bar_set_params(bar, vh, sv_wheel_step());
  if (vh <= sv->h) {
    scroll_bar_set_value_only(bar, 0);
  } else {
    off = (int32_t)SCROLL_VIEW(sv)->yoffset;
    off = tk_max(0, tk_min(off, vh - sv->h));
    scroll_bar_set_value_only(bar, (int32_t)(((int64_t)off * vh) / (vh - sv->h)));
  }
  widget_invalidate_force(bar, NULL);
}

/* 偏移一变（滚轮、拖内容、拖滑块、程序设的）就把滑块补一遍。
 * scroll_view_set_yoffset 在发这个事件前已经把 yoffset 写好了，读得到新值。 */
static ret_t on_sv_offset_changed(void* ctx, event_t* e) {
  widget_t* sv = WIDGET(ctx);
  (void)e;
  sv_sync_bar(sv, (int32_t)SCROLL_VIEW(sv)->virtual_h);
  return RET_OK;
}

/* 拖滑块 → 写回 yoffset。我们自己走的是 set_value_only（不发事件），所以不会来回打架。 */
static ret_t on_sv_bar_value(void* ctx, event_t* e) {
  widget_t* sv = WIDGET(ctx);
  widget_t* bar = (e == NULL || e->target == NULL) ? NULL : WIDGET(e->target);
  int32_t vh = 0;
  int32_t value = 0;
  int64_t off = 0;
  if (sv == NULL || bar == NULL) return RET_OK;
  vh = tk_max((int32_t)SCROLL_VIEW(sv)->virtual_h, sv->h);
  if (vh <= sv->h) return RET_OK;
  value = widget_get_value_int(bar);
  off = ((int64_t)(vh - sv->h) * (int64_t)value) / (int64_t)vh;
  off = tk_max(0, tk_min(off, (int64_t)(vh - sv->h)));
  if ((int32_t)off == (int32_t)SCROLL_VIEW(sv)->yoffset) return RET_OK;
  scroll_view_set_offset(sv, 0, (int32_t)off);
  if (platform_env_get_bool("PIGUI_DEBUG"))
    log_debug("piGui: 拖滚动条 value=%d/%d -> %s yoff=%d\n", value, vh, sv->name, (int32_t)off);
  if (sv == a.sv_chat) chat_follow_note();
  return RET_OK;
}

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_BARDRAG=0.5 八秒后把聊天滚动条的 value 设到中间（等价于用户把滑块拖到中间），
   用来验证“拖滑块 -> 滚动视图跟着走”这条路（真鼠标注入在这台机器上被安全软件挡了，点不进去）。 */
static ret_t bar_drag_test_timer(const timer_info_t* timer) {
  widget_t* bar = sv_bar_of(a.sv_chat);
  char* v = platform_get_env("PIGUI_BARDRAG");
  int32_t vh = a.sv_chat == NULL ? 0 : (int32_t)SCROLL_VIEW(a.sv_chat)->virtual_h;
  if (bar != NULL && v != NULL && vh > 0) {
    double f = atof(v);
    int32_t value = (int32_t)(vh * f);
    log_debug("piGui: 测试拖滑块：value=%d/%d\n", value, vh);
    widget_set_value_int(bar, value);
  }
  if (v != NULL) TKMEM_FREE(v); /* env_get 返新串，早退也要释放 */
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (bar_drag 测试钩子) */

static void sv_wire(widget_t* sv) {
  widget_t* bar = sv_bar_of(sv);
  if (sv == NULL) return;
  widget_on(sv, EVT_PAGE_CHANGING, on_sv_offset_changed, sv);
  if (bar != NULL) {
    scroll_bar_set_wheel_scroll(bar, FALSE); /* 滚轮只走 on_scroll_view_wheel，别双滚 */
    widget_on(bar, EVT_VALUE_CHANGED, on_sv_bar_value, sv);
    scroll_bar_set_params(bar, tk_max((int32_t)SCROLL_VIEW(sv)->virtual_h, sv->h),
                          sv_wheel_step());
  }
}

/* 用户手动往上滚了还剩不跟底部。
 * 不能只靠 on_chat_scroll：这个 AWTK 里 scroll_view_set_offset() 不发 EVT_SCROLL
 * （只有拖内容和 set_prop("yoffset") 才发，scroll_view.c:454/736/742），而滚轮、
 * 加载历史、缩放都是我们直接调 set_offset 的 → follow 一直停在 TRUE，会话在跑时
 * 每 30ms 一次 chat_layout 都把视图拽回底部（chat.c:1201），看上去就是“往上滚不动”。 */
static void chat_follow_note(void) {
  a.chat.follow = chat_at_bottom(&(a.chat));
  update_jump_hint();
}

/* 不在底部就飘“回到底部”（XML 里默认 hidden，以前从来没人把它打开） */
static void update_jump_hint(void) {
  bool_t show;
  if (s_lbJump == NULL || a.sv_chat == NULL) return;
  show = (!a.chat.follow && a.chat.total_h > a.sv_chat->h) ? TRUE : FALSE;
  widget_set_visible(s_lbJump, show);
  widget_set_sensitive(s_lbJump, show);
}

static void relayout_window(void) {
  int32_t ww = a.win == NULL ? 0 : a.win->w;
  int32_t wh = a.win == NULL ? 0 : a.win->h;
  int32_t side_w;
  int32_t cx;
  int32_t cw;
  int32_t comp_w;
  int32_t comp_h;
  int32_t comp_y;
  int32_t row_y;
  int32_t in_w;
  int32_t model_w;
  int32_t send_x;
  int32_t stop_x;
  int32_t btn_w;
  int32_t btn_h;
  int32_t state_w = SC(110);
  int32_t usage_w;

  if (ww <= 0 || wh <= 0) return;

  side_w = (ww < SC(1100)) ? SC(240) : SC(300);
  if (side_w > ww / 3) side_w = tk_max(SC(170), ww / 3);

  if (s_wRail != NULL) pin_move_resize(s_wRail, 0, 0, RAIL_W, wh);
  if (s_btnAbout != NULL) pin_move_resize(s_btnAbout, SC(8), wh - SC(46), RAIL_W - SC(16), SC(34));
  {
    /* 左侧图标栏的按钮也按比例排 */
    int32_t b_x = SC(8);
    int32_t b_w = RAIL_W - SC(16);
    int32_t b_h = SC(34);
    int32_t gap = SC(6);
    int32_t b_y = SC(12);
    if (s_btnFolder != NULL) pin_move_resize(s_btnFolder, b_x, b_y, b_w, b_h);
    if (s_btnRefresh != NULL) pin_move_resize(s_btnRefresh, b_x, b_y + (b_h + gap), b_w, b_h);
    if (s_btnLang != NULL) pin_move_resize(s_btnLang, b_x, b_y + (b_h + gap) * 2, b_w, b_h);
    if (s_btnRemote != NULL) pin_move_resize(s_btnRemote, b_x, b_y + (b_h + gap) * 3, b_w, b_h);
    if (s_btnGroup != NULL) pin_move_resize(s_btnGroup, b_x, b_y + (b_h + gap) * 4, b_w, b_h);
  }
  if (s_lbSideTitle != NULL)
    pin_move_resize(s_lbSideTitle, SC(16), SC(10), side_w - SC(32), SC(28));

  if (s_wSidebar != NULL) pin_move_resize(s_wSidebar, RAIL_W, 0, side_w, wh);
  if (s_edFilter != NULL) {
    int32_t ml = SC(30);
    widget_set_style_int(s_edFilter, "normal:margin_left", ml);
    widget_set_style_int(s_edFilter, "empty:margin_left", ml);
    widget_set_style_int(s_edFilter, "empty_focus:margin_left", ml);
    widget_set_style_int(s_edFilter, "focused:margin_left", ml);
    widget_set_style_int(s_edFilter, "over:margin_left", ml);
    pin_move_resize(s_edFilter, SC(14), SC(46), side_w - SC(28), SC(34));
  }
  {
    /* 多选模式才露出来的那条（几个已选 + 删除 + 好了），会话列表跟着往下摊 */
    int32_t barH = 0;
    if (s_wSelBar != NULL && s_sel_mode) {
      int32_t gap = SC(6);
      int32_t inner = side_w - SC(28);
      int32_t wd = btn_pref_w(s_btnSelDel, SC(56));
      int32_t wn = btn_pref_w(s_btnSelDone, SC(48));
      int32_t ws = btn_pref_w(s_btnSelStop, SC(48));
      int32_t group;
      int32_t x, lab_w;
      barH = SC(34);
      /* 三颗等宽（按最长那句定宽），整排右端对齐行的右边界；
       * 宽到装不下就等比降到三等分，这样哪一档缩放、哪种语言都不会顶出侧栅。 */
      wd = tk_max(wd, tk_max(wn, ws));
      group = wd * 3 + gap + gap;
      if (group > inner) {
        wd = (inner - gap - gap) / 3;
        if (wd < SC(28)) wd = SC(28);
        group = wd * 3 + gap + gap;
      }
      widget_set_visible(s_wSelBar, TRUE);
      widget_set_sensitive(s_wSelBar, TRUE);
      widget_move_resize(s_wSelBar, SC(14), SC(86), inner, barH);
      /* 从右往左排：删除 → 好了 → 停止（删除是危项，留在最右） */
      x = inner;
      if (s_btnSelDel != NULL) {
        widget_move_resize(s_btnSelDel, x - wd, SC(3), wd, barH - SC(6));
        x -= wd + gap;
      }
      if (s_btnSelDone != NULL) {
        widget_move_resize(s_btnSelDone, x - wd, SC(3), wd, barH - SC(6));
        x -= wd + gap;
      }
      if (s_btnSelStop != NULL) {
        widget_move_resize(s_btnSelStop, x - wd, SC(3), wd, barH - SC(6));
        x -= wd;
      }
      /* “已选 N 项”只占剩下的那段；连两个字都放不下就不显示，别叠在按钮底下 */
      lab_w = x - gap;
      if (s_lbSelCount != NULL) {
        s_sel_lab_fit = lab_w >= SC(44);
        widget_set_visible(s_lbSelCount, s_sel_lab_fit);
        widget_move_resize(s_lbSelCount, 0, 0, tk_max(0, lab_w), barH);
      }
      sel_bar_text();
      widget_invalidate_force(s_wSelBar, NULL);
    }
    if (a.sv_sessions != NULL) {
      pin_move_resize(a.sv_sessions, 0, SC(90) + barH, side_w,
                      tk_max(SC(60), wh - SC(90) - barH - SC(40)));
      relayout_scroll_bar(a.sv_sessions);
    }
  }
  if (s_wSideFootSep != NULL)
    pin_move_resize(s_wSideFootSep, 0, wh - SC(36), side_w, 1);
  if (a.lb_side_foot != NULL)
    pin_move_resize(a.lb_side_foot, SC(16), wh - SC(29), tk_max(SC(60), side_w - SC(32)), SC(22));

  cx = RAIL_W + side_w;
  cw = tk_max(360, ww - cx);
  if (s_wContent != NULL) pin_move_resize(s_wContent, cx, 0, cw, wh);

  (void)state_w;
  (void)usage_w;
  if (s_wHeader != NULL) pin_move_resize(s_wHeader, 0, 0, cw, HEADER_H);
  layout_header_widgets();

  {
    int32_t max_col = SC(1180);
    int32_t avail_w = cw - 2 * PAD_X;
    comp_w = tk_max(320, tk_min(avail_w, max_col));
  }
  in_w = comp_w - 2 * SC(12);

  /* 底下那一排（模型/思考/附件/清除/附件名）在窗口窄或缩放大的时候会钻到“停止/发送”
     底下（1280 宽 + 1.4 倍缩放就撞上了，2.0 倍连模型+思考都塞不下一排）。
     没有附件时不算入“清除”按钮宽度，避免 4K 200% DPI 下白白拆成两排浪费高度。 */
  {
    int32_t btn_w0 = SC(76);
    int32_t limit0 = comp_w - SC(12) - btn_w0 - (SC(8) + btn_w0) - SC(22);
    int32_t think_w0 = tk_max(SC(70), tk_min(SC(120), in_w / 8));
    int32_t model_w0 = tk_min(SC(300), in_w / 3);
    int32_t clear_need = (a.n_attach > 0) ? (SC(6) + SC(64)) : 0;
    int32_t need = model_w0 + SC(8) + think_w0 + SC(8) + SC(64) + clear_need;
    bool_t two = (SC(12) + need > limit0) ? TRUE : FALSE;
    int32_t lines = 1;
    if (two && model_w0 + SC(8) + think_w0 > in_w) lines = 2;
    if (two != s_comp_two_row && platform_env_get_bool("PIGUI_LAYOUT_DEBUG"))
      log_debug("piGui: 排版：按钮排%s（一排可用 %d 需要 %d 模型思考占 %d 排 缩放=%.2f）\n",
                two ? "拆成多排" : "一排放得下", (int)(limit0 - SC(12)), (int)need, lines,
                app_scale());
    s_comp_two_row = two;
    s_comp_lines_a = lines;
  }
  {
    bool_t q_mine = (s_q_owner != NULL && s_q_owner == a.pi) ? TRUE : FALSE;
    int32_t queued_h = (s_q_armed && q_mine) ? SC(28) : 0;
    int32_t att_h = (a.n_attach > 0) ? (SC(ATT_CHIP_BASE) + SC(10)) : 0;
    int32_t comp_x = tk_max(PAD_X, (cw - comp_w) / 2);
    comp_h = (s_comp_two_row ? (SC(130) + s_comp_lines_a * SC(38)) : COMPOSER_H) + att_h + queued_h;
    comp_y = tk_max(HEADER_H + 80, wh - PAD_X - comp_h);
    if (s_wComposer != NULL) pin_move_resize(s_wComposer, comp_x, comp_y, comp_w, comp_h);
    row_y = comp_h - SC(46);
    if (a.input != NULL)
      pin_move_resize(a.input, SC(12), SC(8) + queued_h + att_h, in_w,
                      tk_max(SC(40), comp_h - SC(8) - SC(46) - SC(6) - queued_h - att_h -
                                                 (s_comp_two_row ? s_comp_lines_a * SC(38) : 0)));
    queue_bar_ensure();
    if (s_lbQueued != NULL) {
      if (queued_h > 0) {
        bool_t icon_on = (s_btnQueuedSteer != NULL && s_btnQueuedSteer->visible);
        int32_t icon_w = icon_on ? SC(26) : 0;
        int32_t gap = icon_on ? SC(4) : 0;
        int32_t max_lw = tk_max(SC(40), in_w - icon_w - gap);
        int32_t lw = max_lw;
        if (s_lbQueued->text.str != NULL) {
          float_t tw = widget_measure_text(s_lbQueued, s_lbQueued->text.str);
          if (tw > 0 && tw < (float_t)max_lw) lw = (int32_t)tw + SC(2);
        }
        widget_move_resize(s_lbQueued, SC(12), SC(3), lw, SC(22));
        widget_set_sensitive(s_lbQueued, FALSE);
        widget_set_visible(s_lbQueued, TRUE);
        if (icon_on) {
          widget_move_resize(s_btnQueuedSteer, SC(12) + lw + gap, SC(3), icon_w, SC(22));
        }
      } else {
        widget_set_visible(s_lbQueued, FALSE);
        widget_set_sensitive(s_lbQueued, FALSE);
        if (s_btnQueuedSteer != NULL) {
          widget_set_visible(s_btnQueuedSteer, FALSE);
          widget_set_sensitive(s_btnQueuedSteer, FALSE);
        }
      }
    }
    att_bar_ensure();
    if (s_attBar != NULL) {
      if (s_att_built_gen != s_att_gen || s_att_built_chip != SC(ATT_CHIP_BASE)) {
        att_bar_rebuild();
        s_att_built_gen = s_att_gen;
        s_att_built_chip = SC(ATT_CHIP_BASE);
      }
      if (a.n_attach <= 0) {
        widget_set_sensitive(s_attBar, FALSE);
        if (s_attBar->visible) {
          widget_set_visible(s_attBar, FALSE);
          if (s_wComposer != NULL) widget_invalidate_force(s_wComposer, NULL);
        }
      } else {
        widget_move_resize(s_attBar, SC(12), SC(7) + queued_h, in_w, SC(ATT_CHIP_BASE));
        widget_set_sensitive(s_attBar, TRUE);
        widget_set_visible(s_attBar, TRUE);
        att_bar_relayout();
      }
    }
  }
  btn_w = tk_max(btn_pref_w(a.btn_send, SC(76)) + SC(18), btn_pref_w(s_btnStop, SC(76)));
  if (btn_w > comp_w / 3) btn_w = tk_max(SC(68), comp_w / 3);
  btn_h = SC(36);
  send_x = comp_w - SC(12) - btn_w;
  stop_x = send_x - SC(8) - btn_w;
  if (a.btn_send != NULL) {
    widget_set_style_int(a.btn_send, "normal:margin_left", SC(24));
    widget_set_style_int(a.btn_send, "over:margin_left", SC(24));
    widget_set_style_int(a.btn_send, "pressed:margin_left", SC(24));
    widget_set_style_int(a.btn_send, "normal:margin_right", SC(8));
    widget_set_style_int(a.btn_send, "over:margin_right", SC(8));
    widget_set_style_int(a.btn_send, "pressed:margin_right", SC(8));
    pin_move_resize(a.btn_send, send_x, row_y + SC(1), btn_w, btn_h);
  }
  if (s_btnStop != NULL) pin_move_resize(s_btnStop, stop_x, row_y + SC(1), btn_w, btn_h);

  /* 刚删完飘那条「撤销」（F02）：坐在输入框上方，不推会话流（浮着） */
  if (s_wUndo != NULL) {
    int32_t uh = SC(38);
    int32_t bw = btn_pref_w(s_btnUndo, SC(76));
    int32_t max_bw = comp_w - SC(24) - SC(12) - SC(80); /* 给文案留够地方 */
    int32_t bar_x = tk_max(PAD_X, (cw - comp_w) / 2);
    if (max_bw > 0 && bw > max_bw) bw = max_bw;
    widget_move_resize(s_wUndo, bar_x, comp_y - uh - SC(8), comp_w, uh);
    if (s_btnUndo != NULL) widget_move_resize(s_btnUndo, comp_w - SC(12) - bw, SC(3), bw, uh - SC(6));
    if (s_lbUndo != NULL)
      widget_move_resize(s_lbUndo, SC(12), 0,
                         tk_max(SC(80), comp_w - SC(24) - bw - SC(12)), uh);
    if (s_wUndo->visible) widget_invalidate_force(s_wUndo, NULL);
  }

  /* 未检测到 pi 时浮在输入框上方的「一键安装 pi」横条 */
  if (s_wInstallBar != NULL) {
    int32_t ih = SC(44);
    int32_t bw = btn_pref_w(s_btnInstall, SC(104));
    int32_t max_bw = comp_w - SC(24) - SC(12) - SC(100);
    int32_t bar_x = tk_max(PAD_X, (cw - comp_w) / 2);
    if (max_bw > 0 && bw > max_bw) bw = max_bw;
    widget_move_resize(s_wInstallBar, bar_x, comp_y - ih - SC(8), comp_w, ih);
    if (s_btnInstall != NULL)
      widget_move_resize(s_btnInstall, comp_w - SC(12) - bw, SC(5), bw, ih - SC(10));
    if (s_lbInstall != NULL)
      widget_move_resize(s_lbInstall, SC(12), 0,
                         tk_max(SC(80), comp_w - SC(24) - bw - SC(12)), ih);
    if (s_wInstallBar->visible) widget_invalidate_force(s_wInstallBar, NULL);
  }

  {
    /* a_*：模型/思考那一排；b_*：和停止/发送同排的附件那一排 */
    int32_t b_limit = stop_x - SC(22);
    int32_t a_limit = s_comp_two_row ? (comp_w - SC(12)) : b_limit;
    int32_t chip_y = s_comp_two_row ? (row_y - s_comp_lines_a * SC(38)) : (row_y + SC(4));
    int32_t think_w = tk_max(SC(70), tk_min(SC(120), btn_pref_w(a.cb_thinking, SC(76))));
    int32_t clip_w = btn_pref_w(s_btnClip, SC(64)) + SC(18);
    int32_t clipx_w = btn_pref_w(s_btnClipX, SC(64));
    int32_t think_x, think_y, clip_x, clipx_x, mode_x, mode_w;
    int32_t show_clear = TRUE;

    model_w = tk_min(tk_min(SC(320), in_w / 3 + SC(24)), btn_pref_w(a.cb_model, SC(88)) + SC(30));
    if (model_w > a_limit - SC(12)) model_w = a_limit - SC(12);
    if (model_w < SC(68)) model_w = SC(68);
    if (s_comp_lines_a == 2) {
      /* 模型一排、思考一排 */
      think_x = SC(12);
      think_y = chip_y + SC(38);
      think_w = tk_min(think_w, a_limit - think_x);
    } else {
      think_x = SC(12) + model_w + SC(8);
      think_y = chip_y;
      think_w = tk_min(think_w, a_limit - think_x);
    }

    clip_x = s_comp_two_row ? SC(12) : (think_x + think_w + SC(8));
    clipx_x = clip_x + clip_w + SC(6);
    if (clipx_x + clipx_w > b_limit) {
      clip_w = SC(54);
      clipx_w = SC(48);
      clipx_x = clip_x + clip_w + SC(6);
    }
    if (clipx_x + clipx_w > b_limit) show_clear = FALSE; /* 窄到两个按钮塞不下：只留“附件” */
    mode_x = (a.n_attach > 0 && show_clear) ? (clipx_x + clipx_w + SC(12)) : (clip_x + clip_w + SC(14));
    mode_w = b_limit - mode_x;

    if (a.cb_model != NULL) {
      widget_set_style_int(a.cb_model, "normal:margin_left", SC(26));
      widget_set_style_int(a.cb_model, "over:margin_left", SC(26));
      widget_set_style_int(a.cb_model, "pressed:margin_left", SC(26));
      widget_set_style_int(a.cb_model, "normal:margin_right", SC(20));
      widget_set_style_int(a.cb_model, "over:margin_right", SC(20));
      widget_set_style_int(a.cb_model, "pressed:margin_right", SC(20));
      pin_move_resize(a.cb_model, SC(12), chip_y, model_w, SC(32));
    }
    if (a.cb_thinking != NULL)
      pin_move_resize(a.cb_thinking, think_x, think_y, think_w, SC(32));
    if (s_btnClip != NULL) {
      if (clip_x + clip_w > b_limit) {
        widget_set_visible(s_btnClip, FALSE);
      } else {
        widget_set_style_int(s_btnClip, "normal:margin_left", SC(24));
        widget_set_style_int(s_btnClip, "over:margin_left", SC(24));
        widget_set_style_int(s_btnClip, "pressed:margin_left", SC(24));
        widget_set_style_int(s_btnClip, "normal:margin_right", SC(10));
        widget_set_style_int(s_btnClip, "over:margin_right", SC(10));
        widget_set_style_int(s_btnClip, "pressed:margin_right", SC(10));
        pin_move_resize(s_btnClip, clip_x, row_y + SC(4), clip_w, SC(32));
        widget_set_visible(s_btnClip, TRUE);
      }
    }
    if (s_btnClipX != NULL) {
      if (!show_clear || clipx_x + clipx_w > b_limit || a.n_attach == 0) {
        widget_set_visible(s_btnClipX, FALSE);
      } else {
        pin_move_resize(s_btnClipX, clipx_x, row_y + SC(4), clipx_w, SC(32));
        widget_set_visible(s_btnClipX, TRUE);
      }
    }
    if (s_lbAttach != NULL) widget_set_visible(s_lbAttach, FALSE);
    if (a.lb_mode != NULL) {
      if (mode_w < SC(60)) {
        widget_set_visible(a.lb_mode, FALSE);
      } else {
        widget_set_style_int(a.lb_mode, "normal:margin_left", SC(22));
        widget_set_visible(a.lb_mode, TRUE);
        pin_move_resize(a.lb_mode, mode_x, row_y + SC(6), mode_w, SC(26));
      }
    }
  }

  if (a.sv_chat != NULL) {
    pin_move_resize(a.sv_chat, 0, HEADER_H, cw, tk_max(80, comp_y - HEADER_H - PAD_X));
    relayout_scroll_bar(a.sv_chat);
  }
  empty_state_sync();
  if (s_lbJump != NULL) {
    int32_t jw = tk_min(tk_max(SC(120), cw - SC(40)), btn_pref_w(s_lbJump, SC(140)));
    pin_move_resize(s_lbJump, tk_max(0, cw - jw - SC(24)),
                    tk_max(HEADER_H + SC(8), comp_y - PAD_X - SC(44)), jw, SC(30));
  }
  mention_relayout();
}

static ret_t on_window_resize(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  relayout_window();
  if (a.sv_chat != NULL) chat_set_width(&(a.chat), a.sv_chat->w);
  if (a.sv_sessions != NULL) mark_sidebar_dirty();
  mark_chat_dirty();
  return RET_OK;
}

/* ------------------------------------------------------------ 定时泵 */

#ifdef PIGUI_DEMO_BUILT
static void demo_fill(void) {
  item_t* it;

  it = add_item(IT_USER, NULL);
  sb_set(&(it->text), "把 chat.c 里的行高缓存改成可配置的，然后确认编译和测试都没问题。");
  it->settled = TRUE;

  it = add_item(IT_ASSISTANT, NULL);
  sb_set(&(it->text),
         "先看一下现在的行高是从哪里来的，再决定参数放在哪一层。\n\n"
         "计划：\n"
         "1. 把行高放到 chat_view_t 里，按样式区分正文和代码\n"
         "2. 测量函数只读这个字段，不再自己猜\n"
         "3. 重新编译，确认没有回归\n\n"
         "改动大概是这样：\n\n"
         "```c\n"
         "static int32_t line_h(chat_view_t* cv, style_t kind)\n"
         "{\n"
         "    int32_t n = (kind == ST_CODE) ? cv->code_line_h : cv->line_h;\n"
         "    return n > 0 ? n : 18;\n"
         "}\n"
         "```\n\n"
         "以后要调行距只需要改一个地方。");
  it->settled = TRUE;

  it = add_item(IT_THINKING, NULL);
  sb_set(&(it->text), "他说的“行高缓存”应该是指 measure_text 每行都调一次 fk_text_measure_to_width 的开销……");
  it->settled = TRUE;

  it = add_item(IT_TOOL, "tc-1");
  it->tool = xstrdup("read");
  sb_set(&(it->meta), "D:/Work/piGui/src/chat.c");
  sb_set(&(it->args), "{\"path\":\"D:/Work/piGui/src/chat.c\",\"offset\":120,\"limit\":40}");
  sb_set(&(it->result),
         "static int32_t measure_text(widget_t* w, const char* text, int32_t wmax)\n"
         "{\n"
         "    fk_text_measure_to_width(context, text, wmax, &info);\n"
         "    return info.height;\n"
         "}\n");
  it->status = ST_DONE;
  it->start_ms = now_ms() - 1200;
  it->end_ms = it->start_ms + 1200;
  it->settled = TRUE;

  it = add_item(IT_TOOL, "tc-2");
  it->tool = xstrdup("bash");
  sb_set(&(it->meta), "cmake --build build");
  sb_set(&(it->result),
         "ninja: build stopped: subcommand failed.\n"
         "src/chat.c:325:13: error: 'widget_t' has no member named 'yoffset'");
  it->status = ST_ERROR;
  it->start_ms = now_ms() - 3500;
  it->end_ms = it->start_ms + 3500;
  it->settled = TRUE;

  it = add_item(IT_ASSISTANT, NULL);
  sb_set(&(it->text),
         "编译错误在 325 行：`yoffset` 不是 `widget_t` 的成员，要改成 `SCROLL_VIEW(sv)->yoffset`。"
         "改完重新编译通过，测试全绿。");
  it->settled = TRUE;

  add_system_item_f(TR("Compacted context: %dk -> about %dk"), 38, 12);
  a.streaming = FALSE;
  empty_state_sync();
  update_header();
}
#endif /*PIGUI_DEMO_BUILT*/

static bool_t s_no_max = FALSE;
static int32_t s_max_tries = 0;

static ret_t maximize_timer(const timer_info_t* timer) {
  if (s_no_max || s_max_tries >= 10) return RET_REMOVE;
  s_max_tries++;
  if (platform_maximize_window()) {
    mark_chat_dirty();
    mark_sidebar_dirty();
    return RET_REMOVE;
  }
  return RET_REPEAT;
}

static const char* s_pump_stage = "idle";
static int64_t s_pump_last_ms = 0;

static ret_t pump_timer(const timer_info_t* timer) {
  int64_t pump_now = now_ms();
  if (s_pump_last_ms > 0 && pump_now - s_pump_last_ms > 2000) {
    log_warn("piGui: 主循环停顿 %lldms（上一轮停在 %s 之后）\n",
             (long long)(pump_now - s_pump_last_ms), s_pump_stage);
  }
  s_pump_last_ms = pump_now;
  if (platform_is_terminated()) {
    /* kill / timeout / Ctrl+C：退出，但走正常关窗（app_close 会 pi_stop 收掉 pi 子进程），
       别把子进程和没写完的日志丢在那儿。 */
    app_logf("步骤：收到终止信号，按正常关窗流程退出");
    app_log_flush();
    main_loop_quit(main_loop());
    return RET_REMOVE;
  }
  s_pump_stage = "install_poll";
  install_poll_step();
  s_pump_stage = "mention_poll";
  mention_poll_scan();
  s_pump_stage = "pi_pump";
  if (a.pi != NULL) pi_pump(a.pi, 400);
  s_pump_stage = "bg_pump";
  pump_bg_processes();
  s_pump_stage = "remote_img_poll";
  remote_img_poll();
  s_pump_stage = "catalog_ensure";
  {
    /* 前台和所有后台进程新建的会话文件都要补进侧栏（函数内部限流）：
       降后台之后 a.session_path 已经是别的会话了，只查前台会漏掉正在跑的那个 */
    int32_t wi;
    for (wi = 0; wi < s_wk_n; wi++) {
      if (s_wk[wi].pi != NULL && pi_is_alive(s_wk[wi].pi)) catalog_ensure_session(s_wk[wi].session_path);
    }
  }
  s_pump_stage = "pending_send";
  if (a.pending_send != NULL && a.state_ready && pi_is_alive(a.pi)) {
    log_debug("piGui: 自动发送提示词\n");
    send_current_text(a.pending_send);
    fflush(stdout);
    TKMEM_FREE(a.pending_send);
  }
  {
    static int32_t last_win_w = 0;
    static int32_t last_win_h = 0;
    if (a.win != NULL && (a.win->w != last_win_w || a.win->h != last_win_h)) {
      last_win_w = a.win->w;
      last_win_h = a.win->h;
      s_pump_stage = "relayout_window";
      relayout_window();
    }
  }
  s_pump_stage = "anim_tick";
  /* 运行中/等待首字时的轻量动态提示（约 250ms 刷新一次，空闲时 0 开销） */
  {
    static int64_t s_anim_ms = 0;
    static int32_t s_anim_f = 0;
    bool_t active = (a.streaming || a.chat.waiting || s_pi_inst != NULL || a.tr.pending > 0);
    if (active) {
      int64_t t = now_ms();
      if (t - s_anim_ms >= 120) {
        s_anim_ms = t;
        s_spinner_frame = (s_spinner_frame + 1) % 12;
        if (a.lb_mode != NULL && a.lb_mode->visible) widget_invalidate_force(a.lb_mode, NULL);
        if ((s_spinner_frame & 1) == 0) {
          s_anim_f = (s_anim_f + 1) & 3;
          if ((a.streaming || a.chat.waiting) && s_pi_inst == NULL) {
            const char* phase = TR("waiting");
            int64_t ref_ms = a.run_started_ms > 0 ? a.run_started_ms : t;
            int32_t ti;
            for (ti = a.tr.n - 1; ti >= 0; ti--) {
              item_t* it = a.tr.v[ti];
              if (it == NULL) continue;
              if (it->type == IT_USER) break;
              if (it->type == IT_TOOL && it->status == ST_RUNNING) {
                phase = TR("running tool");
                if (it->start_ms > 0) ref_ms = it->start_ms;
                break;
              }
              if (it->type == IT_THINKING && !it->settled && it->status == ST_RUNNING) {
                phase = TR("thinking");
                if (it->start_ms > 0) ref_ms = it->start_ms;
                break;
              }
              if (it->type == IT_QUESTION && it->status == ST_RUNNING) {
                phase = TR("waiting for you");
                if (it->start_ms > 0) ref_ms = it->start_ms;
                break;
              }
              if (it->type == IT_ASSISTANT && it->streaming && it->text.len > 0) {
                phase = TR("writing");
                break;
              }
            }
            {
              int64_t el = t - ref_ms;
              char sbuf[128];
              if (el < 0) el = 0;
              tk_snprintf(sbuf, sizeof(sbuf), "\xe2\x97\x8f %s %llds", phase,
                          (long long)(el / 1000));
              if (s_state_flash[0] == '\0' && a.lb_state != NULL) {
                widget_use_style(a.lb_state, "hdr_pill_run");
                set_text_safe(a.lb_state, sbuf);
                layout_header_widgets();
              }
            }
          }
          chat_tick_live(&(a.chat), a.streaming || a.chat.waiting, a.run_started_ms, s_anim_f);
        }
      }
    }
  }
  if (a.chat_dirty) {
    s_pump_stage = "chat_layout";
    if (a.sv_chat != NULL) chat_set_width(&(a.chat), a.sv_chat->w);
    chat_layout(&(a.chat));
    a.chat_dirty = FALSE;
    empty_state_sync();
    /* 内容长高了但偏移没变时不会有 EVT_PAGE_CHANGING，这里补一次滑块；
       顺便把“回到底部”的显隐跟上（追底部时新消息多出来也不算打断阅读） */
    sv_sync_bar(a.sv_chat, a.chat.total_h);
    update_jump_hint();
  }
  /* 缩放攒了一会儿没人再按了，才真去重排（见 scale_apply） */
  if (s_scale_pending && get_time_ms64() >= s_scale_at) {
    s_scale_pending = FALSE;
    scale_apply_now();
  }
  /* 滚到顶且还有更早的消息：自动加载下一页（加载后会把手位置往下推，不会连续触发） */
  if (a.sv_chat != NULL && a.msg_start > 0 && !a.streaming &&
      a.chat.total_h > a.sv_chat->h + 40 && SCROLL_VIEW(a.sv_chat)->yoffset <= 2) {
    load_earlier();
  }
  if (a.sidebar_dirty) {
    s_pump_stage = "sidebar_refresh";
    refresh_sidebar_now();
  }
  s_pump_stage = "idle";
  (void)timer;
  return RET_REPEAT;
}

/* ------------------------------------------------------------ 入口 */

/* ------------------------------------------------------------ 字号缩放 */

/* 以前这里是"把 default.xml 按比例改写成 pis<N> 主题、再 assets_managers_set_theme()"。
 * 别再走那条路：换主题会 clear_all_cache（样式数据被释放、字体还 unload_all），
 * 活着的控件手里的旧样式指针全成野指针，连续缩放必崩。缩放走 style_scale.h。 */


static bool_t is_name_ch(char c) {
  return ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')
             ? TRUE
             : FALSE;
}


static char* scale_dir(void) {
  return app_state_dir();
}

static int32_t scale_percent_read_file(void) {
  char* dir = scale_dir();
  char* f = NULL;
  int32_t pct = 0;
  if (dir == NULL) return 0;
  f = path_join(dir, "scale.txt");
  if (f != NULL) {
    char* text = read_file_all(f, NULL);
    if (text != NULL) {
      if (sscanf(text, "%d", &pct) != 1) pct = 0;
      TKMEM_FREE(text);
    }
    TKMEM_FREE(f);
  }
  TKMEM_FREE(dir);
  return pct;
}

static void scale_percent_write_file(int32_t pct) {
  char* dir = scale_dir();
  char* f = NULL;
  if (dir == NULL) return;
  path_ensure_dir(dir);
  f = path_join(dir, "scale.txt");
  if (f != NULL) {
    char buf[32];
    int32_t n = tk_snprintf(buf, sizeof(buf), "%d\n", pct);
    if (n > 0) write_file_all(f, buf, (size_t)n);
    TKMEM_FREE(f);
  }
  TKMEM_FREE(dir);
}

/* 字号不写死像素：XML 和代码里的字号一律是磅（point），磅→像素由 AWTK 拿下面这个 DPI 换算：
 *   font_scale = (屏幕 DPI ÷ 96) × 用户倍数 × 系统“文本大小”倍数
 * DPI 从系统取（platform_get_window_dpi，不写死 96），用户放大倍数和系统“文本大小”倍数打包进去：
 * 所以 XML 里那套像素字号是固定的，换屏幕 / 按 Ctrl+= / 在系统里调大文本都只改这一个值。
 * PIGUI_FONT_DPI 是给回归测试用的（当成“这台屏的 DPI 是多少”，折算进比例）。 */
static float scale_dpi_override(void) {
  char* v = platform_get_env("PIGUI_FONT_DPI");
  float dpi = 0;
  if (v != NULL) {
    dpi = (float)atof(v);
    TKMEM_FREE(v);
  }
  /* 96 DPI == 1.0 倍：回归脚本用 PIGUI_FONT_DPI=96/144/192 就能把比例定死。 */
  return dpi > 0 ? (dpi / 96.0f) : 0.0f;
}

/* 系统“文本大小”（Win：设置→辅助功能→让文本更大，注册表 TextScaleFactor）。
 * 显示缩放（DPI）早就跟着走了，这条是另一个滑杆，GetDpiForWindow 里看不出来。
 * PIGUI_TEXT_SCALE=1.25 强制指定；PIGUI_NO_TEXT_SCALE=1 完全不跟（回归测试用固定值）。 */
static float text_scale_get(void) {
  float v = 0;
  char* e = platform_get_env("PIGUI_TEXT_SCALE");
  if (e != NULL) {
    v = (float)atof(e);
    TKMEM_FREE(e);
  }
  if (v > 0) return v;
  if (platform_env_get_bool("PIGUI_NO_TEXT_SCALE")) return 1.0f;
  v = platform_get_text_scale();
  return v < 1.0f ? 1.0f : v;
}

/* 字号不写死当前屏像素：比例 = 当前屏 DPI × 用户倍数 × 系统文本倍数。
 * 同一个值既驱动布局 SC()，也交给 AWTK 的 font_scale，字和框才不会对不上。跳屏后重算。 */
static void scale_compute(void) {
  float ov = scale_dpi_override();
  s_dpi = (ov > 0.0f) ? ov : (a.win != NULL ? platform_get_window_dpi_scale() : platform_get_dpi_scale());
  if (s_dpi < 0.5f) s_dpi = 1.0f;
  s_text_scale = text_scale_get();
  s_scale = s_dpi * s_user_zoom * s_text_scale;
  if (s_scale < 0.5f) s_scale = 0.5f;
  if (s_scale > 2.5f) s_scale = 2.5f; /* 再大布局就摆不下了 */
  /* 字号缩放只有这一个口子（AWTK 原生 font_scale）：canvas_set_font 里
   * 像素 = round(基准像素 × font_scale)，控件里的字号一律不自己改。 */
  system_info_set_font_scale(system_info(), s_scale);
}

static void scale_init(void) {
  float s = 0;
  char* v = platform_get_env("PIGUI_SCALE");
  if (v != NULL) {
    s = (float)atof(v);
    TKMEM_FREE(v);
  }
  if (s <= 0) {
    int32_t pct = scale_percent_read_file();
    if (pct >= 50 && pct <= 400) s = pct / 100.0f;
  }
  if (s <= 0) s = 1.0f; /* 用户默认倍数：主题里的字号就是调好的，屏幕比例另算 */
  s_user_zoom = s;
  scale_compute();
  log_debug("piGui: DPI=%.2f 用户倍数=%.2f 系统文本倍数=%.2f 比例=%.2f font_scale=%.2f（%d像素→%d像素）\n",
            s_dpi, s_user_zoom, s_text_scale, s_scale, system_info()->font_scale,
            (int32_t)TK_DEFAULT_FONT_SIZE,
            (int32_t)(system_info()->font_scale * (float_t)TK_DEFAULT_FONT_SIZE + 0.5f));
}

/* 对话框是运行时才建的（开机那次扫不到）：字号按当前比例盖，几何尺寸也一起放大。
 * XML 里的相对写法（w="-48"、h="-104"、x="m"）在开窗时已经按设计尺寸算成像素了，
 * 而这些写法对尺寸是线性的，所以整体乘比例 == 按缩放后的设计尺寸重算一遍，结果一致。 */
/* 弹窗里某个控件的 x/y/w/h 由代码说了算：改完把 XML 那套布局参数标成「n」（= 未定义），
 * 不然下一次 relayout 又按 XML 里写死的数字排回去，控件会跳回（甚至跳出）窗口外。
 * 「未定义」时 AWTK 就保持现在的值，而且不会再往哪个基准上叠偏移，重复排也不漂。 */
static void dlg_pin(widget_t* w, int32_t x, int32_t y, int32_t cw, int32_t ch) {
  if (w == NULL) return;
  widget_move_resize(w, x, y, cw, ch);
  if (w->self_layout != NULL) widget_set_self_layout_params(w, "n", "n", "n", "n");
}

typedef struct _dlg_geom_scale {
  widget_t* root;
  float k;
} dlg_geom_scale_t;

static ret_t dlg_scale_geom_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  const dlg_geom_scale_t* g = (const dlg_geom_scale_t*)ctx;
  if (w == NULL || g == NULL || w == g->root) return RET_OK; /* 根窗口单独放大，别放大两遍 */
  w->x = (int32_t)((float)w->x * g->k + 0.5f);
  w->y = (int32_t)((float)w->y * g->k + 0.5f);
  w->w = (int32_t)((float)w->w * g->k + 0.5f);
  w->h = (int32_t)((float)w->h * g->k + 0.5f);
  if (w->self_layout != NULL) widget_set_self_layout_params(w, "n", "n", "n", "n");
  return RET_OK;
}

static ret_t pos_visit(void* ctx, const void* data);
static ret_t pos_dlg_timer(const timer_info_t* timer);
#ifdef PIGUI_ENABLE_TEST_HOOKS
static ret_t lang_pick_test_timer(const timer_info_t* timer);
#endif

/* 弹窗里的部件按名字重排一遍。
 * XML 里那些坐标是写死的（按钮在右下角某个像素上），语言一变文案变长、字号一放大、
 * 屏幕一小，「关闭 / 确定」就跑到窗口外面去了（实测：关于框、删会话的框都这样）。
 * 规则很简单：lb_title 顶上一条，btn_ok / btn_cancel 排在右下角一排，
 * 剩下的（正文 lb_msg、lb_info、输入 ed_value、列表 options、过滤框 filter）填满中间，
 * 其中 mledit / scroll_view 是“能拉长”的那几个，别的按自己原来的高度。 */
static bool_t dlg_is_grow(const widget_t* w) {
  const char* t = (w != NULL && w->vt != NULL) ? w->vt->type : NULL;
  if (t == NULL) return FALSE;
  return (tk_str_eq(t, WIDGET_TYPE_MLEDIT) || tk_str_eq(t, WIDGET_TYPE_SCROLL_VIEW)) ? TRUE
                                                                                    : FALSE;
}

typedef struct _dlg_parts {
  widget_t* owner;
  widget_t* title;
  widget_t* btns[4];
  int32_t nbtn;
  widget_t* mid[6];
  int32_t nmid;
} dlg_parts_t;

static int32_t dlg_btn_pref_w(widget_t* b, int32_t min_w) {
  const wchar_t* ws = NULL;
  float_t w = 0.0f;
  if (b == NULL) return min_w;
  ws = widget_get_text(b);
  if (ws == NULL || ws[0] == 0) return min_w;
  if (b->need_update_style) widget_update_style(b);
  w = widget_measure_text(b, ws);
  /* 弹窗按钮左右留足 28px（按当前比例缩放），彻底避免英文/长文案顶出边框 */
  return tk_max(min_w, (int32_t)(w + SC(28) + 0.5f));
}

static bool_t dlg_is_action_btn(const char* name) {
  if (name == NULL) return FALSE;
  return tk_str_eq(name, "btn_ok") || tk_str_eq(name, "btn_cancel") ||
         tk_str_eq(name, "btn_yes") || tk_str_eq(name, "btn_stop") ||
         tk_str_eq(name, "btn_quit_stop") || tk_str_eq(name, "btn_quit_keep");
}

static bool_t dlg_is_primary_btn(const char* name) {
  if (name == NULL) return FALSE;
  return tk_str_eq(name, "btn_ok") || tk_str_eq(name, "btn_quit_keep") || tk_str_eq(name, "btn_yes");
}

static ret_t dlg_part_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  dlg_parts_t* p = (dlg_parts_t*)ctx;
  if (w == NULL || p == NULL || w->parent != p->owner) return RET_OK; /* 只看直系子控件 */
  if (!w->visible || w->name == NULL) return RET_OK;
  if (tk_str_eq(w->name, "lb_title")) {
    p->title = w;
  } else if (dlg_is_action_btn(w->name)) {
    if (p->nbtn < 4) p->btns[p->nbtn++] = w;
  } else if (tk_str_eq(w->name, "scroll_bar")) {
    return RET_OK; /* 滚动条跟着 scroll_view 走，不单独排 */
  } else {
    if (p->nmid < 6) p->mid[p->nmid++] = w;
  }
  return RET_OK;
}

static void dlg_fit(widget_t* dlg) {
  int32_t k = 0;
  int32_t pad = SC(20);
  int32_t gap = SC(10);
  int32_t btn_h = SC(38);
  int32_t min_btn_w = SC(100);
  int32_t top = pad;
  int32_t bottom = 0;
  int32_t row_y = 0;
  int32_t x = 0;
  int32_t avail = 0;
  int32_t fixed = 0;
  int32_t ngrow = 0;
  int32_t gh = 0;
  int32_t yy = 0;
  dlg_parts_t parts;

  if (dlg == NULL) return;
  memset(&parts, 0, sizeof(parts));
  parts.owner = dlg;

  /* 1) 窗口本身先收进父窗口（弹窗的父是窗口管理器，也就是屏幕）里。
        尺寸走布局参数写进去：只改字段会被 XML 里的值打回去。 */
  if (dlg->parent != NULL) {
    int32_t pw = dlg->parent->w;
    int32_t ph = dlg->parent->h;
    char wb[24], hb[24];
    if (pw > SC(40) && dlg->w > pw - SC(24)) dlg->w = tk_max(SC(260), pw - SC(24));
    if (ph > SC(40) && dlg->h > ph - SC(24)) dlg->h = tk_max(SC(150), ph - SC(24));
    tk_snprintf(wb, sizeof(wb), "%d", (int)dlg->w);
    tk_snprintf(hb, sizeof(hb), "%d", (int)dlg->h);
    widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
  }

  /* 2) 分部件（按名字认） */
  widget_foreach(dlg, dlg_part_visit, &parts);

  /* 3) 标题 */
  if (parts.title != NULL) {
    int32_t th = tk_max(SC(26), parts.title->h);
    dlg_pin(parts.title, pad, pad, tk_max(SC(60), dlg->w - 2 * pad), th);
    top = parts.title->y + th + gap;
  }

  /* 4) 按钮：主按钮在最右，其余按钮按实际文案宽度从右往左排，绝不越界 */
  if (parts.nbtn > 0) {
    widget_t* ord[4];
    int32_t bw[4];
    int32_t nord = 0;
    int32_t total_w = 0;
    int32_t max_row_w = tk_max(SC(120), dlg->w - 2 * pad);
    /* 先排主按钮（放最右），再逆序排其余按钮（保持 Cancel 在最左、次操作在中间） */
    for (k = 0; k < parts.nbtn; k++) {
      if (parts.btns[k]->visible && dlg_is_primary_btn(parts.btns[k]->name)) {
        ord[nord++] = parts.btns[k];
      }
    }
    for (k = parts.nbtn - 1; k >= 0; k--) {
      if (parts.btns[k]->visible && !dlg_is_primary_btn(parts.btns[k]->name)) {
        ord[nord++] = parts.btns[k];
      }
    }
    for (k = 0; k < nord; k++) {
      bw[k] = dlg_btn_pref_w(ord[k], min_btn_w);
      total_w += bw[k];
    }
    if (nord > 1) total_w += (nord - 1) * gap;
    /* 如果所有按钮加起来宽过弹窗当前宽度：优先在屏幕允许范围内撑宽弹窗，否则按比例收敛 */
    if (total_w > max_row_w) {
      int32_t need_dw = total_w + 2 * pad;
      int32_t max_dw = (dlg->parent != NULL && dlg->parent->w > SC(40))
                           ? (dlg->parent->w - SC(24))
                           : need_dw;
      if (need_dw <= max_dw) {
        char wb[24], hb[24];
        dlg->w = need_dw;
        if (dlg->parent != NULL && dlg->parent->w > dlg->w) {
          dlg->x = (dlg->parent->w - dlg->w) / 2;
        }
        tk_snprintf(wb, sizeof(wb), "%d", (int)dlg->w);
        tk_snprintf(hb, sizeof(hb), "%d", (int)dlg->h);
        widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
        if (parts.title != NULL) {
          dlg_pin(parts.title, pad, pad, tk_max(SC(60), dlg->w - 2 * pad), parts.title->h);
        }
      } else {
        int32_t avail_btns = tk_max(SC(80), max_row_w - (nord > 1 ? (nord - 1) * gap : 0));
        int32_t sum_bw = total_w - (nord > 1 ? (nord - 1) * gap : 0);
        for (k = 0; k < nord; k++) {
          bw[k] = tk_max(SC(60), (bw[k] * avail_btns) / tk_max(1, sum_bw));
          widget_set_prop_bool(ord[k], WIDGET_PROP_ELLIPSES, TRUE);
        }
      }
    }
    row_y = tk_max(top, dlg->h - pad - btn_h);
    x = dlg->w - pad;
    for (k = 0; k < nord; k++) {
      x -= bw[k];
      dlg_pin(ord[k], x, row_y, bw[k], btn_h);
      x -= gap;
    }
    bottom = row_y - gap;
  } else {
    bottom = dlg->h - pad;
  }

  /* 5) 中间那几块填满「标题下面 ~ 按钮上面」 */
  avail = bottom - top;
  for (k = 0; k < parts.nmid; k++) {
    if (dlg_is_grow(parts.mid[k])) ngrow++;
    else fixed += parts.mid[k]->h + gap;
  }
  gh = ngrow > 0 ? (avail - fixed) / ngrow : 0;
  if (gh < SC(28)) gh = SC(28);
  yy = top;
  for (k = 0; k < parts.nmid; k++) {
    int32_t h = dlg_is_grow(parts.mid[k]) ? gh : parts.mid[k]->h;
    if (h < SC(20)) h = SC(20);
    dlg_pin(parts.mid[k], pad, yy, tk_max(SC(60), dlg->w - 2 * pad), h);
    if (tk_str_eq(parts.mid[k]->vt->type, WIDGET_TYPE_SCROLL_VIEW)) {
      relayout_scroll_bar(parts.mid[k]);
    }
    yy += h + gap;
  }
  widget_invalidate_force(dlg, NULL);
}

static widget_t* open_dialog_ex(const char* name, bool_t auto_fit) {
  widget_t* dlg;
  marquee_stop();
  dlg = window_open(name);
  if (dlg != NULL) {
    i18n_apply_tree(dlg); /* XML 里的英文 key -> 当前语言 */
    {
      /* dlg_confirm 现在有三个按钮位（取消 / 只停止 / 挪到回收），
         「只停止」只有 M02（批量删）用得上，别的确认框默认藏起来且设为不敏感
         （AWTK 命中测试不会跳过仅 visible=FALSE 的控件，会挡住底下的 btn_cancel）。 */
      widget_t* bs = widget_lookup(dlg, "btn_stop", TRUE);
      if (bs != NULL) {
        widget_set_visible(bs, FALSE);
        widget_set_sensitive(bs, FALSE);
      }
    }
    style_scale_apply_tree(dlg);
    if (s_scale > 0.01f && s_scale != 1.0f) {
      dlg_geom_scale_t g;
      g.root = dlg;
      g.k = s_scale;
      widget_foreach(dlg, dlg_scale_geom_visit, &g);
      {
        int32_t dw = (int32_t)((float)dlg->w * s_scale + 0.5f);
        int32_t dh = (int32_t)((float)dlg->h * s_scale + 0.5f);
        char wb[24], hb[24];
        tk_snprintf(wb, sizeof(wb), "%d", dw);
        tk_snprintf(hb, sizeof(hb), "%d", dh);
        /* 窗口自己的尺寸也得写进布局参数：只改 w/h 字段的话，
           下一次 relayout 会按 XML 里那个 680x600 打回去，里面多出来的部分就掉到窗口外 */
        widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
        dlg->w = dw;
        dlg->h = dh;
      }
    }
    if (auto_fit) dlg_fit(dlg); /* 按钮按窗口大小重排（不重排就会掉到窗口外面） */
    widget_invalidate_force(dlg, NULL);
    /* 开发用：PIGUI_POS=1 也把弹窗的位上打一遍（真鼠标测需等布局算完） */
    if (platform_env_get_bool("PIGUI_POS")) widget_add_timer(dlg, pos_dlg_timer, 80);
  }
  return dlg;
}

static widget_t* open_dialog(const char* name) {
  return open_dialog_ex(name, TRUE);
}

/* 看图器自己排版，不走 dlg_fit */
static widget_t* open_dialog_no_fit(const char* name) {
  return open_dialog_ex(name, FALSE);
}

static void image_viewer_report_error(const char* path) {
  add_system_item_f(TR("Cannot open image: %s"), path);
}

static const image_viewer_host_t s_image_viewer_host = {
    open_dialog_no_fit,
    dlg_pin,
    set_text_safe,
    image_viewer_report_error,
    app_scale
};

/* 重算尺标 + 改字号 + 重绘现有界面（不用重启）。
 * 千万别换主题：assets_manager_set_theme() 会 clear_all_cache（样式数据被释放、
 * font_manager 还 unload_all 把回退链摘掉），活着控件手里的旧样式指针全成野指针，
 * 实测连续缩放二十来次必崩。这里只往控件身上覆盖字号（见 style_scale.h）。 */
/* 缩放一挡到底卡在哪：分两段量——重排（销毁重建全部消息行）和重绘（新字号的字模光栅）。
 * 窗口自己的 EVT_AFTER_PAINT 在子控件都画完之后发，所以重绘那段量的是真的“界面不能动”。 */
static int64_t s_zoom_paint_from = 0;
static int64_t s_zoom_t_end = 0;
static bool_t s_zoom_paint_wait = FALSE;

static ret_t on_win_after_paint(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_zoom_paint_wait) {
    int64_t t = now_ms();
    s_zoom_paint_wait = FALSE;
    log_debug("piGui: 缩放耗时：重排=%lldms 重绘=%lldms\n", (long long)(s_zoom_t_end - s_zoom_paint_from),
              (long long)(t - s_zoom_t_end));
  }
  return RET_OK;
}

static void scale_apply_now(void) {
  static bool_t s_in_apply = FALSE;
  widget_t* sv = a.sv_chat;
  int32_t old_total = a.chat.total_h;
  int32_t old_off = sv != NULL ? (int32_t)SCROLL_VIEW(sv)->yoffset : 0;
  const bool_t zdbg = platform_env_get_bool("PIGUI_DEBUG");
  int64_t t0 = now_ms(), t1 = t0, t2 = t0, t3 = t0;
  bool_t old_follow = a.chat.follow;

  if (s_in_apply) return; /* 快捷键和 DPI 轮询可能碰一起，不可重入 */
  s_in_apply = TRUE;

  if (a.win == NULL) {
    style_scale_set(s_scale);
    s_in_apply = FALSE;
    return;
  }
  style_scale_set(s_scale);
  if (a.win != NULL) style_scale_dump(a.win);
  if (zdbg) {
    log_debug("piGui: 缩放生效 比例=%.2f font_scale=%.2f（%d像素→%d像素）\n", s_scale,
              system_info()->font_scale, (int32_t)TK_DEFAULT_FONT_SIZE,
              (int32_t)(system_info()->font_scale * (float_t)TK_DEFAULT_FONT_SIZE + 0.5f));
  }
  /* 先按新比例重排窗口框架（侧栏/聊天区/顶栏/输入区），拿到新的 sv_chat->w 和 sv_sessions->w
   * 后再重建聊天行和侧栏行，否则缩放大/缩小时行宽全部停留在旧尺寸上导致错位。 */
  relayout_window();
  if (sv != NULL) chat_destroy_rows(sv);
  chat_set_scale(s_scale);
  if (a.sv_chat != NULL) chat_set_width(&(a.chat), a.sv_chat->w);
  chat_rebuild(&(a.chat));
  t1 = now_ms();
  /* 保持原来的阅读位置（按比例），不要一律跳到底 */
  if (old_follow) {
    /* 缩放前就在底部：直接贴回底部。按比例换算在取整误差下往往不等于
       new_total - sv->h，会把跟底意外断开。 */
    chat_scroll_to_bottom(&(a.chat));
    a.chat.follow = TRUE;
    update_jump_hint();
  } else {
    if (sv != NULL && old_total > 0 && a.chat.total_h > 0) {
      int32_t off = (int32_t)(((int64_t)old_off * a.chat.total_h) / old_total);
      scroll_view_set_offset(sv, 0, off);
    }
    a.chat.follow = FALSE; /* chat_rebuild 中间一律跳到底过（chat.c），在读历史得还回去 */
    update_jump_hint();
  }
  refresh_sidebar_now();
  update_side_foot();
  update_header();
  t2 = now_ms();
  /* 动态建的控件已经按新比例盖过了，这里把静态控件（按钮、输入框、标题…）也盖一遍 */
  style_scale_apply_tree(a.win);
  if (a.win != NULL) style_scale_dump(a.win);
  widget_invalidate_force(a.win, NULL);
  t3 = now_ms();
  if (zdbg) {
    /* 重建聊天行（Markdown 重新排版 + 建控件）几乎都是大头；字模光栅在下一步的重绘里 */
    log_debug("piGui: 缩放阶段：重建聊天行=%lldms 侧栅+排版=%lldms 样式=%lldms 小计=%lldms\n",
              (long long)(t1 - t0), (long long)(t2 - t1), (long long)(t3 - t2),
              (long long)(t3 - t0));
    s_zoom_paint_from = t0;
    s_zoom_t_end = t3;
    s_zoom_paint_wait = TRUE;
  }
  {
    static int32_t s_n = 0;
    char tag[40];
    s_n++;
    tk_snprintf(tag, sizeof(tag), "第%d次缩放后", s_n);
    platform_mem_probe(tag); /* PIGUI_MEM=1：看不停缩放是不是一路涨 */
  }
  s_in_apply = FALSE;
}

/* 重活（销毁重建全部消息行）不在按键栈里干：记个待办，泵里等手停了再做。
 * 连按 Ctrl+= 时只重排一次，不然每按一次都要把几百行重新排一遍，手都点不动。 */
static void scale_apply(void) {
  if (a.win == NULL) {
    style_scale_set(s_scale);
    return;
  }
  style_scale_set(s_scale);
  chat_set_scale(s_scale);
  s_scale_pending = TRUE;
  s_scale_at = get_time_ms64() + 150;
}

/* 刚开窗时样式还没解析，读回来的字号是 0（原始值就记不上，那些控件永远不会缩放）。
 * 画过一遍之后再扫一次树补上，一次就够。 */
static ret_t scale_fixup_timer(const timer_info_t* timer) {
  (void)timer;
  if (a.win != NULL) {
    style_scale_apply_tree(a.win);
    if (a.sv_chat != NULL) style_scale_apply_tree(a.sv_chat);
    if (a.sv_sessions != NULL) style_scale_apply_tree(a.sv_sessions);
    widget_invalidate_force(a.win, NULL);
  }
  return RET_REMOVE;
}

static void scale_zoom(float delta) {
  int32_t pct;
  if (delta == 0) return;
  s_user_zoom = s_user_zoom + delta;
  if (s_user_zoom < 0.6f) s_user_zoom = 0.6f;
  if (s_user_zoom > 2.0f) s_user_zoom = 2.0f;
  scale_compute();
  pct = (int32_t)(s_user_zoom * 100.0f + 0.5f);
  scale_percent_write_file(pct);
  scale_apply();
  add_system_item_f(TR("Font size %d%% (screen DPI %d%%)"), pct, (int32_t)(s_dpi * 100.0f + 0.5f));
}

static void scale_reset(void) {
  int32_t pct;
  s_user_zoom = 1.0f;
  scale_compute();
  pct = (int32_t)(s_user_zoom * 100.0f + 0.5f);
  scale_percent_write_file(pct);
  scale_apply();
  add_system_item_f(TR("Font size reset: %d%% (screen DPI %d%%)"), pct, (int32_t)(s_dpi * 100.0f + 0.5f));
}

/* 跳屏 / 改系统缩放：DPI 变了就重算比例并重绘；重新最大化让客户区适配新屏 */
static ret_t dpi_timer(const timer_info_t* info) {
  float d = a.win != NULL ? platform_get_window_dpi_scale() : 0;
  (void)info;
  if (d > 0.5f && (d - s_dpi > 0.01f || s_dpi - d > 0.01f)) {
    log_debug("piGui: 屏幕 DPI 变 %.2f -> %.2f\n", s_dpi, d);
    scale_compute();
    scale_apply();
    platform_maximize_window();
  }
  return RET_REPEAT;
}

/* 把缩放后的主题写到 res/assets/pis<N>/raw/styles/default.xml，并切到该主题 */



