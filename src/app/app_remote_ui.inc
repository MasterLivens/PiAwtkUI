/* 远程文件夹选择器、远端主机管理、本机 Hub 服务卡片、mDNS 与关于/升级弹窗 */
/* ==================== 远程文件夹选择器 ====================
 * 先在位置菜单里选远程主机，再在 dlg_remote_folder 里浏览/新建/选择目录；
 * 选好后按跨机器会话流程启动远端 pi。协议动作见 pigui-agent.js 的 list_dirs/mkdir。 */
typedef struct _rf_state_t {
  widget_t* dlg;
  char host[128];
  char path[1024];
  char parent[1024];
  char home[1024];
  char sel[1024]; /* 当前选中目录（空 = 未选，Select folder 用当前目录） */
  uint64_t last_click_ms;
  remote_dir_t* dirs;
  int32_t n;
} rf_state_t;
static rf_state_t s_rf;
static ret_t on_rf_dir_click(void* ctx, event_t* e);
static void rf_apply_row_sel(widget_t* row, bool_t sel);

static void rf_free_dirs(void) {
  remote_dirs_free(s_rf.dirs, s_rf.n);
  s_rf.dirs = NULL;
  s_rf.n = 0;
}

static void rf_clear_state(void) {
  rf_free_dirs();
  s_rf.host[0] = '\0';
  s_rf.path[0] = '\0';
  s_rf.parent[0] = '\0';
  s_rf.home[0] = '\0';
  s_rf.sel[0] = '\0';
  s_rf.last_click_ms = 0;
}

static void rf_buf_append(char* out, size_t cap, size_t* n, const char* s, size_t len) {
  size_t room;
  if (out == NULL || cap == 0 || s == NULL) return;
  if (*n >= cap - 1) return;
  room = cap - 1 - *n;
  if (len > room) len = room;
  memcpy(out + *n, s, len);
  *n += len;
  out[*n] = '\0';
}

/* 路径转面包屑：/home/livens -> "/ home / livens"；C:\Users\HP -> "C: / Users / HP" */
static void rf_format_breadcrumb(const char* path, char* out, size_t cap) {
  const char* p = path == NULL ? "" : path;
  bool_t unix_abs = (p[0] == '/') ? TRUE : FALSE;
  bool_t first = TRUE;
  size_t n = 0;
  if (out == NULL || cap == 0) return;
  out[0] = '\0';
  if (*p == '\0') {
    tk_strncpy(out, "/", cap - 1);
    return;
  }
  if (unix_abs) rf_buf_append(out, cap, &n, "/ ", 2);
  while (*p != '\0') {
    const char* s;
    size_t len;
    while (*p == '/' || *p == '\\') p++;
    if (*p == '\0') break;
    s = p;
    while (*p != '\0' && *p != '/' && *p != '\\') p++;
    len = (size_t)(p - s);
    if (!first) rf_buf_append(out, cap, &n, " / ", 3);
    rf_buf_append(out, cap, &n, s, len);
    first = FALSE;
  }
  if (first) tk_strncpy(out, unix_abs ? "/" : "", cap - 1);
}

static void rf_update_ui(void) {
  widget_t* dlg = s_rf.dlg;
  widget_t* host_lb;
  widget_t* prefix_lb;
  widget_t* chip;
  widget_t* path_lb;
  widget_t* up_btn;
  char crumb[1400];
  if (dlg == NULL) return;
  host_lb = widget_lookup(dlg, "lb_rf_host", TRUE);
  prefix_lb = widget_lookup(dlg, "lb_rf_host_prefix", TRUE);
  chip = widget_lookup(dlg, "rf_host_chip", TRUE);
  if (prefix_lb != NULL) widget_set_text_utf8(prefix_lb, TR("Remote host:"));
  if (host_lb != NULL) widget_set_text_utf8(host_lb, s_rf.host);
  if (chip != NULL && prefix_lb != NULL && host_lb != NULL) {
    int32_t pw = 0, hw = 0, max_host = SC(300);
    int32_t chip_w;
    float_t mw;
    if (prefix_lb->need_update_style) widget_update_style(prefix_lb);
    if (host_lb->need_update_style) widget_update_style(host_lb);
    mw = widget_measure_text(prefix_lb, prefix_lb->text.str);
    if (mw > 0.5f) pw = (int32_t)(mw + 0.5f) + SC(2);
    mw = widget_measure_text(host_lb, host_lb->text.str);
    if (mw > 0.5f) hw = (int32_t)(mw + 0.5f) + SC(2);
    if (hw > max_host) hw = max_host;
    if (pw < SC(40)) pw = SC(40);
    chip_w = SC(30) + pw + SC(6) + hw + SC(12);
    if (chip_w > dlg->w - SC(48)) chip_w = dlg->w - SC(48);
    dlg_pin(chip, SC(24), SC(58), chip_w, SC(30));
    dlg_pin(prefix_lb, SC(30), 0, pw, SC(30));
    dlg_pin(host_lb, SC(30) + pw + SC(6), 0, tk_max(SC(20), hw), SC(30));
  }
  path_lb = widget_lookup(dlg, "lb_rf_path", TRUE);
  if (path_lb != NULL) {
    rf_format_breadcrumb(s_rf.path, crumb, sizeof(crumb));
    widget_set_text_utf8(path_lb, crumb);
  }
  up_btn = widget_lookup(dlg, "btn_rf_up", TRUE);
  if (up_btn != NULL) {
    bool_t can_up = (s_rf.parent[0] != '\0' && !tk_str_eq(s_rf.parent, s_rf.path)) ? TRUE : FALSE;
    widget_set_enable(up_btn, can_up);
    widget_set_sensitive(up_btn, can_up);
  }
}

static void rf_set_status(const char* text) {
  widget_t* lb = NULL;
  if (s_rf.dlg == NULL) return;
  lb = widget_lookup(s_rf.dlg, "lb_rf_status", TRUE);
  if (lb != NULL) widget_set_text_utf8(lb, text == NULL ? "" : text);
}

static void rf_apply_row_sel(widget_t* row, bool_t sel) {
  widget_t* icon;
  widget_t* check;
  widget_t* sep;
  widget_t* bar;
  if (row == NULL) return;
  widget_use_style(row, sel ? "rf_row_sel" : "rf_row");
  icon = widget_lookup(row, "rf_ficon", TRUE);
  check = widget_lookup(row, "rf_check", TRUE);
  sep = widget_lookup(row, "rf_sep", TRUE);
  bar = widget_lookup(row, "rf_selbar", TRUE);
  if (icon != NULL) set_text_safe(icon, sel ? "\xf0\x9f\x93\x82" : "\xf0\x9f\x93\x81");
  if (check != NULL) widget_set_visible(check, sel);
  if (sep != NULL) widget_set_visible(sep, sel ? FALSE : TRUE);
  if (bar != NULL) widget_set_visible(bar, sel);
}

static void rf_populate_list(void) {
  widget_t* dlg = s_rf.dlg;
  widget_t* sv;
  widget_t* sb;
  int32_t i, y = 0;
  int32_t row_h = SC(44);
  if (dlg == NULL) return;
  sv = widget_lookup(dlg, "rf_list", TRUE);
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  if (s_rf.n <= 0) {
    widget_t* lb = label_create(sv, SC(34), SC(12), sv->w - SC(68), SC(24));
    if (lb != NULL) {
      widget_set_name(lb, "rf_empty");
      widget_use_style(lb, "t_meta");
      set_text_safe(lb, TR("No subfolders"));
    }
    y = SC(50);
  } else {
    for (i = 0; i < s_rf.n; i++) {
      remote_dir_t* d = &(s_rf.dirs[i]);
      widget_t* btn;
      widget_t* icon;
      widget_t* check;
      widget_t* sep;
      widget_t* bar;
      bool_t sel;
      if (d->name == NULL || d->name[0] == '\0') continue;
      btn = button_create(sv, 0, y, sv->w, row_h);
      if (btn == NULL) continue;
      widget_set_name(btn, "rf_dir");
      widget_use_style(btn, "rf_row");
      widget_set_text_utf8(btn, d->name);
      widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
      if (d->path != NULL) widget_set_prop_str(btn, "rfpath", d->path);
      sel = (s_rf.sel[0] != '\0' && d->path != NULL && tk_str_eq(s_rf.sel, d->path)) ? TRUE : FALSE;
      icon = label_create(btn, SC(14), 0, SC(24), row_h);
      if (icon != NULL) {
        widget_set_name(icon, "rf_ficon");
        widget_use_style(icon, "rf_folder_icon");
        widget_set_sensitive(icon, FALSE);
        set_text_safe(icon, "\xf0\x9f\x93\x81");
      }
      check = label_create(btn, btn->w - SC(38), 0, SC(24), row_h);
      if (check != NULL) {
        widget_set_name(check, "rf_check");
        widget_use_style(check, "rf_check");
        widget_set_sensitive(check, FALSE);
        set_text_safe(check, "\xe2\x9c\x93");
        widget_set_visible(check, FALSE);
      }
      sep = view_create(btn, SC(18), row_h - SC(1), tk_max(SC(10), btn->w - SC(36)), SC(1));
      if (sep != NULL) {
        widget_set_name(sep, "rf_sep");
        widget_use_style(sep, "rf_sep");
        widget_set_sensitive(sep, FALSE);
      }
      bar = view_create(btn, 0, SC(8), SC(3), row_h - SC(16));
      if (bar != NULL) {
        widget_set_name(bar, "rf_selbar");
        widget_use_style(bar, "rf_selbar");
        widget_set_sensitive(bar, FALSE);
        widget_set_visible(bar, FALSE);
      }
      rf_apply_row_sel(btn, sel);
      widget_on(btn, EVT_CLICK, on_rf_dir_click, NULL);
      y += row_h;
    }
  }
  scroll_view_set_virtual_h(sv, y + SC(6));
  scroll_view_set_offset(sv, 0, 0);
  sv_sync_bar(sv, y + SC(6));
  sb = sv_bar_of(sv);
  if (sb != NULL) widget_set_visible(sb, (y + SC(6) > sv->h) ? TRUE : FALSE);
}

static bool_t rf_fetch(const char* want_path, char** out_err) {
  const remote_host_t* h;
  remote_dir_t* dirs = NULL;
  int32_t n = 0;
  char* p = NULL;
  char* par = NULL;
  char* home = NULL;
  char* err = NULL;
  if (out_err != NULL) *out_err = NULL;
  h = remote_host_find(s_rf.host);
  if (h == NULL) {
    if (out_err != NULL) *out_err = xstrdup("remote host not found");
    return FALSE;
  }
  if (!remote_list_dirs(h, want_path, &p, &par, &home, &dirs, &n, &err)) {
    if (out_err != NULL) *out_err = xstrdup(err == NULL ? "failed to list folders" : err);
    TKMEM_FREE(err);
    TKMEM_FREE(p);
    TKMEM_FREE(par);
    TKMEM_FREE(home);
    remote_dirs_free(dirs, n);
    return FALSE;
  }
  rf_free_dirs();
  s_rf.dirs = dirs;
  s_rf.n = n;
  tk_strncpy(s_rf.path, p == NULL ? "" : p, sizeof(s_rf.path) - 1);
  tk_strncpy(s_rf.parent, par == NULL ? "" : par, sizeof(s_rf.parent) - 1);
  tk_strncpy(s_rf.home, home == NULL ? "" : home, sizeof(s_rf.home) - 1);
  s_rf.path[sizeof(s_rf.path) - 1] = '\0';
  s_rf.parent[sizeof(s_rf.parent) - 1] = '\0';
  s_rf.home[sizeof(s_rf.home) - 1] = '\0';
  TKMEM_FREE(p);
  TKMEM_FREE(par);
  TKMEM_FREE(home);
  return TRUE;
}

static ret_t rf_restyle_visit(void* ctx, const void* data) {
  widget_t* w = WIDGET(data);
  const char* path;
  (void)ctx;
  if (w == NULL || w->name == NULL || !tk_str_eq(w->name, "rf_dir")) return RET_OK;
  path = widget_get_prop_str(w, "rfpath", NULL);
  rf_apply_row_sel(w, (path != NULL && s_rf.sel[0] != '\0' && tk_str_eq(path, s_rf.sel)) ? TRUE : FALSE);
  return RET_OK;
}

static void rf_restyle_rows(void) {
  widget_t* sv = NULL;
  if (s_rf.dlg == NULL) return;
  sv = widget_lookup(s_rf.dlg, "rf_list", TRUE);
  if (sv != NULL) widget_foreach(sv, rf_restyle_visit, NULL);
  widget_invalidate_force(s_rf.dlg, NULL);
}

static void rf_navigate(const char* want_path) {
  char* err = NULL;
  if (!rf_fetch(want_path, &err)) {
    char msg[1200];
    tk_snprintf(msg, sizeof(msg), TR("Cannot open remote folder: %s"),
                err == NULL ? "?" : err);
    TKMEM_FREE(err);
    if (s_rf.dlg != NULL)
      rf_set_status(msg);
    else {
      add_system_item(msg);
      dialog_toast(msg, 3000);
    }
    return;
  }
  s_rf.sel[0] = '\0';
  s_rf.last_click_ms = 0;
  if (s_rf.dlg != NULL) {
    rf_populate_list();
    rf_update_ui();
    rf_set_status("");
  }
}

static void rf_close_dialog(void) {
  widget_t* dlg = s_rf.dlg;
  s_rf.dlg = NULL;
  if (dlg != NULL) window_close(dlg);
  rf_clear_state();
}

static ret_t on_rf_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_rf.dlg = NULL;
  rf_clear_state();
  return RET_OK;
}

static ret_t on_rf_dlg_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_ESCAPE) {
    rf_close_dialog();
    return RET_STOP;
  }
  return RET_OK;
}

static widget_t* rf_row_widget(widget_t* w) {
  while (w != NULL) {
    if (w->name != NULL && tk_str_eq(w->name, "rf_dir")) return w;
    w = w->parent;
  }
  return NULL;
}

static ret_t on_rf_dir_click(void* ctx, event_t* e) {
  widget_t* row = e == NULL ? NULL : rf_row_widget(WIDGET(e->target));
  const char* path = row == NULL ? NULL : widget_get_prop_str(row, "rfpath", NULL);
  uint64_t now;
  (void)ctx;
  if (path == NULL || path[0] == '\0') return RET_STOP;
  now = now_ms();
  if (s_rf.sel[0] != '\0' && tk_str_eq(s_rf.sel, path) && now >= s_rf.last_click_ms &&
      now - s_rf.last_click_ms <= 600) {
    char want[1024];
    tk_strncpy(want, path, sizeof(want) - 1);
    want[sizeof(want) - 1] = '\0';
    rf_navigate(want);
    return RET_STOP;
  }
  tk_strncpy(s_rf.sel, path, sizeof(s_rf.sel) - 1);
  s_rf.sel[sizeof(s_rf.sel) - 1] = '\0';
  s_rf.last_click_ms = now;
  rf_restyle_rows();
  return RET_STOP;
}

static ret_t on_rf_up_click(void* ctx, event_t* e) {
  char want[1024];
  (void)ctx;
  (void)e;
  if (s_rf.parent[0] == '\0' || tk_str_eq(s_rf.parent, s_rf.path)) return RET_OK;
  tk_strncpy(want, s_rf.parent, sizeof(want) - 1);
  want[sizeof(want) - 1] = '\0';
  rf_navigate(want);
  return RET_OK;
}

static ret_t on_rf_refresh_click(void* ctx, event_t* e) {
  char want[1024];
  (void)ctx;
  (void)e;
  if (s_rf.path[0] == '\0') return RET_OK;
  tk_strncpy(want, s_rf.path, sizeof(want) - 1);
  want[sizeof(want) - 1] = '\0';
  rf_navigate(want);
  return RET_OK;
}

static void rf_new_commit(void) {
  widget_t* dlg = top_dialog("dlg_input");
  widget_t* ed = dlg == NULL ? NULL : widget_lookup(dlg, "ed_value", TRUE);
  char name[512] = {0};
  char* s = name;
  size_t len;
  const remote_host_t* h = NULL;
  char* newpath = NULL;
  char* err = NULL;
  char created[1024];
  if (ed != NULL) widget_get_text_utf8(ed, name, sizeof(name));
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  len = strlen(s);
  while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
    s[--len] = '\0';
  }
  if (len == 0) {
    dialog_toast(TR("Folder name cannot be empty"), 2500);
    return;
  }
  if (dlg != NULL) window_close(dlg);
  if (s_rf.host[0] == '\0' || s_rf.path[0] == '\0') return;
  h = remote_host_find(s_rf.host);
  if (h == NULL) return;
  if (!remote_mkdir(h, s_rf.path, s, &newpath, &err)) {
    char msg[1024];
    tk_snprintf(msg, sizeof(msg), TR("New folder failed: %s"), err == NULL ? "?" : err);
    TKMEM_FREE(err);
    if (s_rf.dlg != NULL) rf_set_status(msg);
    dialog_toast(msg, 3000);
    return;
  }
  tk_strncpy(created, newpath == NULL ? "" : newpath, sizeof(created) - 1);
  created[sizeof(created) - 1] = '\0';
  TKMEM_FREE(newpath);
  if (!rf_fetch(created, &err)) {
    char msg[1200];
    tk_snprintf(msg, sizeof(msg), TR("Cannot open remote folder: %s"),
                err == NULL ? "?" : err);
    TKMEM_FREE(err);
    if (s_rf.dlg != NULL) rf_set_status(msg);
    return;
  }
  s_rf.sel[0] = '\0';
  s_rf.last_click_ms = 0;
  if (s_rf.dlg != NULL) {
    char msg[1100];
    tk_snprintf(msg, sizeof(msg), TR("New folder created: %s"), created);
    rf_populate_list();
    rf_update_ui();
    rf_set_status(msg);
  }
}

static ret_t on_rf_new_ok(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  rf_new_commit();
  return RET_STOP;
}

static ret_t on_rf_new_cancel(void* ctx, event_t* e) {
  widget_t* dlg = top_dialog("dlg_input");
  (void)ctx;
  (void)e;
  if (dlg != NULL) window_close(dlg);
  return RET_OK;
}

static ret_t on_rf_new_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER) {
    rf_new_commit();
    return RET_STOP;
  }
  if (ke->key == TK_KEY_ESCAPE) {
    widget_t* dlg = top_dialog("dlg_input");
    if (dlg != NULL) window_close(dlg);
    return RET_STOP;
  }
  return RET_OK;
}

static ret_t on_rf_new_click(void* ctx, event_t* e) {
  widget_t* dlg;
  widget_t* ed;
  widget_t* ok_btn;
  widget_t* cancel_btn;
  (void)ctx;
  (void)e;
  if (s_rf.dlg == NULL || s_rf.path[0] == '\0') return RET_OK;
  dlg = open_dialog("dlg_input");
  if (dlg == NULL) return RET_OK;
  disable_im_recursive(dlg);
  set_dialog_text(dlg, "lb_title", TR("New folder"));
  ed = widget_lookup(dlg, "ed_value", TRUE);
  if (ed != NULL) {
    widget_set_text_utf8(ed, "");
    edit_set_tips(ed, TR("Folder name"));
    widget_set_focused(ed, TRUE);
    input_method_request(input_method(), ed);
    widget_on(ed, EVT_KEY_DOWN, on_rf_new_key, NULL);
  }
  ok_btn = widget_lookup(dlg, "btn_ok", TRUE);
  cancel_btn = widget_lookup(dlg, "btn_cancel", TRUE);
  if (ok_btn != NULL) widget_on(ok_btn, EVT_CLICK, on_rf_new_ok, NULL);
  if (cancel_btn != NULL) widget_on(cancel_btn, EVT_CLICK, on_rf_new_cancel, NULL);
  return RET_OK;
}

static ret_t on_rf_select_click(void* ctx, event_t* e) {
  char dir[1024];
  char host[128];
  const char* chosen = (s_rf.sel[0] != '\0') ? s_rf.sel : s_rf.path;
  (void)ctx;
  (void)e;
  if (chosen[0] == '\0' || s_rf.host[0] == '\0') return RET_OK;
  tk_strncpy(dir, chosen, sizeof(dir) - 1);
  dir[sizeof(dir) - 1] = '\0';
  tk_strncpy(host, s_rf.host, sizeof(host) - 1);
  host[sizeof(host) - 1] = '\0';
  rf_close_dialog();
  log_debug("piGui: 选择远程文件夹 host=%s dir=%s\n", host, dir);
  catalog_add_project_host(&(a.catalog), dir, host);
  start_process_host(dir, host);
  refresh_sidebar_now();
  return RET_OK;
}

static void remote_folder_open(const char* host_name) {
  const remote_host_t* h;
  widget_t* dlg;
  widget_t* btn;
  char* err = NULL;
  if (host_name == NULL || host_name[0] == '\0') return;
  if (s_rf.dlg != NULL) return;
  h = remote_host_find(host_name);
  if (h == NULL) {
    add_system_item_f(TR("Cannot open remote folder: %s"), TR("remote host not found"));
    return;
  }
  rf_clear_state();
  tk_strncpy(s_rf.host, host_name, sizeof(s_rf.host) - 1);
  if (!rf_fetch("", &err)) {
    char msg[1200];
    tk_snprintf(msg, sizeof(msg), TR("Cannot open remote folder: %s"), err == NULL ? "?" : err);
    TKMEM_FREE(err);
    add_system_item(msg);
    dialog_toast(msg, 3000);
    rf_clear_state();
    return;
  }
  dlg = open_dialog_no_fit("dlg_remote_folder");
  if (dlg == NULL) {
    rf_clear_state();
    return;
  }
  disable_im_recursive(dlg);
  s_rf.dlg = dlg;
  set_dialog_text(dlg, "lb_title", TR("Choose a folder"));
  btn = widget_lookup(dlg, "btn_rf_up", TRUE);
  if (btn != NULL) {
    char buf[128];
    tk_snprintf(buf, sizeof(buf), "\xe2\x86\x91  %s", TR("Up"));
    widget_set_text_utf8(btn, buf);
    widget_on(btn, EVT_CLICK, on_rf_up_click, NULL);
  }
  btn = widget_lookup(dlg, "btn_rf_new", TRUE);
  if (btn != NULL) {
    char buf[128];
    tk_snprintf(buf, sizeof(buf), "+  %s", TR("New folder"));
    widget_set_text_utf8(btn, buf);
    widget_on(btn, EVT_CLICK, on_rf_new_click, NULL);
  }
  btn = widget_lookup(dlg, "btn_rf_cancel", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_close_dialog, NULL);
  btn = widget_lookup(dlg, "btn_rf_ok", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_rf_select_click, NULL);
  /* 底部四个按钮按实际文案测宽排布，避免多语言/高 DPI 下文字越界 */
  {
    widget_t* b_up = widget_lookup(dlg, "btn_rf_up", TRUE);
    widget_t* b_new = widget_lookup(dlg, "btn_rf_new", TRUE);
    widget_t* b_cancel = widget_lookup(dlg, "btn_rf_cancel", TRUE);
    widget_t* b_ok = widget_lookup(dlg, "btn_rf_ok", TRUE);
    int32_t pad = SC(24);
    int32_t gap = SC(10);
    int32_t y = (b_ok != NULL) ? b_ok->y : (dlg->h - SC(54));
    int32_t bh = (b_ok != NULL && b_ok->h > 0) ? b_ok->h : SC(38);
    int32_t w_up = dlg_btn_pref_w(b_up, SC(96));
    int32_t w_new = dlg_btn_pref_w(b_new, SC(120));
    int32_t w_cancel = dlg_btn_pref_w(b_cancel, SC(96));
    int32_t w_ok = dlg_btn_pref_w(b_ok, SC(124));
    int32_t need = w_up + w_new + w_cancel + w_ok + gap * 3;
    int32_t avail = tk_max(SC(200), dlg->w - 2 * pad);
    if (need > avail) {
      int32_t budget = tk_max(SC(160), avail - gap * 3);
      int32_t sum = tk_max(1, w_up + w_new + w_cancel + w_ok);
      w_up = tk_max(SC(56), (w_up * budget) / sum);
      w_new = tk_max(SC(64), (w_new * budget) / sum);
      w_cancel = tk_max(SC(56), (w_cancel * budget) / sum);
      w_ok = tk_max(SC(64), budget - w_up - w_new - w_cancel);
      if (b_up != NULL) widget_set_prop_bool(b_up, WIDGET_PROP_ELLIPSES, TRUE);
      if (b_new != NULL) widget_set_prop_bool(b_new, WIDGET_PROP_ELLIPSES, TRUE);
      if (b_cancel != NULL) widget_set_prop_bool(b_cancel, WIDGET_PROP_ELLIPSES, TRUE);
      if (b_ok != NULL) widget_set_prop_bool(b_ok, WIDGET_PROP_ELLIPSES, TRUE);
    }
    if (b_up != NULL) dlg_pin(b_up, pad, y, w_up, bh);
    if (b_new != NULL) dlg_pin(b_new, pad + w_up + gap, y, w_new, bh);
    if (b_ok != NULL) dlg_pin(b_ok, dlg->w - pad - w_ok, y, w_ok, bh);
    if (b_cancel != NULL) dlg_pin(b_cancel, dlg->w - pad - w_ok - gap - w_cancel, y, w_cancel, bh);
  }
  btn = widget_lookup(dlg, "btn_rf_close", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_close_dialog, NULL);
  btn = widget_lookup(dlg, "btn_rf_refresh", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_rf_refresh_click, NULL);
  {
    widget_t* sv = widget_lookup(dlg, "rf_list", TRUE);
    if (sv != NULL) {
      widget_on(sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, sv);
      sv_wire(sv);
    }
  }
  widget_on(dlg, EVT_KEY_DOWN, on_rf_dlg_key, NULL);
  widget_on(dlg, EVT_DESTROY, on_rf_dlg_destroy, NULL);
  rf_populate_list();
  rf_update_ui();
  rf_set_status("");
  log_debug("piGui: 打开远程文件夹选择器 host=%s path=%s dirs=%d\n", s_rf.host, s_rf.path,
            (int)s_rf.n);
}

/* 「打开」（左边竖栏最上）= 选一个新的文件夹，在那个文件夹里开会话。
 * 要在已经打开的项目里新建会话，用侧栏项目行右边的「+」（或 Ctrl+N）。 */
static ret_t on_btn_folder(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  log_debug("piGui: 按了「打开」（左边最上那个）：选一个文件夹，在那个文件夹里开 pi\n");
  add_folder_start();
  return RET_OK;
}

static ret_t on_btn_refresh(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  catalog_rescan();
  remote_catalog_refresh_async();
  return RET_OK;
}

/* ==================== 远端主机管理界面 ==================== */

static widget_t* s_remote_dlg = NULL;
static widget_t* s_remote_edit_dlg = NULL;
static widget_t* s_quit_dlg = NULL;
static char s_remote_edit_old[128] = "";
static char s_remote_del_name[128] = "";
static remote_disc_t* s_disc_list = NULL;
static int32_t s_disc_n = 0;
static tk_thread_t* s_disc_thread = NULL;
static tk_mutex_t* s_disc_lock = NULL;
static bool_t s_disc_scanning = FALSE;
static bool_t s_disc_pending = FALSE;
static bool_t s_disc_new_ready = FALSE;
static remote_disc_t* s_disc_new_list = NULL;
static int32_t s_disc_new_n = 0;
static bool_t s_local_probe_valid = FALSE;
static int32_t s_local_probe_port = 0;
static char s_local_probe_token[192] = "";
static bool_t s_local_probe_online = FALSE;
static char s_local_probe_detail[512] = "";
typedef struct _remote_probe_job_t {
  bool_t for_edit;
  bool_t is_start;
  bool_t is_local_card;
  uint64_t gen;
  char name[128];
  remote_host_t host;
  bool_t done;
  bool_t ok;
  char* info;
  char* err;
  tk_mutex_t* lock;
} remote_probe_job_t;
static remote_probe_job_t* s_probe_job = NULL;
static tk_thread_t* s_probe_thread = NULL;
static uint64_t s_redit_gen = 0;
static bool_t remote_probe_start_ex(bool_t for_edit, bool_t is_start, bool_t is_local_card,
                                    uint64_t gen, const char* name, const char* host, int32_t port,
                                    const char* token);
#define REMOTE_STATUS_MAX 64
typedef struct _remote_status_t {
  char name[128];
  bool_t valid;
  bool_t online;
  char detail[512];
} remote_status_t;
static remote_status_t s_remote_status[REMOTE_STATUS_MAX];
static char s_local_port[16] = "";
static char s_local_token[192] = "";
static char s_local_ui_nonce[80] = "";
static int32_t s_local_ui_nonce_port = 0;
static void ui_nonce_load_file(int32_t port);
static void ui_nonce_save_file(int32_t port);
static bool_t s_local_cfg_loaded = FALSE;
static int32_t s_local_hub_port = REMOTE_DEFAULT_PORT;
static char s_local_hub_token[192] = "";
static bool_t s_local_hub_ready = FALSE;
static bool_t s_local_hub_external = FALSE;
static tk_thread_t* s_startup_probe_thread = NULL;

static remote_status_t* remote_status_find(const char* name, bool_t create) {
  int32_t i, free_i = -1;
  if (name == NULL || name[0] == '\0') return NULL;
  for (i = 0; i < REMOTE_STATUS_MAX; i++) {
    if (s_remote_status[i].name[0] != '\0' && tk_str_eq(s_remote_status[i].name, name)) {
      return &s_remote_status[i];
    }
    if (free_i < 0 && s_remote_status[i].name[0] == '\0') free_i = i;
  }
  if (!create || free_i < 0) return NULL;
  memset(&s_remote_status[free_i], 0, sizeof(s_remote_status[free_i]));
  tk_strncpy(s_remote_status[free_i].name, name, sizeof(s_remote_status[free_i].name) - 1);
  return &s_remote_status[free_i];
}

static void remote_status_set(const char* name, bool_t online, const char* detail) {
  remote_status_t* st = remote_status_find(name, TRUE);
  if (st == NULL) return;
  st->valid = TRUE;
  st->online = online;
  tk_strncpy(st->detail, detail == NULL ? "" : detail, sizeof(st->detail) - 1);
}

static void remote_status_invalidate(const char* name) {
  remote_status_t* st = remote_status_find(name, FALSE);
  if (st != NULL) st->valid = FALSE;
}

static const char* remote_ev_host(event_t* e) {
  widget_t* w = (e == NULL) ? NULL : WIDGET(e->target);
  if (w == NULL) return NULL;
  return widget_get_prop_str(w, "rhost", NULL);
}

/* ping 信息第一行（agent v1 · os · user@host）；后面的 sessions 路径不往紧凑状态行里塞 */
static void remote_info_head(const char* info, char* out, size_t cap) {
  size_t n;
  if (out == NULL || cap == 0) return;
  out[0] = '\0';
  if (info == NULL) return;
  {
    const char* nl = strchr(info, '\n');
    n = nl == NULL ? strlen(info) : (size_t)(nl - info);
  }
  if (n >= cap) n = cap - 1;
  memcpy(out, info, n);
  out[n] = '\0';
}

/* 列表里的状态行更短：只要 agent v1 · os（user@host 留给详情/发现列表） */
static void remote_info_brief(const char* info, char* out, size_t cap) {
  const char* sep1;
  const char* sep2;
  size_t n;
  remote_info_head(info, out, cap);
  sep1 = strstr(out, " · ");
  sep2 = sep1 == NULL ? NULL : strstr(sep1 + 3, " · ");
  if (sep2 != NULL) {
    n = (size_t)(sep2 - out);
    if (n < cap) out[n] = '\0';
  }
}

static char* remote_dlg_field(widget_t* dlg, const char* name) {
  char buf[1024] = {0};
  widget_t* w = widget_lookup(dlg, name, TRUE);
  if (w != NULL) widget_get_text_utf8(w, buf, sizeof(buf));
  return xstrdup(buf);
}

static void remote_edit_set(widget_t* dlg, const char* name, const char* text) {
  widget_t* w = widget_lookup(dlg, name, TRUE);
  if (w != NULL) widget_set_text_utf8(w, text == NULL ? "" : text);
}

static void remote_gen_token(char* out, size_t cap) {
  static uint64_t seed = 0;
  static const char* hex = "0123456789abcdef";
  size_t i, n;
  if (out == NULL || cap == 0) return;
  if (seed == 0) seed = (uint64_t)now_epoch_ms() ^ (uint64_t)(uintptr_t)&seed;
  n = cap - 1;
  if (n > 24) n = 24;
  for (i = 0; i < n; i++) {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    out[i] = hex[(seed >> 33) & 0xF];
  }
  out[n] = '\0';
}

static const char* remote_net_host(const char* host) {
  const char* at = host == NULL ? NULL : strrchr(host, '@');
  return (at != NULL && at[1] != '\0') ? at + 1 : host;
}

static bool_t remote_is_local_host(const char* host) {
  const char* h = remote_net_host(host);
  return (ascii_ieq(h, "127.0.0.1") || ascii_ieq(h, "localhost") || tk_str_eq(h, "::1")) ? TRUE
                                                                                       : FALSE;
}

/* token 会嵌入远端启动命令（node -e / PowerShell），限定安全字符避免注入 */
static bool_t remote_token_safe(const char* token) {
  size_t i, n;
  if (token == NULL) return FALSE;
  n = strlen(token);
  if (n == 0 || n > 128) return FALSE;
  for (i = 0; i < n; i++) {
    unsigned char c = (unsigned char)token[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          c == '.' || c == '_' || c == '-'))
      return FALSE;
  }
  return TRUE;
}

static char* remote_agent_script_b64(void) {
  const char* root = app_res_root();
  char* path = (root != NULL && root[0] != '\0')
                   ? path_join(root, "assets/default/raw/agent/pigui-agent.js")
                   : xstrdup("res/assets/default/raw/agent/pigui-agent.js");
  char* data;
  char* b64 = NULL;
  size_t len = 0;
  if (path == NULL) return NULL;
  data = read_file_all(path, &len);
  TKMEM_FREE(path);
  if (data == NULL || len <= 0) {
    TKMEM_FREE(data);
    return NULL;
  }
  b64 = base64_encode(data, (int32_t)len);
  TKMEM_FREE(data);
  return b64;
}

static char* remote_tool_b64(const char* name) {
  const char* root = app_res_root();
  char* cands[4];
  int32_t i;
  char* data = NULL;
  char* out = NULL;
  cands[0] = (root != NULL && root[0] != '\0') ? xstrdupf("%s/../tools/%s", root, name) : NULL;
  cands[1] = (root != NULL && root[0] != '\0') ? xstrdupf("%s/../../tools/%s", root, name) : NULL;
  cands[2] = xstrdupf("tools/%s", name);
  cands[3] = NULL;
  for (i = 0; i < 3; i++) {
    size_t len = 0;
    if (cands[i] == NULL) continue;
    data = read_file_all(cands[i], &len);
    if (data != NULL && len > 0) {
      out = base64_encode(data, (int32_t)len);
      TKMEM_FREE(data);
      break;
    }
    TKMEM_FREE(data);
    data = NULL;
  }
  for (i = 0; i < 3; i++) TKMEM_FREE(cands[i]);
  return out;
}

static char* remote_ps_encoded(const char* script) {
  size_t i, n;
  unsigned char* buf;
  char* out;
  if (script == NULL) return NULL;
  n = strlen(script);
  buf = (unsigned char*)TKMEM_ALLOC(n * 2 + 2);
  if (buf == NULL) return NULL;
  for (i = 0; i < n; i++) {
    buf[i * 2] = (unsigned char)script[i];
    buf[i * 2 + 1] = 0;
  }
  buf[n * 2] = 0;
  buf[n * 2 + 1] = 0;
  out = base64_encode(buf, (int32_t)(n * 2));
  TKMEM_FREE(buf);
  return out;
}

static bool_t remote_run_process(char* const* argv, const char* input, char** out_text) {
  str_t out;
  int32_t code = -1;
  ret_t ret;
  str_init(&out, 0);
  ret = tk_process_run(NULL, argv, input, input == NULL ? 0 : (uint32_t)strlen(input), &out, 4000,
                       &code);
  if (out_text != NULL) *out_text = xstrdup(out.str == NULL ? "" : out.str);
  str_reset(&out);
  return (ret == RET_OK && code == 0) ? TRUE : FALSE;
}

#define LOCAL_AGENT_MAX 8
typedef struct _local_agent_t {
  tk_process_t* proc;
  int32_t port;
  char token[192];
} local_agent_t;
static local_agent_t s_local_agents[LOCAL_AGENT_MAX];
static tk_mutex_t* s_local_agent_lock = NULL;

static void local_agent_lock_ensure(void) {
  if (s_local_agent_lock == NULL) s_local_agent_lock = tk_mutex_create();
}

static void local_agent_cleanup_dead_unlocked(void) {
  int32_t i;
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL && !tk_process_is_alive(s_local_agents[i].proc)) {
      tk_process_destroy(s_local_agents[i].proc);
      memset(&s_local_agents[i], 0, sizeof(s_local_agents[i]));
    }
  }
}

static void local_agent_cleanup_dead(void) {
  local_agent_lock_ensure();
  if (s_local_agent_lock != NULL) tk_mutex_lock(s_local_agent_lock);
  local_agent_cleanup_dead_unlocked();
  if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
}

static local_agent_t* local_agent_find_port(int32_t port) {
  int32_t i;
  local_agent_t* found = NULL;
  local_agent_lock_ensure();
  if (s_local_agent_lock != NULL) tk_mutex_lock(s_local_agent_lock);
  local_agent_cleanup_dead_unlocked();
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL && s_local_agents[i].port == port) {
      found = &s_local_agents[i];
      break;
    }
  }
  if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
  return found;
}

static bool_t local_agent_has_live(void) {
  int32_t i;
  bool_t any = FALSE;
  local_agent_lock_ensure();
  if (s_local_agent_lock != NULL) tk_mutex_lock(s_local_agent_lock);
  local_agent_cleanup_dead_unlocked();
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL) any = TRUE;
  }
  if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
  return any;
}

static void local_agent_stop_all(void) {
  int32_t i;
  local_agent_lock_ensure();
  if (s_local_agent_lock != NULL) tk_mutex_lock(s_local_agent_lock);
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL) {
      tk_process_t* proc = s_local_agents[i].proc;
      s_local_agents[i].proc = NULL;
      tk_process_terminate(proc);
      tk_process_destroy(proc);
      memset(&s_local_agents[i], 0, sizeof(s_local_agents[i]));
    }
  }
  if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
  if (s_local_agent_lock != NULL) {
    tk_mutex_destroy(s_local_agent_lock);
    s_local_agent_lock = NULL;
  }
}

static void local_agent_detach_all(void) {
  int32_t i;
  local_agent_lock_ensure();
  if (s_local_agent_lock != NULL) tk_mutex_lock(s_local_agent_lock);
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL) {
      tk_process_t* proc = s_local_agents[i].proc;
      s_local_agents[i].proc = NULL;
      tk_process_detach(proc);
      memset(&s_local_agents[i], 0, sizeof(s_local_agents[i]));
    }
  }
  if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
}

static void local_service_load(void) {
  char* path;
  char* text;
  char* env_port;
  cJSON* root;
  if (s_local_cfg_loaded) return;
  s_local_cfg_loaded = TRUE;
  tk_strncpy(s_local_port, "8765", sizeof(s_local_port) - 1);
  env_port = platform_get_env("PIGUI_LOCAL_HUB_PORT");
  if (env_port != NULL) {
    int32_t ep = atoi(env_port);
    if (ep > 0 && ep <= 65535) tk_snprintf(s_local_port, sizeof(s_local_port), "%d", (int)ep);
    TKMEM_FREE(env_port);
  }
  s_local_token[0] = '\0';
  path = path_join(app_state_dir(), "local-service.json");
  if (path == NULL) return;
  text = read_file_all(path, NULL);
  TKMEM_FREE(path);
  if (text == NULL) return;
  root = cJSON_Parse(text);
  TKMEM_FREE(text);
  if (root == NULL) return;
  {
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, "port");
    if (cJSON_IsNumber(v) && v->valuedouble > 0 && v->valuedouble <= 65535) {
      tk_snprintf(s_local_port, sizeof(s_local_port), "%d", (int)v->valuedouble);
    }
    v = cJSON_GetObjectItemCaseSensitive(root, "token");
    if (cJSON_IsString(v) && v->valuestring != NULL) {
      tk_strncpy(s_local_token, v->valuestring, sizeof(s_local_token) - 1);
    }
  }
  cJSON_Delete(root);
  ui_nonce_load_file(atoi(s_local_port));
}

static void local_service_save_cfg(const char* port_s, const char* token) {
  char* base = app_state_dir();
  char* path;
  cJSON* root;
  char* text;
  if (base == NULL) return;
  path_ensure_dir(base);
  path = path_join(base, "local-service.json");
  TKMEM_FREE(base);
  if (path == NULL) return;
  root = cJSON_CreateObject();
  if (root == NULL) {
    TKMEM_FREE(path);
    return;
  }
  cJSON_AddNumberToObject(root, "port", atoi(port_s));
  cJSON_AddStringToObject(root, "token", token == NULL ? "" : token);
  text = cJSON_Print(root);
  cJSON_Delete(root);
  if (text != NULL) {
    write_file_all(path, text, strlen(text));
    cJSON_free(text);
  }
  TKMEM_FREE(path);
  tk_strncpy(s_local_port, port_s == NULL ? "8765" : port_s, sizeof(s_local_port) - 1);
  tk_strncpy(s_local_token, token == NULL ? "" : token, sizeof(s_local_token) - 1);
}

static char* ui_nonce_file_path(int32_t port) {
  char* base = app_state_dir();
  char* p = (base == NULL) ? NULL : xstrdupf("%s/ui-nonce-%d", base, (int)port);
  TKMEM_FREE(base);
  return p;
}

static void ui_nonce_load_file(int32_t port) {
  char* p;
  char* t;
  s_local_ui_nonce[0] = '\0';
  s_local_ui_nonce_port = port;
  p = ui_nonce_file_path(port);
  t = (p == NULL) ? NULL : read_file_all(p, NULL);
  TKMEM_FREE(p);
  if (t != NULL) {
    size_t n = strlen(t);
    while (n > 0 && (t[n - 1] == '\n' || t[n - 1] == '\r' || t[n - 1] == ' ' || t[n - 1] == '\t')) t[--n] = '\0';
    if (n > 0 && n < sizeof(s_local_ui_nonce)) {
      memcpy(s_local_ui_nonce, t, n);
      s_local_ui_nonce[n] = '\0';
    }
    TKMEM_FREE(t);
  }
}

static void ui_nonce_save_file(int32_t port) {
  char* p = ui_nonce_file_path(port);
  if (p != NULL) {
    write_file_all(p, s_local_ui_nonce, strlen(s_local_ui_nonce));
#ifdef _WIN32
    _chmod(p, _S_IREAD | _S_IWRITE);
#else
    chmod(p, 0600);
#endif
    TKMEM_FREE(p);
  }
  s_local_ui_nonce_port = port;
}

static void ensure_local_ui_nonce(void) {
  int32_t port = atoi(s_local_port);
  if (port <= 0) port = REMOTE_DEFAULT_PORT;
  if (s_local_ui_nonce_port != port) {
    /* 切换端口：重新加载/生成与该端口绑定的 nonce */
    ui_nonce_load_file(port);
  }
  if (s_local_ui_nonce[0] == '\0') {
    remote_gen_token(s_local_ui_nonce, sizeof(s_local_ui_nonce));
    ui_nonce_save_file(port);
  }
}

/* 与 pi.c 的 pi_env_set 同逻辑：给子进程环境表设置/替换一个键。 */
static char** ui_env_set(char** env, const char* key, const char* value) {
  size_t klen = strlen(key);
  int32_t n = 0;
  int32_t i = 0;
  char* item = NULL;
  char** ne = NULL;
  if (env != NULL) {
    while (env[n] != NULL) n++;
    for (i = 0; i < n;) {
      const char* e = env[i];
      bool_t match = TRUE;
      size_t j;
      for (j = 0; j < klen; j++) {
        char a = e[j];
        char b = key[j];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) {
          match = FALSE;
          break;
        }
      }
      if (match && e[klen] == '=') {
        TKMEM_FREE(env[i]);
        memmove(&env[i], &env[i + 1], sizeof(char*) * (size_t)(n - i));
        n--;
      } else {
        i++;
      }
    }
  }
  item = xstrdupf("%s=%s", key, value);
  if (item == NULL) return env;
  ne = (char**)TKMEM_REALLOC(env, sizeof(char*) * (size_t)(n + 2));
  if (ne == NULL) {
    TKMEM_FREE(item);
    return env;
  }
  ne[n] = item;
  ne[n + 1] = NULL;
  return ne;
}

static bool_t remote_start_local_agent(int32_t port, const char* token, char** err_msg) {
  char* node = pi_find_node_bin();
  char* script = NULL;
  const char* root = app_res_root();
  char port_s[24];
  int32_t i;
  if (local_agent_find_port(port) != NULL) {
    TKMEM_FREE(node);
    return TRUE;
  }
  local_agent_lock_ensure();
  if (s_local_agent_lock != NULL) tk_mutex_lock(s_local_agent_lock);
  local_agent_cleanup_dead_unlocked();
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc == NULL) break;
  }
  if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
  if (i >= LOCAL_AGENT_MAX) {
    if (err_msg != NULL) *err_msg = xstrdup("本机 agent 数量已达上限");
    TKMEM_FREE(node);
    return FALSE;
  }
  script = (root != NULL && root[0] != '\0')
               ? path_join(root, "assets/default/raw/agent/pigui-agent.js")
               : xstrdup("res/assets/default/raw/agent/pigui-agent.js");
  if (script == NULL) {
    TKMEM_FREE(node);
    return FALSE;
  }
  tk_snprintf(port_s, sizeof(port_s), "%d", (int)port);
  {
    char* trash_dir = sessions_trash_dir();
    char* argv[12];
    int32_t argc = 0;
    tk_process_t* proc = tk_process_create();
    char* perr = NULL;
    char** child_env = NULL;
    char* adir = app_state_dir();
    char* alog = adir == NULL ? NULL : path_join(adir, "local-agent.log");
    argv[argc++] = node == NULL ? (char*)"node" : node;
    argv[argc++] = script;
    argv[argc++] = (char*)"--port";
    argv[argc++] = port_s;
    argv[argc++] = (char*)"--token";
    argv[argc++] = (char*)token;
    argv[argc++] = (char*)"--bind";
    argv[argc++] = (char*)"0.0.0.0";
    if (trash_dir != NULL && trash_dir[0] != '\0') {
      argv[argc++] = (char*)"--trash-dir";
      argv[argc++] = trash_dir;
    }
    argv[argc] = NULL;
    ensure_local_ui_nonce();
    child_env = platform_create_child_env(NULL);
    child_env = ui_env_set(child_env, "PIGUI_UI_NONCE", s_local_ui_nonce);
    if (proc == NULL || tk_process_start(proc, NULL, argv, child_env, alog, &perr) != RET_OK) {
      if (child_env != NULL) platform_free_env(child_env);
      if (err_msg != NULL)
        *err_msg = xstrdupf("本机 agent 启动失败：%s", perr == NULL ? "?" : perr);
      TKMEM_FREE(perr);
      if (proc != NULL) tk_process_destroy(proc);
      TKMEM_FREE(trash_dir);
      TKMEM_FREE(alog);
      TKMEM_FREE(adir);
      TKMEM_FREE(node);
      TKMEM_FREE(script);
      return FALSE;
    }
    if (child_env != NULL) platform_free_env(child_env);
    TKMEM_FREE(trash_dir);
    TKMEM_FREE(alog);
    TKMEM_FREE(adir);
    sleep_ms(200);
    {
      int32_t acode = -1;
      bool_t aalive = tk_process_is_alive(proc);
      if (!aalive) tk_process_get_exit_code(proc, &acode);
      app_logf("步骤：本机 agent 已启动 port=%d node=%s script=%s alive=%d code=%d", (int)port,
               node == NULL ? "(null)" : node, script, (int)aalive, (int)acode);
      if (!aalive) {
        if (err_msg != NULL) {
          *err_msg = xstrdupf("本机 agent 启动后立即退出（code=%d），端口 %d 可能已被占用",
                              (int)acode, (int)port);
        }
        tk_process_destroy(proc);
        TKMEM_FREE(node);
        TKMEM_FREE(script);
        return FALSE;
      }
    }
    if (s_local_agent_lock != NULL) tk_mutex_lock(s_local_agent_lock);
    local_agent_cleanup_dead_unlocked();
    for (i = 0; i < LOCAL_AGENT_MAX; i++) {
      if (s_local_agents[i].proc == NULL) break;
    }
    if (i < LOCAL_AGENT_MAX) {
      s_local_agents[i].proc = proc;
      s_local_agents[i].port = port;
      tk_strncpy(s_local_agents[i].token, token == NULL ? "" : token,
                 sizeof(s_local_agents[i].token) - 1);
    } else {
      tk_process_terminate(proc);
      tk_process_destroy(proc);
      if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
      if (err_msg != NULL) *err_msg = xstrdup("本机 agent 数量已达上限");
      TKMEM_FREE(node);
      TKMEM_FREE(script);
      return FALSE;
    }
    if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
  }
  TKMEM_FREE(node);
  TKMEM_FREE(script);
  return TRUE;
}

static bool_t local_hub_is_running(void) {
  bool_t ok = FALSE;
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  if (s_local_hub_ready && s_local_hub_token[0] != '\0') {
    if (local_agent_find_port(s_local_hub_port) != NULL || s_local_hub_external) {
      ok = TRUE;
    }
  }
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
  return ok;
}

static bool_t local_hub_is_external_only(void) {
  bool_t ext = FALSE;
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  if (s_local_hub_external && local_agent_find_port(s_local_hub_port) == NULL) ext = TRUE;
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
  return ext;
}

static void local_hub_mark_offline(void) {
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  s_local_hub_ready = FALSE;
  s_local_hub_external = FALSE;
  s_local_probe_online = FALSE;
  s_local_probe_detail[0] = '\0';
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
}

static void local_hub_fill_host(remote_host_t* out) {
  static char s_lh_tok_copy[192];
  if (out == NULL) return;
  memset(out, 0, sizeof(*out));
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  out->port = s_local_hub_port > 0 ? s_local_hub_port : REMOTE_DEFAULT_PORT;
  tk_strncpy(s_lh_tok_copy, s_local_hub_token, sizeof(s_lh_tok_copy) - 1);
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
  out->name = (char*)"local-hub";
  out->host = (char*)"127.0.0.1";
  out->token = s_lh_tok_copy;
}

typedef struct _startup_probe_job_t {
  int32_t port;
  char token[192];
  bool_t online;
  char detail[256];
} startup_probe_job_t;

static void local_service_refresh_ui(widget_t* dlg);

static ret_t local_startup_probe_done_idle(const idle_info_t* info) {
  startup_probe_job_t* job = (startup_probe_job_t*)info->ctx;
  if (s_startup_probe_thread != NULL) {
    tk_thread_join(s_startup_probe_thread);
    tk_thread_destroy(s_startup_probe_thread);
    s_startup_probe_thread = NULL;
  }
  if (job != NULL) {
    if (job->online) {
      app_logf("步骤：后台探测到已运行的本机服务（port=%d），将自动加入多端同步 Hub", (int)job->port);
      local_hub_adopt_idle_workers();
      if (s_remote_dlg != NULL) local_service_refresh_ui(s_remote_dlg);
    }
    TKMEM_FREE(job);
  }
  return RET_REMOVE;
}

static void* local_startup_probe_thread(void* arg) {
  startup_probe_job_t* job = (startup_probe_job_t*)arg;
  remote_host_t tmp;
  char* info = NULL;
  char* perr = NULL;
  if (job == NULL) return NULL;
  memset(&tmp, 0, sizeof(tmp));
  tmp.name = "local-service";
  tmp.host = "127.0.0.1";
  tmp.port = job->port;
  tmp.token = job->token;
  job->online = remote_ping_info(&tmp, &info, &perr);
  if (job->online && info != NULL) {
    remote_info_head(info, job->detail, sizeof(job->detail));
  }
  TKMEM_FREE(info);
  TKMEM_FREE(perr);
  if (s_disc_lock == NULL) s_disc_lock = tk_mutex_create();
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  s_local_probe_valid = TRUE;
  s_local_probe_port = job->port;
  tk_strncpy(s_local_probe_token, job->token, sizeof(s_local_probe_token) - 1);
  s_local_probe_online = job->online;
  tk_strncpy(s_local_probe_detail, job->detail, sizeof(s_local_probe_detail) - 1);
  if (job->online) {
    s_local_hub_port = job->port;
    tk_strncpy(s_local_hub_token, job->token, sizeof(s_local_hub_token) - 1);
    s_local_hub_ready = TRUE;
    s_local_hub_external = (local_agent_find_port(job->port) == NULL) ? TRUE : FALSE;
  }
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
  idle_add(local_startup_probe_done_idle, job);
  return NULL;
}

/* 启动后仅在后台静默探测本机是否已有保留运行的 pigui-agent（不拉起服务、不阻塞 UI） */
static void local_service_probe_startup_async(void) {
  startup_probe_job_t* job;
  int32_t port;
  if (s_local_token[0] == '\0' || s_startup_probe_thread != NULL) return;
  if (s_disc_lock == NULL) s_disc_lock = tk_mutex_create();
  port = atoi(s_local_port);
  if (port <= 0 || port > 65535) port = REMOTE_DEFAULT_PORT;
  job = TKMEM_ZALLOC(startup_probe_job_t);
  if (job == NULL) return;
  job->port = port;
  tk_strncpy(job->token, s_local_token, sizeof(job->token) - 1);
  s_startup_probe_thread = tk_thread_create(local_startup_probe_thread, job);
  if (s_startup_probe_thread == NULL || tk_thread_start(s_startup_probe_thread) != RET_OK) {
    if (s_startup_probe_thread != NULL) tk_thread_destroy(s_startup_probe_thread);
    s_startup_probe_thread = NULL;
    TKMEM_FREE(job);
  }
}

static bool_t remote_start_agent(const char* host_input, int32_t port, const char* token,
                                 char** out_info, char** err_msg) {
  char* b64 = NULL;
  char* bootstrap = NULL;
  char* target = (char*)host_input;
  char* output = NULL;
  bool_t started = FALSE;
  bool_t local = remote_is_local_host(host_input);
  if (out_info != NULL) *out_info = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  app_logf("步骤：启动远端服务 host=%s port=%d local=%d", host_input, (int)port, (int)local);
  {
    char* b64_agent = remote_agent_script_b64();
    char* b64_rt = remote_tool_b64("pigui-rt.js");
    char* b64_mcp = remote_tool_b64("pigui-mcp.js");
    if (b64_agent == NULL) {
      TKMEM_FREE(b64_rt);
      TKMEM_FREE(b64_mcp);
      if (err_msg != NULL) *err_msg = xstrdup("找不到内置的 pigui-agent.js（资源缺失）");
      return FALSE;
    }
    b64 = xstrdupf("{\"agent\":\"%s\",\"rt\":\"%s\",\"mcp\":\"%s\"}", b64_agent,
                   b64_rt == NULL ? "" : b64_rt, b64_mcp == NULL ? "" : b64_mcp);
    TKMEM_FREE(b64_agent);
    TKMEM_FREE(b64_rt);
    TKMEM_FREE(b64_mcp);
    if (b64 == NULL) return FALSE;
  }
  bootstrap = xstrdupf(
      "const fs=require('fs'),os=require('os'),p=require('path'),cp=require('child_process');"
      "let d='';process.stdin.on('data',c=>d+=c).on('end',()=>{"
      "let j;try{j=JSON.parse(d.trim());}catch(e){j={agent:d.trim()};}"
      "const dir=p.join(os.homedir(),'.pi','agent','bin');fs.mkdirSync(dir,{recursive:true});"
      "const f=p.join(dir,'pigui-agent.js');fs.writeFileSync(f,Buffer.from(j.agent||'','base64'));"
      "if(j.rt)fs.writeFileSync(p.join(dir,'pigui-rt.js'),Buffer.from(j.rt,'base64'));"
      "if(j.mcp)fs.writeFileSync(p.join(dir,'pigui-mcp.js'),Buffer.from(j.mcp,'base64'));"
      "try{const out=cp.execSync('ps -eo pid=,args=',{encoding:'utf8'});"
      "for(const l of out.split(/\\r?\\n/)){const m=/^\\s*(\\d+)\\s+(.*)$/.exec(l);"
      "if(m&&+m[1]>1&&+m[1]!==process.pid&&m[2].includes('pigui-agent.js')&&!m[2].includes('PIGUI_AGENT_STARTED'))"
      "{try{process.kill(+m[1],'SIGTERM');}catch(e){}}}}catch(e){}"
      "setTimeout(()=>{const c=cp.spawn(process.execPath,[f],{detached:true,stdio:'ignore',"
      "env:{...process.env,PIGUI_AGENT_PORT:'%d',PIGUI_AGENT_TOKEN:'%s',PIGUI_AGENT_BIND:'0.0.0.0'}});"
      "c.unref();console.log('PIGUI_AGENT_STARTED');process.exit(0);},300);});",
      (int)port, token == NULL ? "" : token);
  if (bootstrap == NULL) {
    TKMEM_FREE(b64);
    return FALSE;
  }
  if (local) {
    started = remote_start_local_agent(port, token, err_msg);
    if (!started) {
      remote_host_t pre;
      char* info = NULL;
      char* perr = NULL;
      memset(&pre, 0, sizeof(pre));
      pre.name = (char*)"tmp";
      pre.host = (char*)"127.0.0.1";
      pre.port = port;
      pre.token = (char*)token;
      if (remote_ping_info(&pre, &info, &perr)) {
        started = TRUE;
        if (err_msg != NULL && *err_msg != NULL) {
          TKMEM_FREE(*err_msg);
          *err_msg = NULL;
        }
      }
      TKMEM_FREE(info);
      TKMEM_FREE(perr);
    }
  } else {
    char* ssh = platform_find_in_path("ssh");
    char* cmd = xstrdupf("node -e \"%s\"", bootstrap);
    char* argv[] = {ssh == NULL ? (char*)"ssh" : ssh,
                    (char*)"-o",
                    (char*)"BatchMode=yes",
                    (char*)"-o",
                    (char*)"ConnectTimeout=6",
                    (char*)"-o",
                    (char*)"StrictHostKeyChecking=accept-new",
                    target,
                    cmd,
                    NULL};
    remote_run_process(argv, b64, &output);
    started = (output != NULL && strstr(output, "PIGUI_AGENT_STARTED") != NULL) ? TRUE : FALSE;
    TKMEM_FREE(cmd);
    TKMEM_FREE(ssh);
    if (!started) {
      /* POSIX shell 不行就试 Windows 远端 PowerShell（-EncodedCommand 避开 cmd 引号问题） */
      char* ps_script = xstrdupf(
          "$ErrorActionPreference='Stop';$a=[Console]::In.ReadToEnd();"
          "$j=$a|ConvertFrom-Json;$dir=Join-Path $env:USERPROFILE '.pi\\agent\\bin';"
          "New-Item -ItemType Directory -Force $dir | Out-Null;"
          "$f=Join-Path $dir 'pigui-agent.js';"
          "[IO.File]::WriteAllBytes($f,[Convert]::FromBase64String($j.agent));"
          "if($j.rt){[IO.File]::WriteAllBytes((Join-Path $dir 'pigui-rt.js'),[Convert]::FromBase64String($j.rt));}"
          "if($j.mcp){[IO.File]::WriteAllBytes((Join-Path $dir 'pigui-mcp.js'),[Convert]::FromBase64String($j.mcp));}"
          "try{Get-CimInstance Win32_Process -Filter \"Name='node.exe'\" | "
          "Where-Object {$_.CommandLine -like '*pigui-agent.js*' -and $_.ProcessId -ne $PID} | "
          "ForEach-Object {Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue};"
          "Start-Sleep -Milliseconds 300}catch{};"
          "$env:PIGUI_AGENT_PORT='%d';$env:PIGUI_AGENT_TOKEN='%s';$env:PIGUI_AGENT_BIND='0.0.0.0';"
          "Start-Process -FilePath 'node' -ArgumentList ('\"'+$f+'\"') -WindowStyle Hidden;"
          "Write-Output 'PIGUI_AGENT_STARTED'",
          (int)port, token == NULL ? "" : token);
      char* enc = ps_script == NULL ? NULL : remote_ps_encoded(ps_script);
      TKMEM_FREE(ps_script);
      if (enc != NULL) {
        char* ssh2 = platform_find_in_path("ssh");
        char* cmd2 = xstrdupf("powershell -NoProfile -ExecutionPolicy Bypass -EncodedCommand %s", enc);
        char* argv2[] = {ssh2 == NULL ? (char*)"ssh" : ssh2,
                         (char*)"-o",
                         (char*)"BatchMode=yes",
                         (char*)"-o",
                         (char*)"ConnectTimeout=6",
                         (char*)"-o",
                         (char*)"StrictHostKeyChecking=accept-new",
                         target,
                         cmd2,
                         NULL};
        char* output2 = NULL;
        TKMEM_FREE(output);
        output = NULL;
        remote_run_process(argv2, b64, &output2);
        started = (output2 != NULL && strstr(output2, "PIGUI_AGENT_STARTED") != NULL) ? TRUE : FALSE;
        if (!started) {
          TKMEM_FREE(output);
          output = output2;
        } else {
          TKMEM_FREE(output2);
        }
        TKMEM_FREE(cmd2);
        TKMEM_FREE(ssh2);
        TKMEM_FREE(enc);
      }
      if (!started && err_msg != NULL) {
        *err_msg = xstrdupf("通过 SSH 启动远端服务失败（需要配置免密登录/密钥）：%s",
                            output == NULL ? "?" : output);
      }
    }
  }
  TKMEM_FREE(output);
  TKMEM_FREE(bootstrap);
  TKMEM_FREE(b64);
  if (started && out_info != NULL) {
    remote_host_t tmp;
    char* info = NULL;
    char* err = NULL;
    int32_t tries;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = (char*)"tmp";
    tmp.host = (char*)host_input;
    tmp.port = port;
    tmp.token = (char*)token;
    for (tries = 0; tries < 6; tries++) {
      app_logf("步骤：等待远端服务可连（第 %d 次）", (int)(tries + 1));
      if (remote_ping_info(&tmp, &info, &err)) break;
      app_logf("步骤：远端 ping 失败: %s", err == NULL ? "?" : err);
      TKMEM_FREE(err);
      err = NULL;
      sleep_ms(250);
    }
    if (info != NULL) {
      *out_info = info;
    } else {
      *out_info = xstrdupf("Service started; waiting for %s:%d to be reachable%s%s",
                           remote_net_host(host_input), (int)port, err == NULL ? "" : ": ",
                           err == NULL ? "" : err);
      TKMEM_FREE(err);
    }
  }
  return started;
}

static void remote_dlg_populate(widget_t* dlg);
static void remote_edit_open(const remote_host_t* h);
static void remote_edit_open_ex(const remote_host_t* h, const char* pf_name, const char* pf_host,
                                int32_t pf_port, const char* hint);

static void remote_disc_clear(void) {
  remote_disc_list_free(s_disc_list, s_disc_n);
  s_disc_list = NULL;
  s_disc_n = 0;
}

typedef struct _remote_disc_job_t {
  int32_t probe_port;
  char probe_token[192];
} remote_disc_job_t;

static void* remote_disc_worker(void* args) {
  remote_disc_t* list = NULL;
  int32_t n = 0, i, keep = 0;
  bool_t show_local = FALSE;
  bool_t probe_valid = FALSE, probe_online = FALSE;
  char probe_detail[512];
  remote_disc_job_t* job = (remote_disc_job_t*)args;
  probe_detail[0] = '\0';
  if (job != NULL && job->probe_port > 0 && job->probe_token[0] != '\0') {
    remote_host_t tmp;
    char* info = NULL;
    char* perr = NULL;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = (char*)"devprobe";
    tmp.host = (char*)"127.0.0.1";
    tmp.port = job->probe_port;
    tmp.token = job->probe_token;
    probe_valid = TRUE;
    probe_online = remote_ping_info(&tmp, &info, &perr);
    if (probe_online && info != NULL) {
      remote_info_head(info, probe_detail, sizeof(probe_detail));
    }
    TKMEM_FREE(info);
    TKMEM_FREE(perr);
  }
  n = remote_discover_lan(700, &list);
#ifdef PIGUI_ENABLE_TEST_HOOKS
  show_local = platform_env_get_bool("PIGUI_SHOW_LOCAL_DISCOVERY");
#else
  (void)show_local;
#endif
  if (!show_local && list != NULL) {
    for (i = 0; i < n; i++) {
      if (remote_disc_is_local(&list[i])) continue;
      if (keep != i) list[keep] = list[i];
      keep++;
    }
    n = keep;
  }
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  if (s_disc_new_list != NULL) remote_disc_list_free(s_disc_new_list, s_disc_new_n);
  s_disc_new_list = list;
  s_disc_new_n = n;
  s_disc_new_ready = TRUE;
  if (probe_valid) {
    s_local_probe_valid = TRUE;
    s_local_probe_port = job == NULL ? 0 : job->probe_port;
    tk_strncpy(s_local_probe_token, job == NULL ? "" : job->probe_token,
               sizeof(s_local_probe_token) - 1);
    s_local_probe_online = probe_online;
    tk_strncpy(s_local_probe_detail, probe_detail, sizeof(s_local_probe_detail) - 1);
    if (probe_online && job != NULL && job->probe_port > 0 && job->probe_token[0] != '\0') {
      s_local_hub_port = job->probe_port;
      tk_strncpy(s_local_hub_token, job->probe_token, sizeof(s_local_hub_token) - 1);
      s_local_hub_ready = TRUE;
      s_local_hub_external = (local_agent_find_port(job->probe_port) == NULL) ? TRUE : FALSE;
    } else if (!probe_online && s_local_hub_external) {
      s_local_hub_ready = FALSE;
      s_local_hub_external = FALSE;
    }
  }
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
  if (job != NULL) {
    TKMEM_FREE(job);
  }
  return NULL;
}

static void remote_disc_rescan_async(void) {
  if (s_disc_lock == NULL) s_disc_lock = tk_mutex_create();
  if (s_disc_scanning) {
    s_disc_pending = TRUE;
    return;
  }
  if (s_disc_thread != NULL) {
    tk_thread_join(s_disc_thread);
    tk_thread_destroy(s_disc_thread);
    s_disc_thread = NULL;
  }
  s_disc_pending = FALSE;
  s_disc_scanning = TRUE;
  {
    remote_disc_job_t* job = (remote_disc_job_t*)TKMEM_ZALLOC(remote_disc_job_t);
    if (job != NULL) {
      job->probe_port = atoi(s_local_port);
      if (job->probe_port <= 0 || job->probe_port > 65535) job->probe_port = REMOTE_DEFAULT_PORT;
      tk_strncpy(job->probe_token, s_local_token, sizeof(job->probe_token) - 1);
    }
    s_disc_thread = tk_thread_create(remote_disc_worker, job);
    if (s_disc_thread == NULL || tk_thread_start(s_disc_thread) != RET_OK) {
      if (s_disc_thread != NULL) tk_thread_destroy(s_disc_thread);
      s_disc_thread = NULL;
      s_disc_scanning = FALSE;
      s_disc_pending = TRUE;
      TKMEM_FREE(job);
    }
  }
}

static void remote_disc_shutdown(void) {
  if (s_disc_thread != NULL) {
    tk_thread_join(s_disc_thread);
    tk_thread_destroy(s_disc_thread);
    s_disc_thread = NULL;
  }
  s_disc_scanning = FALSE;
  s_disc_pending = FALSE;
  if (s_disc_new_list != NULL) {
    remote_disc_list_free(s_disc_new_list, s_disc_new_n);
    s_disc_new_list = NULL;
    s_disc_new_n = 0;
  }
  s_disc_new_ready = FALSE;
  if (s_disc_lock != NULL) {
    tk_mutex_destroy(s_disc_lock);
    s_disc_lock = NULL;
  }
  remote_disc_clear();
}

static ret_t remote_scan_tick(const timer_info_t* timer) {
  bool_t got = FALSE;
  remote_disc_t* list = NULL;
  int32_t n = 0;
  (void)timer;
  if (s_remote_dlg == NULL) return RET_REMOVE;
  if (s_disc_new_ready) {
    if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
    list = s_disc_new_list;
    n = s_disc_new_n;
    s_disc_new_list = NULL;
    s_disc_new_n = 0;
    s_disc_new_ready = FALSE;
    if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
    if (s_disc_thread != NULL) {
      tk_thread_join(s_disc_thread);
      tk_thread_destroy(s_disc_thread);
      s_disc_thread = NULL;
    }
    s_disc_scanning = FALSE;
    remote_disc_list_free(s_disc_list, s_disc_n);
    s_disc_list = list;
    s_disc_n = n;
    app_logf("步骤：mDNS 局域网发现 %d 个服务", (int)s_disc_n);
    got = TRUE;
  }
  if (s_disc_pending && !s_disc_scanning) remote_disc_rescan_async();
  if (got && s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  return RET_REPEAT;
}

static bool_t remote_host_matches_disc(const remote_host_t* h, const remote_disc_t* d) {
  const char* net = remote_net_host(h->host);
  if (h == NULL || d == NULL || net == NULL || d->host == NULL) return FALSE;
  return (h->port == d->port && tk_str_ieq(net, d->host)) ? TRUE : FALSE;
}

static bool_t s_local_stop_busy = FALSE;

typedef struct _local_stop_job_t {
  tk_thread_t* thread;
  int32_t port;
  char* token;
  bool_t ok;
  char* err;
} local_stop_job_t;

static void local_service_refresh_ui(widget_t* dlg);

static ret_t local_stop_done_idle(const idle_info_t* info) {
  local_stop_job_t* job = (local_stop_job_t*)info->ctx;
  s_local_stop_busy = FALSE;
  if (job != NULL) {
    if (job->thread != NULL) {
      tk_thread_join(job->thread);
      tk_thread_destroy(job->thread);
      job->thread = NULL;
    }
    if (job->ok) {
      if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
      s_local_hub_ready = FALSE;
      s_local_hub_external = FALSE;
      s_local_probe_valid = FALSE;
      s_local_probe_online = FALSE;
      s_local_probe_detail[0] = '\0';
      if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
      state_flash(TR("Local service stopped"));
    } else {
      char msg[256];
      tk_snprintf(msg, sizeof(msg), "%s: %s", TR("Failed to stop local service"),
                  (job->err != NULL && job->err[0] != '\0') ? job->err : "unknown");
      state_flash(msg);
    }
    TKMEM_FREE(job->token);
    TKMEM_FREE(job->err);
    TKMEM_FREE(job);
  }
  remote_disc_rescan_async();
  if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  return RET_REMOVE;
}

static void* local_stop_thread(void* arg) {
  local_stop_job_t* job = (local_stop_job_t*)arg;
  if (job == NULL) return NULL;
  job->ok = remote_shutdown_local(job->port, job->token, &job->err);
  idle_add(local_stop_done_idle, job);
  return NULL;
}

static void local_service_refresh_ui(widget_t* dlg) {
  widget_t* st;
  widget_t* info_w;
  widget_t* b_start;
  widget_t* b_stop;
  widget_t* b_copy;
  widget_t* b_qr;
  char* port_s;
  char* token;
  int32_t port;
  local_agent_t* la;
  char* pinfo = NULL;
  char* perr = NULL;
  bool_t tracked = FALSE;
  bool_t online = FALSE;
  char status[128];
  char infobuf[512];
  if (dlg == NULL) return;
  st = widget_lookup(dlg, "lb_local_status", TRUE);
  info_w = widget_lookup(dlg, "lb_local_info", TRUE);
  b_start = widget_lookup(dlg, "btn_local_start", TRUE);
  b_stop = widget_lookup(dlg, "btn_local_stop", TRUE);
  b_copy = widget_lookup(dlg, "btn_local_copy", TRUE);
  b_qr = widget_lookup(dlg, "btn_local_qr", TRUE);
  port_s = remote_dlg_field(dlg, "ed_local_port");
  token = remote_dlg_field(dlg, "ed_local_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) port = REMOTE_DEFAULT_PORT;
  la = local_agent_find_port(port);
  if (la == NULL) {
    int32_t i;
    local_agent_cleanup_dead();
    for (i = 0; i < LOCAL_AGENT_MAX; i++) {
      if (s_local_agents[i].proc != NULL) {
        la = &s_local_agents[i];
        port = la->port;
        break;
      }
    }
  }
  tracked = (la != NULL && la->proc != NULL) ? TRUE : FALSE;
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  if (s_local_probe_valid && s_local_probe_port == port &&
      tk_str_eq(s_local_probe_token, token)) {
    online = s_local_probe_online;
    if (online && s_local_probe_detail[0] != '\0') pinfo = xstrdup(s_local_probe_detail);
  }
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
  {
    bool_t starting_local =
        (s_probe_job != NULL && s_probe_job->is_start && s_probe_job->is_local_card) ? TRUE : FALSE;
    bool_t stopping_local = s_local_stop_busy;
    if (starting_local) {
      tk_snprintf(status, sizeof(status), "%s", TR("Starting service…"));
      if (st != NULL) widget_use_style(st, "remote_status_warn");
      if (st != NULL) set_text_safe(st, status);
      if (info_w != NULL) set_text_safe(info_w, TR("Starting service…"));
    } else if (stopping_local) {
      tk_snprintf(status, sizeof(status), "%s", TR("Stopping service…"));
      if (st != NULL) widget_use_style(st, "remote_status_warn");
      if (st != NULL) set_text_safe(st, status);
      if (info_w != NULL) set_text_safe(info_w, TR("Stopping service…"));
    } else if (tracked) {
      tk_snprintf(status, sizeof(status), "%s · %d", TR("Running"), (int)port);
      if (st != NULL) widget_use_style(st, "remote_status_on");
    } else if (online) {
      tk_snprintf(status, sizeof(status), "%s · %d", TR("Running (external)"), (int)port);
      if (st != NULL) widget_use_style(st, "remote_status_warn");
    } else {
      tk_snprintf(status, sizeof(status), "%s", TR("Stopped"));
      if (st != NULL) widget_use_style(st, "remote_status_off");
    }
    if (!starting_local && !stopping_local) {
      if (st != NULL) set_text_safe(st, status);
      if (online && pinfo != NULL) {
        char first[256];
        const char* sep1;
        const char* sep2;
        remote_info_head(pinfo, first, sizeof(first));
        sep1 = strstr(first, " · ");
        sep2 = sep1 == NULL ? NULL : strstr(sep1 + 3, " · ");
        if (sep2 != NULL) {
          tk_snprintf(infobuf, sizeof(infobuf), "%.*s\n%s", (int)(sep2 - first), first, sep2 + 3);
        } else {
          tk_snprintf(infobuf, sizeof(infobuf), "%s", first);
        }
        if (info_w != NULL) set_text_safe(info_w, infobuf);
      } else if (tracked) {
        tk_snprintf(infobuf, sizeof(infobuf), "agent 127.0.0.1:%d", (int)port);
        if (info_w != NULL) set_text_safe(info_w, infobuf);
      } else {
        if (info_w != NULL)
          set_text_safe(info_w, TR("Local service will be advertised on the LAN via mDNS."));
      }
    }
    if (b_start != NULL) {
      widget_set_sensitive(b_start,
                           (tracked || online || starting_local || stopping_local) ? FALSE : TRUE);
      widget_set_enable(b_start,
                        (tracked || online || starting_local || stopping_local) ? FALSE : TRUE);
    }
    if (b_stop != NULL) {
      /* 即使退出时选择了保留服务、重启后变为 Running (external)，只要持有同口令且在本机回环，也允许一键停止 */
      bool_t can_stop = ((tracked || online) && !starting_local && !stopping_local) ? TRUE : FALSE;
      widget_set_sensitive(b_stop, can_stop);
      widget_set_enable(b_stop, can_stop);
    }
  }
  if (b_copy != NULL) {
    widget_set_sensitive(b_copy, token[0] != '\0' ? TRUE : FALSE);
    widget_set_enable(b_copy, token[0] != '\0' ? TRUE : FALSE);
  }
  if (b_qr != NULL) {
    widget_set_sensitive(b_qr, token[0] != '\0' ? TRUE : FALSE);
    widget_set_enable(b_qr, token[0] != '\0' ? TRUE : FALSE);
  }
  TKMEM_FREE(pinfo);
  TKMEM_FREE(perr);
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
}

static ret_t on_local_start(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_dlg;
  widget_t* info_w;
  char* port_s;
  char* token;
  int32_t port;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  if (s_probe_job != NULL) {
    state_flash(TR("Starting service…"));
    return RET_OK;
  }
  port_s = remote_dlg_field(dlg, "ed_local_port");
  token = remote_dlg_field(dlg, "ed_local_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) {
    port = REMOTE_DEFAULT_PORT;
    TKMEM_FREE(port_s);
    port_s = xstrdupf("%d", (int)port);
    remote_edit_set(dlg, "ed_local_port", port_s);
  }
  if (token[0] == '\0') {
    char gen[32];
    remote_gen_token(gen, sizeof(gen));
    TKMEM_FREE(token);
    token = xstrdup(gen);
    remote_edit_set(dlg, "ed_local_token", token);
  }
  info_w = widget_lookup(dlg, "lb_local_info", TRUE);
  if (!remote_token_safe(token)) {
    if (info_w != NULL) set_text_safe(info_w, TR("Token may contain only letters, digits, . _ -"));
    TKMEM_FREE(port_s);
    TKMEM_FREE(token);
    return RET_OK;
  }
  local_service_save_cfg(port_s, token);
  if (remote_probe_start_ex(FALSE, TRUE, TRUE, 0, "local-service", "127.0.0.1", port, token)) {
    state_flash(TR("Starting service…"));
    local_service_refresh_ui(dlg);
  } else {
    state_flash(TR("Failed to start local service"));
  }
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
  return RET_OK;
}

static ret_t on_local_stop(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_dlg;
  char* port_s;
  int32_t port;
  tk_process_t* stop_proc = NULL;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  port_s = remote_dlg_field(dlg, "ed_local_port");
  port = atoi(port_s);
  TKMEM_FREE(port_s);
  local_agent_lock_ensure();
  if (s_local_agent_lock != NULL) tk_mutex_lock(s_local_agent_lock);
  local_agent_cleanup_dead_unlocked();
  {
    int32_t i, pick = -1;
    for (i = 0; i < LOCAL_AGENT_MAX; i++) {
      if (s_local_agents[i].proc != NULL && s_local_agents[i].port == port) {
        pick = i;
        break;
      }
    }
    if (pick < 0) {
      for (i = 0; i < LOCAL_AGENT_MAX; i++) {
        if (s_local_agents[i].proc != NULL) {
          pick = i;
          break;
        }
      }
    }
    if (pick >= 0) {
      stop_proc = s_local_agents[pick].proc;
      memset(&s_local_agents[pick], 0, sizeof(s_local_agents[pick]));
    }
  }
  if (s_local_agent_lock != NULL) tk_mutex_unlock(s_local_agent_lock);
  if (stop_proc != NULL) {
    tk_process_terminate(stop_proc);
    tk_process_destroy(stop_proc);
    if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
    s_local_hub_ready = FALSE;
    s_local_hub_external = FALSE;
    s_local_probe_valid = FALSE;
    s_local_probe_online = FALSE;
    s_local_probe_detail[0] = '\0';
    if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
    state_flash(TR("Local service stopped"));
    remote_disc_rescan_async();
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
    return RET_OK;
  }
  /* 本进程未持有子进程句柄（例如上次退出选了“保留服务”）：通过回环加密 shutdown 请求优雅停止 */
  if (!s_local_stop_busy) {
    char* token = remote_dlg_field(dlg, "ed_local_token");
    local_stop_job_t* job = TKMEM_ZALLOC(local_stop_job_t);
    if (job != NULL) {
      job->port = (port > 0 && port <= 65535) ? port : REMOTE_DEFAULT_PORT;
      job->token = token;
      token = NULL;
      s_local_stop_busy = TRUE;
      job->thread = tk_thread_create(local_stop_thread, job);
      if (job->thread != NULL && tk_thread_start(job->thread) == RET_OK) {
        local_service_refresh_ui(dlg);
      } else {
        if (job->thread != NULL) tk_thread_destroy(job->thread);
        s_local_stop_busy = FALSE;
        TKMEM_FREE(job->token);
        TKMEM_FREE(job);
      }
    }
    TKMEM_FREE(token);
  }
  return RET_OK;
}

static ret_t on_local_copy(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_dlg;
  char* token;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  token = remote_dlg_field(dlg, "ed_local_token");
  if (token[0] != '\0' && clip_set_text_utf8(token)) {
    state_flash(TR("Copied local token"));
  }
  TKMEM_FREE(token);
  return RET_OK;
}

static widget_t* s_qr_dlg = NULL;
static pigui_qr_t s_local_qr;
static char s_local_qr_url[512];

static ret_t on_qr_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_qr_dlg = NULL;
  return RET_OK;
}

static ret_t on_qr_copy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_local_qr_url[0] != '\0' && clip_set_text_utf8(s_local_qr_url)) {
    state_flash(TR("Link copied"));
  }
  return RET_OK;
}

static ret_t on_qr_box_paint(void* ctx, event_t* e) {
  widget_t* w = WIDGET(e->target);
  paint_event_t* pe = paint_event_cast(e);
  canvas_t* c = pe == NULL ? NULL : pe->c;
  int32_t n = s_local_qr.size;
  int32_t quiet = 4;
  int32_t total_mod;
  int32_t cell;
  int32_t qr_px;
  int32_t ox, oy, x, y;
  (void)ctx;
  if (w == NULL || c == NULL || n <= 0) return RET_OK;
  total_mod = n + quiet * 2;
  cell = tk_min(w->w, w->h) / total_mod;
  if (cell < 1) cell = 1;
  qr_px = n * cell;
  ox = (w->w - qr_px) / 2;
  oy = (w->h - qr_px) / 2;
  /* 纯白静区底 + 纯黑码点，确保手机摄像头与网页扫码器最高对比度 */
  canvas_set_fill_color(c, color_init(0xFF, 0xFF, 0xFF, 0xFF));
  canvas_fill_rect(c, 0, 0, w->w, w->h);
  canvas_set_fill_color(c, color_init(0x00, 0x00, 0x00, 0xFF));
  for (y = 0; y < n; y++) {
    for (x = 0; x < n; x++) {
      if (pigui_qr_get(&s_local_qr, x, y)) {
        canvas_fill_rect(c, ox + x * cell, oy + y * cell, cell, cell);
      }
    }
  }
  return RET_OK;
}

static ret_t on_local_qr(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_dlg;
  widget_t* qr_dlg;
  widget_t* box;
  widget_t* b_copy;
  widget_t* b_ok;
  char* port_s;
  char* token;
  int32_t port;
  char ip[64];
  (void)ctx;
  (void)e;
  if (dlg == NULL || s_qr_dlg != NULL) return RET_OK;
  port_s = remote_dlg_field(dlg, "ed_local_port");
  token = remote_dlg_field(dlg, "ed_local_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) port = REMOTE_DEFAULT_PORT;
  if (token[0] == '\0') {
    TKMEM_FREE(port_s);
    TKMEM_FREE(token);
    state_flash(TR("Token is required"));
    return RET_OK;
  }
  remote_local_lan_ip(ip, sizeof(ip));
  /* token 放 URL fragment：浏览器不会随 HTTP GET 发到网络或写进访问日志，
   * WebSocket 业务通道仍走 PIGUI2 + AES-256-GCM 加密。 */
  tk_snprintf(s_local_qr_url, sizeof(s_local_qr_url), "http://%s:%d/#token=%s", ip, (int)port,
              token);
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
  if (!pigui_qr_encode(s_local_qr_url, &s_local_qr)) {
    state_flash(TR("Failed to generate QR code"));
    return RET_OK;
  }
  qr_dlg = open_dialog_no_fit("dlg_qr");
  if (qr_dlg == NULL) return RET_OK;
  s_qr_dlg = qr_dlg;
  widget_on(qr_dlg, EVT_DESTROY, on_qr_dlg_destroy, NULL);
  set_dialog_text(qr_dlg, "lb_title", TR("Scan to connect"));
  widget_set_text_utf8(qr_dlg, TR("Scan to connect"));
  set_dialog_text(qr_dlg, "lb_qr_hint",
                  TR("Scan with your phone camera or piGui Web scanner on the same Wi-Fi."));
  set_dialog_text(qr_dlg, "lb_qr_url", s_local_qr_url);
  box = widget_lookup(qr_dlg, "qr_box", TRUE);
  if (box != NULL) {
    widget_on(box, EVT_PAINT, on_qr_box_paint, NULL);
    widget_invalidate_force(box, NULL);
  }
  b_copy = widget_lookup(qr_dlg, "btn_qr_copy", TRUE);
  b_ok = widget_lookup(qr_dlg, "btn_ok", TRUE);
  {
    int32_t pad = SC(24);
    int32_t gap = SC(10);
    int32_t y = (b_ok != NULL) ? b_ok->y : (qr_dlg->h - SC(58));
    int32_t bh = (b_ok != NULL && b_ok->h > 0) ? b_ok->h : SC(38);
    int32_t w_copy, w_ok, avail;
    if (b_copy != NULL) widget_set_text_utf8(b_copy, TR("Copy link"));
    if (b_ok != NULL) widget_set_text_utf8(b_ok, TR("Close"));
    w_copy = dlg_btn_pref_w(b_copy, SC(120));
    w_ok = dlg_btn_pref_w(b_ok, SC(96));
    avail = tk_max(SC(180), qr_dlg->w - 2 * pad);
    if (w_copy + w_ok + gap > avail) {
      int32_t budget = tk_max(SC(140), avail - gap);
      int32_t sum = tk_max(1, w_copy + w_ok);
      w_copy = tk_max(SC(70), (w_copy * budget) / sum);
      w_ok = tk_max(SC(60), budget - w_copy);
      if (b_copy != NULL) widget_set_prop_bool(b_copy, WIDGET_PROP_ELLIPSES, TRUE);
      if (b_ok != NULL) widget_set_prop_bool(b_ok, WIDGET_PROP_ELLIPSES, TRUE);
    }
    if (b_copy != NULL) {
      dlg_pin(b_copy, pad, y, w_copy, bh);
      widget_on(b_copy, EVT_CLICK, on_qr_copy, NULL);
    }
    if (b_ok != NULL) {
      dlg_pin(b_ok, qr_dlg->w - pad - w_ok, y, w_ok, bh);
      widget_on(b_ok, EVT_CLICK, on_close_dialog, NULL);
    }
  }
  return RET_OK;
}

static ret_t on_quit_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_quit_dlg = NULL;
  return RET_OK;
}

static ret_t on_quit_keep(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  local_agent_detach_all();
  if (s_quit_dlg != NULL) window_close(s_quit_dlg);
  app_logf("步骤：退出时保留通过界面启动的本机服务");
  main_loop_quit(main_loop());
  return RET_OK;
}

static ret_t on_quit_stop(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  local_agent_stop_all();
  if (s_quit_dlg != NULL) window_close(s_quit_dlg);
  app_logf("步骤：退出时停止通过界面启动的本机服务");
  main_loop_quit(main_loop());
  return RET_OK;
}

static ret_t on_quit_cancel(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_quit_dlg != NULL) window_close(s_quit_dlg);
  return RET_OK;
}

static void show_quit_service_dialog(void) {
  widget_t* dlg;
  widget_t* b;
  char msg[512];
  int32_t port = REMOTE_DEFAULT_PORT;
  int32_t i;
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL) {
      port = s_local_agents[i].port;
      break;
    }
  }
  dlg = open_dialog_no_fit("dlg_quit_service");
  if (dlg == NULL) return;
  s_quit_dlg = dlg;
  widget_on(dlg, EVT_DESTROY, on_quit_dlg_destroy, NULL);
  set_dialog_text(dlg, "lb_title", TR("Local service is running"));
  widget_set_text_utf8(dlg, TR("Local service is running"));
  tk_snprintf(msg, sizeof(msg),
              TR("A local agent service started by piGui is still running (port %d).\n"
                 "Keep it so other devices can still connect, or stop it before quitting."),
              (int)port);
  set_dialog_text(dlg, "lb_msg", msg);
  b = widget_lookup(dlg, "btn_cancel", TRUE);
  if (b != NULL) {
    widget_set_text_utf8(b, TR("Cancel"));
    widget_on(b, EVT_CLICK, on_quit_cancel, NULL);
  }
  b = widget_lookup(dlg, "btn_quit_stop", TRUE);
  if (b != NULL) {
    widget_set_text_utf8(b, TR("Stop service & quit"));
    widget_on(b, EVT_CLICK, on_quit_stop, NULL);
  }
  b = widget_lookup(dlg, "btn_quit_keep", TRUE);
  if (b != NULL) {
    widget_set_text_utf8(b, TR("Keep service & quit"));
    widget_on(b, EVT_CLICK, on_quit_keep, NULL);
  }
  dlg_fit(dlg);
}

static ret_t on_request_quit_app(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_quit_dlg != NULL) return RET_STOP;
  if (!local_agent_has_live()) return RET_OK;
  show_quit_service_dialog();
  return RET_STOP;
}

static ret_t on_remote_reply_ok(void* ctx, event_t* e) {
  char* err = NULL;
  (void)ctx;
  if (remote_host_remove(s_remote_del_name, &err)) {
    char msg[256];
    remote_status_invalidate(s_remote_del_name);
    remote_catalog_cache_drop_host(s_remote_del_name);
    tk_snprintf(msg, sizeof(msg), TR("Removed remote host %s"), s_remote_del_name);
    add_system_item(msg);
    state_flash(TR("Remote host removed"));
    remote_catalog_refresh_async();
    catalog_rescan();
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  } else {
    add_system_item(err == NULL ? TR("Failed to remove remote host") : err);
  }
  TKMEM_FREE(err);
  return on_close_dialog(NULL, e);
}

static ret_t on_remote_row_del(void* ctx, event_t* e) {
  const char* name = remote_ev_host(e);
  widget_t* dlg;
  widget_t* ok;
  char msg[300];
  (void)ctx;
  if (name == NULL) return RET_OK;
  tk_strncpy(s_remote_del_name, name, sizeof(s_remote_del_name) - 1);
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return RET_OK;
  set_dialog_text(dlg, "lb_title", TR("Delete remote host"));
  tk_snprintf(msg, sizeof(msg), TR("Remove remote host \"%s\"? This only deletes the local configuration; remote files are untouched."), name);
  set_dialog_text(dlg, "lb_msg", msg);
  widget_set_text_utf8(dlg, TR("Delete remote host"));
  ok = widget_lookup(dlg, "btn_ok", TRUE);
  if (ok != NULL) {
    widget_set_text_utf8(ok, TR("Delete"));
    widget_on(ok, EVT_CLICK, on_remote_reply_ok, NULL);
  }
  {
    widget_t* cancel = widget_lookup(dlg, "btn_cancel", TRUE);
    if (cancel != NULL) widget_on(cancel, EVT_CLICK, on_close_dialog, NULL);
  }
  dlg_fit(dlg);
  return RET_STOP;
}

static void* remote_probe_worker(void* args) {
  remote_probe_job_t* job = (remote_probe_job_t*)args;
  char* info = NULL;
  char* err = NULL;
  bool_t ok;
  if (job->is_start) {
    ok = remote_start_agent(job->host.host, job->host.port, job->host.token, &info, &err);
  } else {
    ok = remote_ping_info(&job->host, &info, &err);
  }
  if (job->lock != NULL) tk_mutex_lock(job->lock);
  job->ok = ok;
  job->info = info;
  job->err = err;
  job->done = TRUE;
  if (job->lock != NULL) tk_mutex_unlock(job->lock);
  return NULL;
}

static bool_t remote_probe_start_ex(bool_t for_edit, bool_t is_start, bool_t is_local_card,
                                    uint64_t gen, const char* name, const char* host, int32_t port,
                                    const char* token) {
  remote_probe_job_t* job;
  if (s_probe_job != NULL) return FALSE;
  job = (remote_probe_job_t*)TKMEM_ZALLOC(remote_probe_job_t);
  if (job == NULL) return FALSE;
  job->for_edit = for_edit;
  job->is_start = is_start;
  job->is_local_card = is_local_card;
  job->gen = gen;
  tk_strncpy(job->name, name == NULL ? "" : name, sizeof(job->name) - 1);
  job->host.name = xstrdup(name == NULL ? "" : name);
  job->host.host = xstrdup(host == NULL ? "" : host);
  job->host.port = port;
  job->host.token = xstrdup(token == NULL ? "" : token);
  job->lock = tk_mutex_create();
  s_probe_job = job;
  s_probe_thread = tk_thread_create(remote_probe_worker, job);
  if (s_probe_thread == NULL || tk_thread_start(s_probe_thread) != RET_OK) {
    if (s_probe_thread != NULL) tk_thread_destroy(s_probe_thread);
    s_probe_thread = NULL;
    TKMEM_FREE(job->host.name);
    TKMEM_FREE(job->host.host);
    TKMEM_FREE(job->host.token);
    if (job->lock != NULL) tk_mutex_destroy(job->lock);
    TKMEM_FREE(job);
    s_probe_job = NULL;
    return FALSE;
  }
  return TRUE;
}

static bool_t remote_probe_start(bool_t for_edit, bool_t is_start, uint64_t gen, const char* name,
                                 const char* host, int32_t port, const char* token) {
  return remote_probe_start_ex(for_edit, is_start, FALSE, gen, name, host, port, token);
}

static ret_t remote_probe_tick(const timer_info_t* timer) {
  remote_probe_job_t* job;
  bool_t done = FALSE;
  (void)timer;
  job = s_probe_job;
  if (job == NULL) return RET_REPEAT;
  if (job->lock != NULL) tk_mutex_lock(job->lock);
  done = job->done;
  if (job->lock != NULL) tk_mutex_unlock(job->lock);
  if (!done) return RET_REPEAT;
  if (s_probe_thread != NULL) {
    tk_thread_join(s_probe_thread);
    tk_thread_destroy(s_probe_thread);
    s_probe_thread = NULL;
  }
  s_probe_job = NULL;
  if (job->is_start && job->is_local_card) {
    char head[512];
    remote_info_head(job->info, head, sizeof(head));
    if (job->ok) {
      char msg[256];
      if (s_disc_lock == NULL) s_disc_lock = tk_mutex_create();
      if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
      s_local_hub_port = job->host.port;
      tk_strncpy(s_local_hub_token, job->host.token == NULL ? "" : job->host.token,
                 sizeof(s_local_hub_token) - 1);
      s_local_hub_ready = TRUE;
      s_local_hub_external = (local_agent_find_port(job->host.port) == NULL) ? TRUE : FALSE;
      s_local_probe_valid = TRUE;
      s_local_probe_port = job->host.port;
      tk_strncpy(s_local_probe_token, job->host.token == NULL ? "" : job->host.token,
                 sizeof(s_local_probe_token) - 1);
      s_local_probe_online = TRUE;
      tk_strncpy(s_local_probe_detail, head, sizeof(s_local_probe_detail) - 1);
      if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
      local_hub_adopt_idle_workers();
      tk_snprintf(msg, sizeof(msg), TR("Local service started on port %d"), (int)job->host.port);
      add_system_item(msg);
      state_flash(TR("Local service started"));
      remote_disc_rescan_async();
      if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
    } else {
      char msg[512];
      tk_snprintf(msg, sizeof(msg), TR("Failed to start local service: %s"),
                  job->err == NULL ? "?" : job->err);
      if (s_remote_dlg != NULL) {
        widget_t* info_w = widget_lookup(s_remote_dlg, "lb_local_info", TRUE);
        local_service_refresh_ui(s_remote_dlg);
        if (info_w != NULL) set_text_safe(info_w, msg);
      }
      state_flash(msg);
    }
  } else if (job->is_start) {
    char head[512];
    remote_info_head(job->info, head, sizeof(head));
    if (job->ok) {
      remote_status_set(job->name, TRUE, head[0] != '\0' ? head : "OK");
      add_system_item(head[0] != '\0' ? head : TR("Remote service started"));
      state_flash(TR("Remote service started"));
      if (remote_is_local_host(job->host.host)) {
        char portbuf[24];
        s_local_hub_port = job->host.port;
        tk_strncpy(s_local_hub_token, job->host.token == NULL ? "" : job->host.token,
                   sizeof(s_local_hub_token) - 1);
        s_local_hub_ready = TRUE;
        tk_snprintf(portbuf, sizeof(portbuf), "%d", (int)job->host.port);
        local_service_save_cfg(portbuf, job->host.token);
        if (s_remote_dlg != NULL) {
          remote_edit_set(s_remote_dlg, "ed_local_port", portbuf);
          remote_edit_set(s_remote_dlg, "ed_local_token", job->host.token);
        }
        remote_disc_rescan_async();
      }
      remote_catalog_refresh_async();
      catalog_rescan();
    } else {
      remote_status_set(job->name, FALSE,
                        job->err == NULL ? TR("Failed to start remote service") : job->err);
      state_flash(TR("Failed to start remote service"));
      if (job->err != NULL) add_system_item(job->err);
    }
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  } else if (job->for_edit) {
    if (s_remote_edit_dlg != NULL && job->gen == s_redit_gen) {
      widget_t* out = widget_lookup(s_remote_edit_dlg, "lb_redit_test", TRUE);
      widget_t* btn = widget_lookup(s_remote_edit_dlg, "btn_redit_test", TRUE);
      if (out != NULL) {
        if (job->ok) set_text_safe(out, job->info == NULL ? TR("Connection OK") : job->info);
        else set_text_safe(out, job->err == NULL ? TR("Connection failed") : job->err);
      }
      if (btn != NULL) {
        widget_set_enable(btn, TRUE);
        widget_set_sensitive(btn, TRUE);
      }
    }
  } else {
    if (job->name[0] != '\0') {
      if (job->ok) {
        char head[512];
        char brief[512];
        remote_info_head(job->info, head, sizeof(head));
        remote_info_brief(job->info, brief, sizeof(brief));
        remote_status_set(job->name, TRUE, brief);
        state_flash(head[0] != '\0' ? head : TR("Connection OK"));
      } else {
        remote_status_set(job->name, FALSE,
                          job->err == NULL ? TR("Connection failed") : job->err);
        state_flash(job->err == NULL ? TR("Connection failed") : job->err);
      }
    }
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  }
  TKMEM_FREE(job->host.name);
  TKMEM_FREE(job->host.host);
  TKMEM_FREE(job->host.token);
  TKMEM_FREE(job->info);
  TKMEM_FREE(job->err);
  if (job->lock != NULL) tk_mutex_destroy(job->lock);
  TKMEM_FREE(job);
  return RET_REPEAT;
}

static void remote_probe_shutdown(void) {
  remote_probe_job_t* job = s_probe_job;
  if (s_probe_thread != NULL) {
    tk_thread_join(s_probe_thread);
    tk_thread_destroy(s_probe_thread);
    s_probe_thread = NULL;
  }
  if (job != NULL) {
    TKMEM_FREE(job->host.name);
    TKMEM_FREE(job->host.host);
    TKMEM_FREE(job->host.token);
    TKMEM_FREE(job->info);
    TKMEM_FREE(job->err);
    if (job->lock != NULL) tk_mutex_destroy(job->lock);
    TKMEM_FREE(job);
    s_probe_job = NULL;
  }
}

static ret_t on_remote_row_test(void* ctx, event_t* e) {
  const char* name = remote_ev_host(e);
  const remote_host_t* h;
  (void)ctx;
  if (name == NULL) return RET_OK;
  h = remote_host_find(name);
  if (h != NULL) {
    state_flash(TR("Testing connection…"));
    remote_probe_start(FALSE, FALSE, 0, h->name, h->host, h->port, h->token);
  }
  return RET_STOP;
}

static ret_t on_remote_row_edit(void* ctx, event_t* e) {
  const char* name = remote_ev_host(e);
  (void)ctx;
  if (name != NULL) remote_edit_open(remote_host_find(name));
  return RET_STOP;
}

static ret_t on_remote_row_start(void* ctx, event_t* e) {
  const char* name = remote_ev_host(e);
  const remote_host_t* h;
  remote_status_t* rstat;
  bool_t local;
  (void)ctx;
  if (name == NULL) return RET_OK;
  h = remote_host_find(name);
  if (h == NULL) return RET_STOP;
  rstat = remote_status_find(h->name, FALSE);
  if (rstat != NULL && rstat->valid && rstat->online) {
    state_flash(TR("Service is already online"));
    return RET_STOP;
  }
  if (h->token == NULL || h->token[0] == '\0') {
    state_flash(TR("Token is required"));
    return RET_STOP;
  }
  if (!remote_token_safe(h->token)) {
    state_flash(TR("Token may contain only letters, digits, . _ -"));
    return RET_STOP;
  }
  local = remote_is_local_host(h->host);
  if (!local && strchr(h->host, '@') == NULL) {
    state_flash(TR("To start a service on a remote machine, use SSH format user@host, or run pigui-agent on that machine."));
    return RET_STOP;
  }
  /* 无论本机还是 SSH 远端，一律放到后台线程启动，绝不阻塞 UI 线程 */
  state_flash(TR("Starting service…"));
  remote_probe_start(FALSE, TRUE, 0, h->name, h->host, h->port, h->token);
  return RET_STOP;
}

static ret_t on_disc_add(void* ctx, event_t* e) {
  widget_t* btn = e == NULL ? NULL : WIDGET(e->target);
  int32_t idx = btn == NULL ? -1 : widget_get_prop_int(btn, "didx", -1);
  (void)ctx;
  if (idx < 0 || idx >= s_disc_n) return RET_STOP;
  {
    const remote_disc_t* d = &s_disc_list[idx];
    remote_edit_open_ex(NULL, d->name, d->host, d->port,
                        TR("Enter the token shown on the remote machine, then click Test connection."));
  }
  return RET_STOP;
}

static void remote_dlg_empty_state(widget_t* sv, const char* title, const char* sub) {
  widget_t* lb;
  int32_t cy = sv->h / 2;
  lb = label_create(sv, SC(12), cy - SC(24), sv->w - SC(24), SC(22));
  if (lb != NULL) {
    widget_use_style(lb, "remote_empty_title");
    set_text_safe(lb, title);
  }
  lb = label_create(sv, SC(12), cy + SC(2), sv->w - SC(24), SC(20));
  if (lb != NULL) {
    widget_use_style(lb, "remote_empty_sub");
    set_text_safe(lb, sub);
  }
}

static void remote_dlg_populate_disc(widget_t* dlg) {
  widget_t* sv = widget_lookup(dlg, "disc", TRUE);
  int32_t i, y = 0;
  int32_t row_h = SC(58);
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  scroll_view_set_offset(sv, 0, 0);
  for (i = 0; i < s_disc_n; i++) {
    const remote_disc_t* d = &s_disc_list[i];
    widget_t* row;
    widget_t* lb_name;
    widget_t* lb_addr;
    widget_t* btn;
    bool_t exists = FALSE;
    int32_t j;
    char namebuf[160];
    char addr[128];
    if (d == NULL) continue;
    for (j = 0; j < remote_hosts_count(); j++) {
      const remote_host_t* h = remote_host_at(j);
      if (h != NULL && remote_host_matches_disc(h, d)) {
        exists = TRUE;
        break;
      }
    }
    row = view_create(sv, 0, y, sv->w, row_h);
    if (row == NULL) continue;
    widget_set_name(row, "disc_row");
    widget_use_style(row, "remote_row");
    tk_snprintf(namebuf, sizeof(namebuf), "%s", d->name == NULL ? "?" : d->name);
    tk_snprintf(addr, sizeof(addr), "%s:%d", d->host == NULL ? "?" : d->host, (int)d->port);
    lb_name = label_create(row, SC(12), SC(7), sv->w - SC(96), SC(22));
    widget_set_name(lb_name, "dname");
    widget_use_style(lb_name, "remote_row_name");
    set_text_safe(lb_name, namebuf);
    lb_addr = label_create(row, SC(12), SC(29), sv->w - SC(96), SC(18));
    widget_set_name(lb_addr, "daddr");
    widget_use_style(lb_addr, "remote_row_addr");
    set_text_safe(lb_addr, addr);
    btn = button_create(row, sv->w - SC(74), SC(14), SC(64), SC(30));
    if (btn != NULL) {
      widget_set_name(btn, "btn_disc_add");
      widget_use_style(btn, "remote_btn");
      widget_set_text_utf8(btn, TR(exists ? "Added" : "Add"));
      widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
      widget_set_sensitive(btn, exists ? FALSE : TRUE);
      widget_set_enable(btn, exists ? FALSE : TRUE);
      if (!exists) {
        widget_set_prop_int(btn, "didx", i);
        widget_on(btn, EVT_CLICK, on_disc_add, NULL);
      }
    }
    y += row_h + SC(6);
  }
  if (s_disc_n == 0) {
    remote_dlg_empty_state(sv, s_disc_scanning ? TR("Scanning LAN…") : TR("No services discovered"),
                           s_disc_scanning ? "" : TR("Click Scan LAN to refresh"));
    scroll_view_set_virtual_h(sv, sv->h);
  } else {
    scroll_view_set_virtual_h(sv, y + SC(2));
  }
  {
    widget_t* sb = widget_lookup(sv, "scroll_bar", FALSE);
    if (sb != NULL) widget_set_visible(sb, s_disc_n > 0 && y > sv->h);
  }
  style_scale_apply_tree(sv);
  widget_invalidate_force(sv, NULL);
}

static int32_t s_remote_row_bw = 0;
static int32_t s_remote_row_bws = 0;

/* 按实际文案宽度算按钮宽（CJK/拉丁/西里尔都按字体现测），避免长翻译把文字挤出按钮边界。 */
static int32_t remote_btn_pref_w(widget_t* parent, const char* style, const char* text,
                                 int32_t min_w, int32_t hpad) {
  widget_t* tmp = parent == NULL ? NULL : button_create(parent, 0, 0, SC(10), SC(10));
  int32_t w = min_w;
  if (tmp != NULL) {
    float_t tw;
    widget_set_visible(tmp, FALSE);
    widget_use_style(tmp, style);
    if (tmp->need_update_style) widget_update_style(tmp);
    widget_set_text_utf8(tmp, text == NULL ? "" : text);
    tw = widget_measure_text(tmp, tmp->text.str);
    widget_destroy(tmp);
    if (tw > 0.5f) {
      int32_t need = (int32_t)(tw + 0.5f) + SC(hpad);
      if (need > w) w = need;
    }
  }
  return w;
}

/* 底栏一排按钮：从左边开始流式排，Close 固定在右下；文案太长时先减内边距/间距，再不够才截断。 */
static void remote_dlg_layout_bottom(widget_t* dlg) {
  static const char* names[4] = {"btn_remote_scan", "btn_remote_refresh", "btn_remote_add",
                                 "btn_remote_copy"};
  widget_t* btns[4] = {NULL, NULL, NULL, NULL};
  widget_t* close_btn;
  int32_t i;
  int32_t x = SC(28);
  int32_t end;
  int32_t avail;
  int32_t widths[4];
  int32_t tw[4];
  int32_t gap, pad;
  int32_t total = 0;
  if (dlg == NULL) return;
  close_btn = widget_lookup(dlg, "btn_remote_close", TRUE);
  if (close_btn != NULL) {
    int32_t cw = dlg_btn_pref_w(close_btn, SC(96));
    dlg_pin(close_btn, dlg->w - SC(28) - cw, close_btn->y, cw, close_btn->h);
  }
  end = close_btn != NULL ? close_btn->x - SC(12) : dlg->w - SC(28);
  avail = end - x;
  for (i = 0; i < 4; i++) {
    btns[i] = widget_lookup(dlg, names[i], TRUE);
    widths[i] = btns[i] == NULL ? 0 : btns[i]->w;
    tw[i] = 0;
    if (btns[i] != NULL) {
      float_t mw;
      if (btns[i]->need_update_style) widget_update_style(btns[i]);
      mw = widget_measure_text(btns[i], btns[i]->text.str);
      if (mw > 0.5f) tw[i] = (int32_t)(mw + 0.5f);
    }
  }
  /* 先试宽松内边距（左右各 12）+ 间距 12；放不下再收紧 */
  for (int pass = 0; pass < 2; pass++) {
    gap = (pass == 0) ? SC(12) : SC(8);
    pad = (pass == 0) ? SC(24) : SC(16);
    total = gap * 3;
    for (i = 0; i < 4; i++) {
      int32_t minw = btns[i] == NULL ? 0 : (pass == 0 ? btns[i]->w : widths[i]);
      widths[i] = minw;
      if (tw[i] > 0) {
        int32_t need = tw[i] + pad;
        if (need > widths[i]) widths[i] = need;
      }
      total += widths[i];
    }
    if (total <= avail) break;
  }
  if (total > avail) {
    /* 极端长翻译：按比例压到可用宽度内（文字会由按钮自身椭圆裁切，但不会压到 Close）。 */
    int32_t over = total - avail;
    for (i = 3; i >= 0 && over > 0; i--) {
      int32_t minw = SC(56);
      int32_t cut = tk_min(over, tk_max(0, widths[i] - minw));
      widths[i] -= cut;
      over -= cut;
    }
  }
  for (i = 0; i < 4; i++) {
    if (btns[i] == NULL) continue;
    dlg_pin(btns[i], x, btns[i]->y, widths[i], btns[i]->h);
    x += widths[i] + gap;
  }
}

static void remote_dlg_populate(widget_t* dlg) {
  widget_t* sv = widget_lookup(dlg, "hosts", TRUE);
  int32_t n = remote_hosts_count();
  int32_t i, y = 0;
  int32_t row_h = SC(76);
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  scroll_view_set_offset(sv, 0, 0);
  {
    int32_t bw0 = SC(48), bw1, bw2, bw3, bws0, bws1;
    bw1 = remote_btn_pref_w(sv, "remote_btn", TR("Edit"), SC(48), 18);
    bw2 = remote_btn_pref_w(sv, "remote_btn", TR("Test"), SC(48), 18);
    bw3 = remote_btn_pref_w(sv, "remote_btn", TR("Delete"), SC(48), 18);
    bws0 = remote_btn_pref_w(sv, "remote_btn", TR("Start service"), SC(84), 18);
    bws1 = remote_btn_pref_w(sv, "remote_btn", TR("Update service"), SC(84), 18);
    if (bws1 > bws0) bws0 = bws1;
    if (bw1 > bw0) bw0 = bw1;
    if (bw2 > bw0) bw0 = bw2;
    if (bw3 > bw0) bw0 = bw3;
    s_remote_row_bw = bw0;
    s_remote_row_bws = bws0;
  }
  for (i = 0; i < n; i++) {
    const remote_host_t* h = remote_host_at(i);
    widget_t* row;
    widget_t* lb_name;
    widget_t* lb_addr;
    widget_t* lb_status;
    widget_t* btn;
    char addr[256];
    char namebuf[160];
    remote_status_t* rstat;
    int32_t bw = s_remote_row_bw, bws = s_remote_row_bws, gap = SC(6);
    int32_t total = bw * 3 + bws + gap * 3;
    int32_t bx = sv->w - total - SC(8);
    int32_t text_w = bx - SC(22);
    if (h == NULL) continue;
    if (text_w < SC(80)) text_w = SC(80);
    row = view_create(sv, 0, y, sv->w, row_h);
    if (row == NULL) continue;
    widget_set_name(row, "rhost_row");
    widget_use_style(row, "remote_row");
    tk_snprintf(namebuf, sizeof(namebuf), "%s", h->name == NULL ? "?" : h->name);
    tk_snprintf(addr, sizeof(addr), "%s:%d", h->host == NULL ? "?" : h->host, (int)h->port);
    lb_name = label_create(row, SC(12), SC(7), text_w, SC(22));
    widget_set_name(lb_name, "rname");
    widget_use_style(lb_name, "remote_row_name");
    widget_set_prop_bool(lb_name, WIDGET_PROP_ELLIPSES, TRUE);
    set_text_safe(lb_name, namebuf);
    lb_addr = label_create(row, SC(12), SC(29), text_w, SC(18));
    widget_set_name(lb_addr, "raddr");
    widget_use_style(lb_addr, "remote_row_addr");
    widget_set_prop_bool(lb_addr, WIDGET_PROP_ELLIPSES, TRUE);
    set_text_safe(lb_addr, addr);
    lb_status = label_create(row, SC(12), SC(50), text_w, SC(18));
    widget_set_name(lb_status, "rstatus");
    widget_use_style(lb_status, "remote_row_status");
    widget_set_prop_bool(lb_status, WIDGET_PROP_ELLIPSES, TRUE);

    rstat = remote_status_find(h->name, FALSE);
    if (rstat != NULL && rstat->valid) {
      char line[600];
      tk_snprintf(line, sizeof(line), "%s · %s",
                  rstat->online ? TR("Online") : TR("Offline"),
                  rstat->detail[0] != '\0' ? rstat->detail : "?");
      set_text_safe(lb_status, line);
    } else {
      set_text_safe(lb_status, TR("Not checked yet"));
    }

    {
      int32_t by = (row_h - SC(30)) / 2;
      btn = button_create(row, bx, by, bw, SC(30));
      if (btn != NULL) {
        widget_set_name(btn, "redit");
        widget_use_style(btn, "remote_btn");
        widget_set_text_utf8(btn, TR("Edit"));
        widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
        widget_set_prop_str(btn, "rhost", h->name);
        widget_on(btn, EVT_CLICK, on_remote_row_edit, NULL);
      }
      btn = button_create(row, bx + bw + gap, by, bw, SC(30));
      if (btn != NULL) {
        widget_set_name(btn, "rtest");
        widget_use_style(btn, "remote_btn");
        widget_set_text_utf8(btn, TR("Test"));
        widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
        widget_set_prop_str(btn, "rhost", h->name);
        widget_on(btn, EVT_CLICK, on_remote_row_test, NULL);
      }
      btn = button_create(row, bx + (bw + gap) * 2, by, bws, SC(30));
      if (btn != NULL) {
        bool_t online_now = (rstat != NULL && rstat->valid && rstat->online) ? TRUE : FALSE;
        widget_set_name(btn, "rstart");
        widget_use_style(btn, "remote_btn");
        widget_set_text_utf8(btn, online_now ? TR("Update service") : TR("Start service"));
        widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
        widget_set_prop_str(btn, "rhost", h->name);
        widget_set_enable(btn, TRUE);
        widget_set_sensitive(btn, TRUE);
        widget_on(btn, EVT_CLICK, on_remote_row_start, NULL);
      }
      btn = button_create(row, bx + (bw + gap) * 2 + bws + gap, by, bw, SC(30));
      if (btn != NULL) {
        widget_set_name(btn, "rdel");
        widget_use_style(btn, "remote_btn_danger");
        widget_set_text_utf8(btn, TR("Delete"));
        widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
        widget_set_prop_str(btn, "rhost", h->name);
        widget_on(btn, EVT_CLICK, on_remote_row_del, NULL);
      }
    }
    y += row_h + SC(6);
  }
  if (n == 0) {
    remote_dlg_empty_state(sv, TR("No saved hosts yet"),
                           TR("Click Add host, or pick a discovered service"));
    scroll_view_set_virtual_h(sv, sv->h);
  } else {
    scroll_view_set_virtual_h(sv, y + SC(2));
  }
  {
    widget_t* sb = widget_lookup(sv, "scroll_bar", FALSE);
    if (sb != NULL) widget_set_visible(sb, n > 0 && y > sv->h);
  }
  style_scale_apply_tree(sv);
  widget_invalidate_force(sv, NULL);
  remote_dlg_populate_disc(dlg);
  local_service_refresh_ui(dlg);
  {
    widget_t* hint = widget_lookup(dlg, "lb_remote_hint", TRUE);
    if (hint != NULL) {
      if (s_disc_scanning) {
        set_text_safe(hint, TR("Scanning LAN…"));
      } else if (s_disc_n > 0) {
        char hb[160];
        tk_snprintf(hb, sizeof(hb), "mDNS · %d", (int)s_disc_n);
        set_text_safe(hint, hb);
      } else {
        set_text_safe(hint, "mDNS · _pigui-agent._tcp.local");
      }
    }
  }
}

static ret_t on_remote_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_remote_dlg = NULL;
  return RET_OK;
}

static ret_t on_remote_edit_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_remote_edit_dlg = NULL;
  return RET_OK;
}

static ret_t on_btn_remote_close(void* ctx, event_t* e) {
  (void)ctx;
  return on_close_dialog(NULL, e);
}

static ret_t on_remote_reply_refresh(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  remote_disc_rescan_async();
  remote_catalog_refresh_async();
  catalog_rescan();
  if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  state_flash(TR("Refreshing remote sessions…"));
  return RET_OK;
}

static ret_t on_remote_reply_scan(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  remote_disc_rescan_async();
  if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  state_flash(TR("Scanning LAN…"));
  return RET_OK;
}

static ret_t on_remote_reply_add(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  remote_edit_open(NULL);
  return RET_OK;
}

static ret_t on_remote_reply_copy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (clip_set_text_utf8("node pigui-agent.js --port 8765 --token <your-token>")) {
    state_flash(TR("Copied agent command"));
  }
  return RET_OK;
}

static ret_t on_remote_reply_copy_mcp(void* ctx, event_t* e) {
  char buf[1024];
  char script[512];
  const char* root = app_res_root();
  char* p1 = NULL;
  char* q = script;
  (void)ctx;
  (void)e;
  if (root != NULL && root[0] != '\0') {
    p1 = path_join(root, "../tools/pigui-mcp.js");
    if (p1 == NULL || !path_exists(p1)) {
      TKMEM_FREE(p1);
      p1 = path_join(root, "../../tools/pigui-mcp.js");
    }
  }
  if (p1 != NULL && path_exists(p1)) {
    tk_strncpy(script, p1, sizeof(script) - 1);
  } else {
    tk_strncpy(script, "tools/pigui-mcp.js", sizeof(script) - 1);
  }
  script[sizeof(script) - 1] = '\0';
  for (q = script; *q != '\0'; q++) {
    if (*q == '\\') *q = '/';
  }
  tk_snprintf(buf, sizeof(buf),
              "{\"mcpServers\":{\"pigui\":{\"command\":\"node\",\"args\":[\"%s\"]}}}",
              script);
  if (clip_set_text_utf8(buf)) state_flash(TR("Copied MCP config"));
  TKMEM_FREE(p1);
  return RET_OK;
}

/* ==================== M4.7：工作区外访问授权卡片 ==================== */
static widget_t* s_approval_dlg = NULL;
static char s_approval_id[96];

static void remote_approval_send(bool_t allow);

static ret_t on_approval_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_approval_dlg = NULL;
  /* 用户直接关窗：视为拒绝并回传 approval_respond */
  if (s_approval_id[0] != '\0') {
    remote_approval_send(FALSE);
  }
  return RET_OK;
}

static void remote_approval_send(bool_t allow) {
  int32_t port;
  char* err = NULL;
  if (s_approval_id[0] == '\0') return;
  local_service_load();
  port = atoi(s_local_port);
  if (port <= 0) port = REMOTE_DEFAULT_PORT;
  if (!remote_approval_respond_ex("127.0.0.1", port, s_local_token, s_approval_id, allow,
                                  s_local_ui_nonce[0] != '\0' ? s_local_ui_nonce : NULL, &err)) {
    TKMEM_FREE(err);
    err = NULL;
    /* 回退：外部启动的 agent 可能使用文件 nonce */
    if (!remote_approval_respond("127.0.0.1", port, s_local_token, s_approval_id, allow, &err)) {
      app_logf("approval_respond failed: %s", err == NULL ? "?" : err);
    }
  }
  TKMEM_FREE(err);
  s_approval_id[0] = '\0';
  if (s_approval_dlg != NULL) {
    widget_t* d = s_approval_dlg;
    s_approval_dlg = NULL;
    window_close(d);
  }
}

static ret_t on_approval_allow(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  remote_approval_send(TRUE);
  return RET_OK;
}

static ret_t on_approval_deny(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  remote_approval_send(FALSE);
  return RET_OK;
}

static void remote_approval_prompt(const char* approval_id, const char* requested_path,
                                   const char* op) {
  widget_t* dlg;
  widget_t* ok;
  widget_t* cancel;
  char msg[640];
  if (approval_id == NULL || approval_id[0] == '\0') return;
  if (s_approval_dlg != NULL) return;
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return;
  s_approval_dlg = dlg;
  widget_on(dlg, EVT_DESTROY, on_approval_dlg_destroy, NULL);
  tk_strncpy(s_approval_id, approval_id, sizeof(s_approval_id) - 1);
  s_approval_id[sizeof(s_approval_id) - 1] = '\0';
  set_dialog_text(dlg, "lb_title", TR("External access request"));
  tk_snprintf(msg, sizeof(msg),
              TR("An agent requests read access outside the workspace (or to a sensitive file):\n%s\n\nOperation: %s\n\nAllow once? (Not allowing keeps it blocked.)"),
              requested_path == NULL ? "" : requested_path, op == NULL ? "rt_read" : op);
  set_dialog_text(dlg, "lb_msg", msg);
  widget_set_text_utf8(dlg, TR("External access request"));
  ok = widget_lookup(dlg, "btn_ok", TRUE);
  if (ok != NULL) {
    widget_set_text_utf8(ok, TR("Allow once"));
    widget_on(ok, EVT_CLICK, on_approval_allow, NULL);
  }
  cancel = widget_lookup(dlg, "btn_cancel", TRUE);
  if (cancel != NULL) widget_on(cancel, EVT_CLICK, on_approval_deny, NULL);
  dlg_fit(dlg);
}

/* ==================== 本机常驻审批轮询（无会话订阅时也能弹授权卡片） ==================== */
typedef struct _approval_poll_job_t {
  int32_t port;
  char token[192];
  char nonce[80];
  char* json;
  bool_t done;
} approval_poll_job_t;

static approval_poll_job_t* s_appr_poll = NULL;
static tk_thread_t* s_appr_thread = NULL;
static tk_mutex_t* s_appr_lock = NULL;

static bool_t approval_reply_ok(const char* json) {
  bool_t ok = FALSE;
  cJSON* root = (json == NULL) ? NULL : cJSON_Parse(json);
  if (root != NULL) {
    cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
    ok = cJSON_IsTrue(okv) ? TRUE : FALSE;
    cJSON_Delete(root);
  }
  return ok;
}

static void* approval_poll_thread(void* arg) {
  approval_poll_job_t* job = (approval_poll_job_t*)arg;
  char* json = NULL;
  char* err = NULL;
  if (remote_list_approvals(job->port, job->token, job->nonce[0] != '\0' ? job->nonce : NULL,
                            &json, &err)) {
    if (!approval_reply_ok(json)) {
      /* nonce 失配（外部启动 agent）→ 用文件 nonce 重试 */
      TKMEM_FREE(json);
      json = NULL;
      TKMEM_FREE(err);
      err = NULL;
      if (!remote_list_approvals(job->port, job->token, NULL, &json, &err)) {
        TKMEM_FREE(json);
        json = NULL;
      }
    }
    job->json = json;
  } else {
    TKMEM_FREE(json);
  }
  TKMEM_FREE(err);
  if (s_appr_lock != NULL) tk_mutex_lock(s_appr_lock);
  job->done = TRUE;
  if (s_appr_lock != NULL) tk_mutex_unlock(s_appr_lock);
  return NULL;
}

static ret_t approval_poll_tick(const timer_info_t* timer) {
  (void)timer;
  if (s_appr_lock == NULL) s_appr_lock = tk_mutex_create();
  if (s_appr_thread != NULL) {
    approval_poll_job_t* job = s_appr_poll;
    bool_t done = FALSE;
    if (job == NULL) return RET_REPEAT;
    if (s_appr_lock != NULL) tk_mutex_lock(s_appr_lock);
    done = job->done;
    if (s_appr_lock != NULL) tk_mutex_unlock(s_appr_lock);
    if (!done) return RET_REPEAT;
    tk_thread_join(s_appr_thread);
    tk_thread_destroy(s_appr_thread);
    s_appr_thread = NULL;
    s_appr_poll = NULL;
    if (job->json != NULL && s_approval_dlg == NULL) {
      cJSON* root = cJSON_Parse(job->json);
      if (root != NULL) {
        cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
        cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "approvals");
        if (cJSON_IsTrue(okv) && cJSON_IsArray(arr)) {
          cJSON* item = NULL;
          cJSON_ArrayForEach(item, arr) {
            cJSON* idv = cJSON_GetObjectItemCaseSensitive(item, "approvalId");
            cJSON* pp = cJSON_GetObjectItemCaseSensitive(item, "requestedPath");
            cJSON* op = cJSON_GetObjectItemCaseSensitive(item, "op");
            if (!cJSON_IsString(idv) || idv->valuestring == NULL) continue;
            remote_approval_prompt(idv->valuestring,
                                   cJSON_IsString(pp) && pp->valuestring ? pp->valuestring : "",
                                   cJSON_IsString(op) && op->valuestring ? op->valuestring : "rt_read");
            break;
          }
        }
        cJSON_Delete(root);
      }
    }
    TKMEM_FREE(job->json);
    TKMEM_FREE(job);
    return RET_REPEAT;
  }
  if (!s_local_hub_ready) return RET_REPEAT;
  ensure_local_ui_nonce();
  {
    approval_poll_job_t* job = TKMEM_ZALLOC(approval_poll_job_t);
    if (job == NULL) return RET_REPEAT;
    job->port = s_local_hub_port > 0 ? s_local_hub_port : REMOTE_DEFAULT_PORT;
    tk_strncpy(job->token, s_local_hub_token, sizeof(job->token) - 1);
    tk_strncpy(job->nonce, s_local_ui_nonce, sizeof(job->nonce) - 1);
    s_appr_poll = job;
    s_appr_thread = tk_thread_create(approval_poll_thread, job);
    if (s_appr_thread == NULL || tk_thread_start(s_appr_thread) != RET_OK) {
      if (s_appr_thread != NULL) tk_thread_destroy(s_appr_thread);
      s_appr_thread = NULL;
      s_appr_poll = NULL;
      TKMEM_FREE(job);
    }
  }
  return RET_REPEAT;
}

static void remote_dlg_layout_local_btns(widget_t* dlg) {
  widget_t* card;
  widget_t* b_copy;
  widget_t* b_qr;
  widget_t* b_stop;
  int32_t pad = SC(20);
  int32_t gap = SC(6);
  int32_t avail, y, bh;
  int32_t w0, w1, w2, sum;
  if (dlg == NULL) return;
  card = widget_lookup(dlg, "local_service", TRUE);
  b_copy = widget_lookup(dlg, "btn_local_copy", TRUE);
  b_qr = widget_lookup(dlg, "btn_local_qr", TRUE);
  b_stop = widget_lookup(dlg, "btn_local_stop", TRUE);
  if (card == NULL || b_copy == NULL || b_qr == NULL || b_stop == NULL) return;
  avail = tk_max(SC(180), card->w - 2 * pad);
  y = b_copy->y;
  bh = b_copy->h > 0 ? b_copy->h : SC(36);
  w0 = dlg_btn_pref_w(b_copy, SC(76));
  w1 = dlg_btn_pref_w(b_qr, SC(64));
  w2 = dlg_btn_pref_w(b_stop, SC(54));
  sum = w0 + w1 + w2 + 2 * gap;
  if (sum < avail) {
    int32_t extra = avail - sum;
    int32_t add = extra / 3;
    w0 += add;
    w1 += add;
    w2 += extra - 2 * add;
  } else if (sum > avail) {
    int32_t budget = tk_max(SC(150), avail - 2 * gap);
    int32_t wsum = tk_max(1, w0 + w1 + w2);
    w0 = tk_max(SC(48), (w0 * budget) / wsum);
    w1 = tk_max(SC(44), (w1 * budget) / wsum);
    w2 = tk_max(SC(40), budget - w0 - w1);
    widget_set_prop_bool(b_copy, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_prop_bool(b_qr, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_prop_bool(b_stop, WIDGET_PROP_ELLIPSES, TRUE);
  }
  dlg_pin(b_copy, pad, y, w0, bh);
  dlg_pin(b_qr, pad + w0 + gap, y, w1, bh);
  dlg_pin(b_stop, pad + w0 + gap + w1 + gap, y, w2, bh);
}

static ret_t on_btn_remote(void* ctx, event_t* e) {
  widget_t* dlg;
  widget_t* ed;
  (void)ctx;
  (void)e;
  if (s_remote_dlg != NULL) return RET_OK;
  local_service_load();
  if (s_local_token[0] == '\0') {
    remote_gen_token(s_local_token, sizeof(s_local_token));
    local_service_save_cfg(s_local_port, s_local_token);
  }
  dlg = open_dialog_no_fit("dlg_remote");
  if (dlg == NULL) return RET_OK;
  s_remote_dlg = dlg;
  remote_dlg_layout_bottom(dlg);
  remote_dlg_layout_local_btns(dlg);
  widget_on(dlg, EVT_DESTROY, on_remote_dlg_destroy, NULL);
  remote_edit_set(dlg, "ed_local_port", s_local_port);
  remote_edit_set(dlg, "ed_local_token", s_local_token);
  ed = widget_lookup(dlg, "ed_local_port", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  ed = widget_lookup(dlg, "ed_local_token", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  {
    widget_t* b = widget_lookup(dlg, "btn_local_start", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_local_start, NULL);
    b = widget_lookup(dlg, "btn_local_stop", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_local_stop, NULL);
    b = widget_lookup(dlg, "btn_local_copy", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_local_copy, NULL);
    b = widget_lookup(dlg, "btn_local_qr", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_local_qr, NULL);
    b = widget_lookup(dlg, "btn_remote_close", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_btn_remote_close, NULL);
    b = widget_lookup(dlg, "btn_remote_refresh", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_refresh, NULL);
    b = widget_lookup(dlg, "btn_remote_add", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_add, NULL);
    b = widget_lookup(dlg, "btn_remote_copy", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_copy, NULL);
    b = widget_lookup(dlg, "btn_remote_copy_mcp", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_copy_mcp, NULL);
    b = widget_lookup(dlg, "btn_remote_scan", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_scan, NULL);
  }
  {
    widget_t* sv = widget_lookup(dlg, "hosts", TRUE);
    if (sv != NULL) widget_on(sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, sv);
    sv = widget_lookup(dlg, "disc", TRUE);
    if (sv != NULL) widget_on(sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, sv);
  }
  remote_dlg_populate(dlg);
  widget_add_timer(dlg, remote_scan_tick, 120);
  remote_disc_rescan_async();
  remote_catalog_refresh_async();
  return RET_OK;
}

static ret_t on_redit_cancel(void* ctx, event_t* e) {
  (void)ctx;
  return on_close_dialog(NULL, e);
}

static ret_t on_redit_test(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_edit_dlg;
  widget_t* out;
  widget_t* btn;
  char* host = NULL;
  char* port_s = NULL;
  char* token = NULL;
  char* name = NULL;
  int32_t port;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  name = remote_dlg_field(dlg, "ed_remote_name");
  host = remote_dlg_field(dlg, "ed_remote_host");
  port_s = remote_dlg_field(dlg, "ed_remote_port");
  token = remote_dlg_field(dlg, "ed_remote_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) port = REMOTE_DEFAULT_PORT;
  out = widget_lookup(dlg, "lb_redit_test", TRUE);
  btn = widget_lookup(dlg, "btn_redit_test", TRUE);
  if (host[0] == '\0') {
    if (out != NULL) set_text_safe(out, TR("Host is required"));
  } else if (s_probe_job == NULL) {
    if (remote_probe_start(TRUE, FALSE, s_redit_gen, name[0] != '\0' ? name : host, host, port,
                           token)) {
      if (out != NULL) set_text_safe(out, TR("Testing connection…"));
      if (btn != NULL) {
        widget_set_enable(btn, FALSE);
        widget_set_sensitive(btn, FALSE);
      }
    } else if (out != NULL) {
      set_text_safe(out, TR("Testing connection…"));
    }
  } else if (out != NULL) {
    set_text_safe(out, TR("Testing connection…"));
  }
  TKMEM_FREE(name);
  TKMEM_FREE(host);
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
  return RET_OK;
}

static ret_t on_redit_ok(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_edit_dlg;
  widget_t* out;
  char* name;
  char* host;
  char* port_s;
  char* token;
  char* err = NULL;
  int32_t port;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  name = remote_dlg_field(dlg, "ed_remote_name");
  host = remote_dlg_field(dlg, "ed_remote_host");
  port_s = remote_dlg_field(dlg, "ed_remote_port");
  token = remote_dlg_field(dlg, "ed_remote_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) port = REMOTE_DEFAULT_PORT;
  if (name[0] == '\0') {
    TKMEM_FREE(name);
    name = xstrdup(host);
  }
  out = widget_lookup(dlg, "lb_redit_test", TRUE);
  if (host[0] == '\0') {
    if (out != NULL) set_text_safe(out, TR("Host is required"));
  } else if (token[0] != '\0' && !remote_token_safe(token)) {
    if (out != NULL) set_text_safe(out, TR("Token may contain only letters, digits, . _ -"));
  } else if (remote_host_upsert(s_remote_edit_old, name, host, port, token, &err)) {
    char msg[256];
    remote_status_invalidate(s_remote_edit_old);
    remote_status_invalidate(name);
    if (s_remote_edit_old[0] != '\0' && !tk_str_eq(s_remote_edit_old, name)) {
      remote_catalog_cache_drop_host(s_remote_edit_old);
    }
    tk_snprintf(msg, sizeof(msg), TR("Saved remote host %s"), name);
    add_system_item(msg);
    state_flash(TR("Remote host saved"));
    window_close(dlg);
    remote_catalog_refresh_async();
    catalog_rescan();
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  } else if (out != NULL) {
    set_text_safe(out, err == NULL ? TR("Failed to save remote host") : err);
  }
  TKMEM_FREE(err);
  TKMEM_FREE(name);
  TKMEM_FREE(host);
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
  return RET_OK;
}

static void remote_edit_open_ex(const remote_host_t* h, const char* pf_name, const char* pf_host,
                                int32_t pf_port, const char* hint) {
  widget_t* dlg;
  widget_t* ed;
  if (s_remote_edit_dlg != NULL) return;
  dlg = open_dialog_no_fit("dlg_remote_edit");
  if (dlg == NULL) return;
  s_remote_edit_dlg = dlg;
  s_redit_gen++;
  widget_on(dlg, EVT_DESTROY, on_remote_edit_destroy, NULL);
  {
    widget_t* b_test = widget_lookup(dlg, "btn_redit_test", TRUE);
    widget_t* b_cancel = widget_lookup(dlg, "btn_redit_cancel", TRUE);
    widget_t* b_ok = widget_lookup(dlg, "btn_redit_ok", TRUE);
    int32_t pad = SC(24);
    int32_t gap = SC(10);
    int32_t y = (b_ok != NULL) ? b_ok->y : (dlg->h - SC(64));
    int32_t bh = (b_ok != NULL && b_ok->h > 0) ? b_ok->h : SC(38);
    int32_t w_test = dlg_btn_pref_w(b_test, SC(140));
    int32_t w_cancel = dlg_btn_pref_w(b_cancel, SC(96));
    int32_t w_ok = dlg_btn_pref_w(b_ok, SC(96));
    int32_t avail = tk_max(SC(200), dlg->w - 2 * pad);
    if (w_test + w_cancel + w_ok + 2 * gap > avail) {
      int32_t budget = tk_max(SC(160), avail - 2 * gap);
      int32_t sum = tk_max(1, w_test + w_cancel + w_ok);
      w_test = tk_max(SC(72), (w_test * budget) / sum);
      w_cancel = tk_max(SC(56), (w_cancel * budget) / sum);
      w_ok = tk_max(SC(56), budget - w_test - w_cancel);
      if (b_test != NULL) widget_set_prop_bool(b_test, WIDGET_PROP_ELLIPSES, TRUE);
      if (b_cancel != NULL) widget_set_prop_bool(b_cancel, WIDGET_PROP_ELLIPSES, TRUE);
      if (b_ok != NULL) widget_set_prop_bool(b_ok, WIDGET_PROP_ELLIPSES, TRUE);
    }
    if (b_test != NULL) {
      dlg_pin(b_test, pad, y, w_test, bh);
      widget_on(b_test, EVT_CLICK, on_redit_test, NULL);
    }
    if (b_ok != NULL) {
      dlg_pin(b_ok, dlg->w - pad - w_ok, y, w_ok, bh);
      widget_on(b_ok, EVT_CLICK, on_redit_ok, NULL);
    }
    if (b_cancel != NULL) {
      dlg_pin(b_cancel, dlg->w - pad - w_ok - gap - w_cancel, y, w_cancel, bh);
      widget_on(b_cancel, EVT_CLICK, on_redit_cancel, NULL);
    }
  }
  ed = widget_lookup(dlg, "ed_remote_name", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  ed = widget_lookup(dlg, "ed_remote_host", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  ed = widget_lookup(dlg, "ed_remote_port", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  ed = widget_lookup(dlg, "ed_remote_token", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);

  if (h != NULL) {
    char portbuf[24];
    tk_strncpy(s_remote_edit_old, h->name == NULL ? "" : h->name, sizeof(s_remote_edit_old) - 1);
    set_dialog_text(dlg, "lb_redit_title", TR("Edit remote host"));
    widget_set_text_utf8(dlg, TR("Edit remote host"));
    remote_edit_set(dlg, "ed_remote_name", h->name);
    remote_edit_set(dlg, "ed_remote_host", h->host);
    tk_snprintf(portbuf, sizeof(portbuf), "%d", (int)h->port);
    remote_edit_set(dlg, "ed_remote_port", portbuf);
    remote_edit_set(dlg, "ed_remote_token", h->token == NULL ? "" : h->token);
  } else {
    s_remote_edit_old[0] = '\0';
    set_dialog_text(dlg, "lb_redit_title", TR("Add remote host"));
    widget_set_text_utf8(dlg, TR("Add remote host"));
    remote_edit_set(dlg, "ed_remote_name", pf_name == NULL ? "" : pf_name);
    remote_edit_set(dlg, "ed_remote_host", pf_host == NULL ? "" : pf_host);
    if (pf_port > 0 && pf_port <= 65535) {
      char portbuf[24];
      tk_snprintf(portbuf, sizeof(portbuf), "%d", (int)pf_port);
      remote_edit_set(dlg, "ed_remote_port", portbuf);
    } else {
      remote_edit_set(dlg, "ed_remote_port", "8765");
    }
    remote_edit_set(dlg, "ed_remote_token", "");
  }
  set_dialog_text(dlg, "lb_redit_test", hint == NULL ? "" : hint);
}

static void remote_edit_open(const remote_host_t* h) {
  remote_edit_open_ex(h, NULL, NULL, 0, NULL);
}

static widget_t* s_about_dlg = NULL;

static void about_update_refresh(widget_t* dlg) {
  updater_status_t st;
  widget_t* w;
  widget_t* btn;
  widget_t* pb;
  char buf[512];
  if (dlg == NULL) return;
  updater_get_status(&st);
  w = widget_lookup(dlg, "lb_update_current", TRUE);
  if (w != NULL) {
    tk_snprintf(buf, sizeof(buf), TR("Current version v%s"),
                st.current_version[0] != '\0' ? st.current_version : PIGUI_VERSION);
    widget_set_text_utf8(w, buf);
  }
  w = widget_lookup(dlg, "lb_update_status", TRUE);
  btn = widget_lookup(dlg, "btn_upgrade", TRUE);
  pb = widget_lookup(dlg, "pb_update", TRUE);
  {
    const char* btn_text = TR("Upgrade");
    bool_t enabled = TRUE;
    switch (st.state) {
      case UPDATER_IDLE:
        set_text_safe(w, TR("Check GitHub Releases and download the latest version."));
        btn_text = TR("Upgrade");
        break;
      case UPDATER_CHECKING:
        set_text_safe(w, TR("Checking GitHub for the latest version…"));
        btn_text = TR("Checking…");
        enabled = FALSE;
        break;
      case UPDATER_UP_TO_DATE:
        tk_snprintf(buf, sizeof(buf), TR("You're up to date (v%s)."),
                    st.latest_version[0] != '\0' ? st.latest_version : st.current_version);
        set_text_safe(w, buf);
        btn_text = TR("Check again");
        break;
      case UPDATER_DOWNLOADING:
        if (st.progress >= 0) {
          tk_snprintf(buf, sizeof(buf), TR("New version v%s found. Downloading… %d%%"),
                      st.latest_version, (int)st.progress);
        } else {
          tk_snprintf(buf, sizeof(buf), TR("New version v%s found. Downloading…"),
                      st.latest_version);
        }
        set_text_safe(w, buf);
        btn_text = TR("Downloading…");
        enabled = FALSE;
        break;
      case UPDATER_PREPARING:
        set_text_safe(w, TR("Preparing update package…"));
        btn_text = TR("Preparing…");
        enabled = FALSE;
        break;
      case UPDATER_READY:
        tk_snprintf(buf, sizeof(buf), TR("New version v%s is ready. Restart to finish upgrading."),
                    st.latest_version);
        set_text_safe(w, buf);
        btn_text = TR("Restart & upgrade");
        break;
      case UPDATER_APPLYING:
        set_text_safe(w, TR("Restarting and applying update…"));
        btn_text = TR("Applying…");
        enabled = FALSE;
        break;
      case UPDATER_ERROR:
      default:
        tk_snprintf(buf, sizeof(buf), TR("Upgrade failed: %s"),
                    st.message[0] != '\0' ? st.message : TR("Unknown error."));
        set_text_safe(w, buf);
        btn_text = TR("Retry");
        break;
    }
    if (btn != NULL) {
      widget_set_text_utf8(btn, btn_text);
      widget_set_enable(btn, enabled);
      widget_set_sensitive(btn, enabled);
      if (btn->parent != NULL) {
        int32_t bw = dlg_btn_pref_w(btn, SC(124));
        int32_t max_bw = tk_max(SC(120), btn->parent->w / 2);
        if (bw > max_bw) {
          bw = max_bw;
          widget_set_prop_bool(btn, WIDGET_PROP_ELLIPSES, TRUE);
        }
        dlg_pin(btn, btn->parent->w - SC(20) - bw, btn->y, bw, btn->h);
      }
    }
  }
  if (pb != NULL) {
    bool_t show = (st.state == UPDATER_DOWNLOADING) ? TRUE : FALSE;
    widget_set_visible(pb, show);
    if (show) {
      progress_bar_set_value(pb, st.progress >= 0 ? (double)st.progress : 0);
      progress_bar_set_show_text(pb, FALSE);
    }
  }
}

static ret_t about_update_tick(const timer_info_t* timer) {
  (void)timer;
  if (s_about_dlg == NULL) return RET_REMOVE;
  about_update_refresh(s_about_dlg);
  return RET_REPEAT;
}

static ret_t on_about_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_about_dlg = NULL;
  return RET_OK;
}

static ret_t on_update_anyway_ok(void* ctx, event_t* e) {
  widget_t* btn = e == NULL ? NULL : WIDGET(e->target);
  widget_t* dlg = btn == NULL ? NULL : widget_get_window(btn);
  (void)ctx;
  if (dlg != NULL) window_close(dlg);
  if (updater_start_apply()) {
    app_logf("步骤：升级包已就绪，启动升级助手并退出");
    main_loop_quit(main_loop());
  } else if (s_about_dlg != NULL) {
    about_update_refresh(s_about_dlg);
  }
  return RET_OK;
}

static void ask_upgrade_with_others(int32_t others) {
  widget_t* dlg = open_dialog("dlg_confirm");
  widget_t* ok;
  char msg[512];
  if (dlg == NULL) return;
  set_dialog_text(dlg, "lb_title", TR("Other piGui instances are running"));
  tk_snprintf(msg, sizeof(msg),
              TR("%d other piGui instance(s) are using the same install folder. Close them first; "
                 "if you choose Upgrade anyway and they stay open, the upgrade will fail and restart "
                 "the old version."),
              (int)others);
  set_dialog_text(dlg, "lb_msg", msg);
  widget_set_text_utf8(dlg, TR("Other piGui instances are running"));
  ok = widget_lookup(dlg, "btn_ok", TRUE);
  if (ok != NULL) {
    widget_set_text_utf8(ok, TR("Upgrade anyway"));
    widget_on(ok, EVT_CLICK, on_update_anyway_ok, NULL);
  }
  {
    widget_t* cancel = widget_lookup(dlg, "btn_cancel", TRUE);
    if (cancel != NULL) widget_on(cancel, EVT_CLICK, on_close_dialog, NULL);
  }
  dlg_fit(dlg);
}

static ret_t on_btn_upgrade(void* ctx, event_t* e) {
  updater_status_t st;
  (void)ctx;
  (void)e;
  updater_get_status(&st);
  if (st.state == UPDATER_READY) {
    int32_t others = updater_count_other_instances();
    if (others > 0) {
      ask_upgrade_with_others(others);
      return RET_STOP;
    }
    if (updater_start_apply()) {
      app_logf("步骤：升级包已就绪，启动升级助手并退出");
      main_loop_quit(main_loop());
      return RET_OK;
    }
  } else {
    updater_start_check();
  }
  about_update_refresh(s_about_dlg);
  return RET_OK;
}

static ret_t on_btn_about(void* ctx, event_t* e) {
  widget_t* dlg = open_dialog_no_fit("dlg_about");
  (void)ctx;
  (void)e;
  if (dlg != NULL) {
    widget_t* w = widget_lookup(dlg, "lb_info", TRUE);
    sb_t s;
    s_about_dlg = dlg;
    widget_on(dlg, EVT_DESTROY, on_about_dlg_destroy, NULL);
    sb_init(&s);
    sb_appendf(&s, "%s", TR("Contact: WeChat masterlivens  ·  Email masterlivens@gmail.com"));
    sb_appendf(&s, "\n\n%s: %s\n", TR("Sessions folder"), sessions_root_dir());
    sb_appendf(&s, "%s: %s\n", TR("Current project"), a.cwd == NULL ? TR("(none)") : a.cwd);
    sb_appendf(&s, "%s: %s\n", TR("How pi starts"),
               pi_last_error(a.pi) == NULL ? TR("(none)") : pi_last_error(a.pi));
    sb_appendf(&s, "%s: %s\n\n", TR("Log file (send this if it will not open)"), app_log_path());
    sb_appendf(&s, "%s\n%s\n%s\n%s\n%s\n%s\n%s\n%s\n\n", TR("Shortcuts:"),
               TR("  Enter sends (queued while a turn is running)"),
               TR("  Shift+Enter newline  ·  Esc stops"),
               TR("  Ctrl+V pastes attachments (files / screenshots)"),
               TR("  Ctrl+= / Ctrl+- / Ctrl+0 zoom the text"),
               TR("  The folder button (top of the left column) or Ctrl+O picks a project folder"),
               TR("  Left column, top to bottom: folder, rescan sessions, language, about"),
               TR("  Ctrl+N starts a new chat in the current project"),
               TR("  Sidebar: + on a project row = new chat in that folder; click a project name to collapse"));
#ifdef AWTK_WITH_BACKEND_PLUGINS
    {
      /* 渲染后端是运行时挑的，这里读已经加载的那一个（启动日志里同一行） */
      const awtk_backend_t* be = awtk_backend_current();
      if (be != NULL && be->name != NULL && strcmp(be->name, "soft") == 0) {
        sb_appendf(&s, "%s\n\n", TR("Rendering: software backend (awtk_be_soft.dll, CPU raster). Used when there is no GPU driver, on remote desktop or in a VM; the UI is the same (color emoji included). To force GPU: set AWTK_BACKEND=gl3."));
      } else {
        sb_appendf(&s, "%s\n\n", TR("Rendering: GPU backend (awtk_be_gl3.dll, OpenGL). Falls back to awtk_be_soft.dll (CPU) when OpenGL is not good enough. To force software: set PIGUI_SOFT=1."));
      }
    }
#else
    {
      /* 这份 AWTK 把渲染器编在 libawtk 里（只有 GPU 这一条），所以这里报本机探到的 OpenGL。
         能看到界面就说明启动时已经探过一次了，这里再探一次只为拿版本号写进这张表。 */
      int32_t gmaj = 0;
      int32_t gmin = 0;
      char rend[256];
      rend[0] = '\0';
      if (platform_get_gl_info(&gmaj, &gmin, rend, sizeof(rend))) {
        sb_appendf(&s, "%s OpenGL %d.%d (%s)\n\n",
                   TR("Rendering: GPU (compiled into libawtk; this build has no software fallback)."),
                   gmaj, gmin, rend);
      } else {
        sb_appendf(&s, "%s\n\n", TR("Rendering: GPU (compiled into libawtk), but this machine cannot create an OpenGL context."));
      }
    }
#endif
    {
      const fonts_info_t* fi = fonts_info();
      if (fi != NULL) {
        sb_appendf(&s, "%s\n  %s: %s\n  %s: %s%s%s\n  %s: %s\n  %s: %s\n  %s: %s\n  %s: %s\n",
                   TR("Fonts are read from the system font folders at runtime (no fonts are shipped); fallback per code point."),
                   TR("UI font"), fi->ui_file[0] != '\0' ? fi->ui_file : TR("(built-in default)"),
                   TR("Mono font"),
                   fi->mono_file[0] != '\0' ? fi->mono_file : TR("(built-in default)"),
                   fi->mono_cjk_file[0] != '\0' ? " + " : "",
                   fi->mono_cjk_file[0] != '\0' ? fi->mono_cjk_file : "",
                   TR("Bold font"),
                   fi->bold_file[0] != '\0' ? fi->bold_file : TR("(no Bold face on this system; titles are not bolded)"),
                   TR("Symbols font"), fi->sym_file[0] != '\0' ? fi->sym_file : "-",
                   TR("Mono emoji font"), fi->emoji_file[0] != '\0' ? fi->emoji_file : "-",
                   TR("Color emoji font"), ce_ready() ? ce_file() : TR("(none)"));
      }
    }
    sb_appendf(&s, "\n%s\n\n%s\n%s\n",
               TR("Keep scrolling with the mouse wheel to see the rest."),
               TR("Color emoji: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)"),
               TR("Built-in fallback fonts: AWTK default.ttf / default_full.ttf"));
    if (w != NULL) {
      widget_set_text_utf8(w, sb_str(&s));
      /* mledit 设完文本会把光标到末尾、画面滚到最后一屏；关于页应该从头看起 */
      mledit_scroll_to_offset(w, 0);
    }
    sb_free(&s);
    {
      widget_t* sub = widget_lookup(dlg, "lb_about_sub", TRUE);
      if (sub != NULL) {
        char sbuf[256];
        tk_snprintf(sbuf, sizeof(sbuf), TR("piGui %s · Language: %s"), PIGUI_VERSION,
                    i18n_current_label());
        widget_set_text_utf8(sub, sbuf);
      }
    }
    widget_on(widget_lookup(dlg, "btn_ok", TRUE), EVT_CLICK, on_close_dialog, NULL);
    widget_on(widget_lookup(dlg, "btn_upgrade", TRUE), EVT_CLICK, on_btn_upgrade, NULL);
    about_update_refresh(dlg);
    widget_add_timer(dlg, about_update_tick, 150);
  }
  return RET_OK;
}


/* ==================== Group Chat 简易 UI（Group MVP-0） ==================== */
#define GROUP_UI_MAX 64
typedef struct _group_ui_item_t {
  char groupId[80];
  char name[160];
  char state[32];
  int32_t lastGseq;
  char members[1024];
} group_ui_item_t;

static widget_t* s_group_dlg = NULL;
static group_ui_item_t s_group_items[GROUP_UI_MAX];
static int32_t s_group_n = 0;
static char s_group_sel[80] = "";
static int32_t s_group_sel_last_gseq = -1;

static void group_ui_nonce_file(const char* prefix, int32_t port, char* out, size_t cap) {
  char* base;
  char* p;
  char* t;
  out[0] = '\0';
  base = app_state_dir();
  p = (base == NULL) ? NULL : xstrdupf("%s/%s-%d", base, prefix, (int)port);
  TKMEM_FREE(base);
  t = (p == NULL) ? NULL : read_file_all(p, NULL);
  TKMEM_FREE(p);
  if (t != NULL) {
    size_t n = strlen(t);
    while (n > 0 && (t[n - 1] == '\n' || t[n - 1] == '\r' || t[n - 1] == ' ')) t[--n] = '\0';
    if (n > 0 && n < cap) tk_strncpy(out, t, cap - 1);
    TKMEM_FREE(t);
  }
}

/* 调本地群组 action；自动尝试桌面 nonce 与 agent 文件 nonce。成功拿到响应行返回 TRUE。 */
static bool_t group_ui_action(const char* action, cJSON* extra, char** out_line, char** out_err) {
  int32_t port;
  const char* token;
  char cand2[80];
  const char* cands[2];
  int32_t ncand = 0;
  int32_t i;
  if (out_line != NULL) *out_line = NULL;
  if (out_err != NULL) *out_err = NULL;
  local_service_load();
  port = atoi(s_local_port);
  if (port <= 0) port = REMOTE_DEFAULT_PORT;
  token = s_local_token;
  ensure_local_ui_nonce();
  cands[ncand++] = s_local_ui_nonce;
  group_ui_nonce_file("agent-ui-nonce", port, cand2, sizeof(cand2));
  if (cand2[0] != '\0' && !tk_str_eq(cand2, s_local_ui_nonce)) cands[ncand++] = cand2;
  for (i = 0; i < ncand; i++) {
    char* line = NULL;
    char* err = NULL;
    bool_t ok;
    bool_t forbidden = FALSE;
    cJSON* root = NULL;
    if (extra == NULL) return FALSE;
    cJSON_DeleteItemFromObjectCaseSensitive(extra, "authToken");
    cJSON_AddStringToObject(extra, "authToken", cands[i] == NULL ? "" : cands[i]);
    ok = remote_local_action(port, token, action, extra, &line, &err);
    if (!ok) {
      if (out_err != NULL) {
        *out_err = err;
      } else {
        TKMEM_FREE(err);
      }
      TKMEM_FREE(line);
      return FALSE;
    }
    root = (line == NULL) ? NULL : cJSON_Parse(line);
    if (root != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
      cJSON* codev = cJSON_GetObjectItemCaseSensitive(root, "code");
      if (!cJSON_IsTrue(okv) && cJSON_IsString(codev) && codev->valuestring != NULL &&
          tk_str_eq(codev->valuestring, "ERR_FORBIDDEN")) {
        forbidden = TRUE;
      }
      cJSON_Delete(root);
    }
    if (forbidden && i + 1 < ncand) {
      TKMEM_FREE(line);
      TKMEM_FREE(err);
      continue;
    }
    if (out_line != NULL) *out_line = line;
    else TKMEM_FREE(line);
    if (out_err != NULL) *out_err = err;
    else TKMEM_FREE(err);
    return TRUE;
  }
  return FALSE;
}

static void group_ui_status(widget_t* dlg, const char* text) {
  widget_t* w = (dlg == NULL) ? NULL : widget_lookup(dlg, "lb_group_status", TRUE);
  if (w != NULL) set_text_safe(w, text == NULL ? "" : text);
}

static void group_ui_err_from_root(cJSON* root, char* out, size_t cap) {
  const char* code = NULL;
  const char* error = NULL;
  if (out == NULL || cap == 0) return;
  out[0] = '\0';
  if (root == NULL) return;
  {
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (cJSON_IsString(v) && v->valuestring != NULL) code = v->valuestring;
    v = cJSON_GetObjectItemCaseSensitive(root, "error");
    if (cJSON_IsString(v) && v->valuestring != NULL) error = v->valuestring;
  }
  if (code != NULL && error != NULL) tk_snprintf(out, cap, "%s: %s", code, error);
  else if (error != NULL) tk_snprintf(out, cap, "%s", error);
  else if (code != NULL) tk_snprintf(out, cap, "%s", code);
  else tk_snprintf(out, cap, "request failed");
}

static group_ui_item_t* group_ui_find_item(const char* groupId) {
  int32_t i;
  if (groupId == NULL || groupId[0] == '\0') return NULL;
  for (i = 0; i < s_group_n; i++) {
    if (tk_str_eq(s_group_items[i].groupId, groupId)) return &s_group_items[i];
  }
  return NULL;
}

/* 前向声明（回调里互调） */
static void group_ui_refresh(widget_t* dlg, bool_t force);

static ret_t on_group_pick2(void* ctx, event_t* e) {
  widget_t* btn = (e == NULL) ? NULL : WIDGET(e->target);
  const char* gid = (btn == NULL) ? NULL : widget_get_prop_str(btn, "gid", NULL);
  (void)ctx;
  if (gid != NULL && gid[0] != '\0') {
    tk_strncpy(s_group_sel, gid, sizeof(s_group_sel) - 1);
    s_group_sel_last_gseq = -1;
    if (s_group_dlg != NULL) group_ui_refresh(s_group_dlg, TRUE);
  }
  return RET_STOP;
}

static void group_ui_rebuild_list(widget_t* dlg) {
  widget_t* sv = (dlg == NULL) ? NULL : widget_lookup(dlg, "grp_list", TRUE);
  int32_t i, y = 0;
  int32_t row_h = SC(38);
  int32_t gap = SC(4);
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  scroll_view_set_offset(sv, 0, 0);
  for (i = 0; i < s_group_n; i++) {
    char label[300];
    widget_t* btn;
    bool_t sel = tk_str_eq(s_group_items[i].groupId, s_group_sel);
    tk_snprintf(label, sizeof(label), "%s%s  [%s]", sel ? "> " : "  ", s_group_items[i].name,
                s_group_items[i].state);
    btn = button_create(sv, 0, y, sv->w, row_h);
    if (btn == NULL) continue;
    widget_set_name(btn, "btn_group_row");
    widget_use_style(btn, sel ? "send" : "default");
    widget_set_text_utf8(btn, label);
    widget_set_prop_str(btn, "gid", s_group_items[i].groupId);
    widget_on(btn, EVT_CLICK, on_group_pick2, NULL);
    y += row_h + gap;
  }
  if (s_group_n == 0) {
    label_create(sv, SC(8), SC(8), sv->w - SC(16), SC(24));
  }
  scroll_view_set_virtual_h(sv, y > sv->h ? y : sv->h);
  style_scale_apply_tree(sv);
  widget_invalidate_force(sv, NULL);
}

static void group_ui_load_history(widget_t* dlg, group_ui_item_t* item) {
  widget_t* msgs = (dlg == NULL) ? NULL : widget_lookup(dlg, "grp_msgs", TRUE);
  widget_t* sel_lb = (dlg == NULL) ? NULL : widget_lookup(dlg, "lb_group_sel", TRUE);
  widget_t* mem_lb = (dlg == NULL) ? NULL : widget_lookup(dlg, "lb_group_members", TRUE);
  cJSON* extra;
  char* line = NULL;
  char* err = NULL;
  if (dlg == NULL || item == NULL) {
    if (msgs != NULL) set_text_safe(msgs, "");
    if (sel_lb != NULL) set_text_safe(sel_lb, TR("No group selected"));
    if (mem_lb != NULL) set_text_safe(mem_lb, "");
    return;
  }
  {
    char hbuf[300];
    tk_snprintf(hbuf, sizeof(hbuf), "%s  [%s]  #%d", item->name, item->state, (int)item->lastGseq);
    if (sel_lb != NULL) set_text_safe(sel_lb, hbuf);
    if (mem_lb != NULL) set_text_safe(mem_lb, item->members);
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) return;
  cJSON_AddStringToObject(extra, "groupId", item->groupId);
  cJSON_AddNumberToObject(extra, "afterGseq", 0);
  cJSON_AddNumberToObject(extra, "limit", 300);
  if (!group_ui_action("group_history", extra, &line, &err)) {
    char sbuf[512];
    tk_snprintf(sbuf, sizeof(sbuf), "%s: %s", TR("Group request failed"), err == NULL ? "?" : err);
    group_ui_status(dlg, sbuf);
    cJSON_Delete(extra);
    TKMEM_FREE(err);
    TKMEM_FREE(line);
    return;
  }
  if (line != NULL) {
    cJSON* root = cJSON_Parse(line);
    if (root != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
      if (cJSON_IsTrue(okv)) {
        cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "messages");
        sb_t sb;
        cJSON* m = NULL;
        sb_init(&sb);
        if (cJSON_IsArray(arr)) {
          cJSON_ArrayForEach(m, arr) {
            cJSON* gv = cJSON_GetObjectItemCaseSensitive(m, "gseq");
            cJSON* sv = cJSON_GetObjectItemCaseSensitive(m, "sender");
            cJSON* tv = cJSON_GetObjectItemCaseSensitive(m, "text");
            const char* who = "human";
            char whobuf[160];
            whobuf[0] = '\0';
            if (sv != NULL) {
              cJSON* st = cJSON_GetObjectItemCaseSensitive(sv, "type");
              cJSON* sh = cJSON_GetObjectItemCaseSensitive(sv, "handle");
              if (cJSON_IsString(st) && tk_str_eq(st->valuestring, "member")) {
                tk_snprintf(whobuf, sizeof(whobuf), "@%s",
                            (cJSON_IsString(sh) && sh->valuestring) ? sh->valuestring : "member");
                who = whobuf;
              }
            }
            sb_appendf(&sb, "#%d %s: %s\n", (int)(cJSON_IsNumber(gv) ? gv->valuedouble : 0), who,
                       (cJSON_IsString(tv) && tv->valuestring) ? tv->valuestring : "");
            if (sb.len > 120000) {
              sb_append(&sb, "\n... (truncated)\n");
              break;
            }
          }
        }
        if (msgs != NULL) {
          set_text_safe(msgs, sb_str(&sb));
          mledit_scroll_to_offset(msgs, 100000000);
        }
        sb_free(&sb);
      } else {
        char ebuf[256];
        group_ui_err_from_root(root, ebuf, sizeof(ebuf));
        group_ui_status(dlg, ebuf);
      }
      cJSON_Delete(root);
    }
  }
  cJSON_Delete(extra);
  TKMEM_FREE(err);
  TKMEM_FREE(line);
}

static void group_ui_refresh(widget_t* dlg, bool_t force) {
  cJSON* extra;
  char* line = NULL;
  char* err = NULL;
  if (dlg == NULL) return;
  extra = cJSON_CreateObject();
  if (extra == NULL) return;
  if (!group_ui_action("group_list", extra, &line, &err)) {
    char sbuf[768];
    const char* em = err == NULL ? "?" : err;
    if (strstr(em, "WebSocket") != NULL || strstr(em, "升级") != NULL) {
      tk_snprintf(sbuf, sizeof(sbuf),
                  "%s: %s\n%s", TR("Local service not reachable"), em,
                  TR("Start the local service in Remote hosts; if the port is used by another program, change the port."));
    } else {
      tk_snprintf(sbuf, sizeof(sbuf), "%s: %s", TR("Local service not reachable"), em);
    }
    group_ui_status(dlg, sbuf);
    cJSON_Delete(extra);
    TKMEM_FREE(err);
    TKMEM_FREE(line);
    return;
  }
  if (line != NULL) {
    cJSON* root = cJSON_Parse(line);
    if (root != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
      if (cJSON_IsTrue(okv)) {
        cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "groups");
        cJSON* g = NULL;
        bool_t selected_still = FALSE;
        s_group_n = 0;
        if (cJSON_IsArray(arr)) {
          cJSON_ArrayForEach(g, arr) {
            cJSON* idv;
            cJSON* namev;
            cJSON* statev;
            cJSON* lgv;
            group_ui_item_t* it;
            if (s_group_n >= GROUP_UI_MAX) break;
            idv = cJSON_GetObjectItemCaseSensitive(g, "groupId");
            if (!cJSON_IsString(idv) || idv->valuestring == NULL) continue;
            it = &s_group_items[s_group_n++];
            memset(it, 0, sizeof(*it));
            tk_strncpy(it->groupId, idv->valuestring, sizeof(it->groupId) - 1);
            namev = cJSON_GetObjectItemCaseSensitive(g, "name");
            statev = cJSON_GetObjectItemCaseSensitive(g, "state");
            lgv = cJSON_GetObjectItemCaseSensitive(g, "lastGseq");
            tk_strncpy(it->name, (cJSON_IsString(namev) && namev->valuestring) ? namev->valuestring : it->groupId, sizeof(it->name) - 1);
            tk_strncpy(it->state, (cJSON_IsString(statev) && statev->valuestring) ? statev->valuestring : "?", sizeof(it->state) - 1);
            it->lastGseq = cJSON_IsNumber(lgv) ? (int32_t)lgv->valuedouble : 0;
            {
              cJSON* members = cJSON_GetObjectItemCaseSensitive(g, "members");
              sb_t msb;
              cJSON* m = NULL;
              sb_init(&msb);
              if (cJSON_IsArray(members)) {
                cJSON_ArrayForEach(m, members) {
                  cJSON* hv = cJSON_GetObjectItemCaseSensitive(m, "handle");
                  cJSON* rv = cJSON_GetObjectItemCaseSensitive(m, "role");
                  cJSON* mv = cJSON_GetObjectItemCaseSensitive(m, "mode");
                  cJSON* av = cJSON_GetObjectItemCaseSensitive(m, "agentKind");
                  const char* h = (cJSON_IsString(hv) && hv->valuestring) ? hv->valuestring : "?";
                  if (msb.len > 0) sb_append(&msb, "  ");
                  sb_appendf(&msb, "@%s(%s/%s/%s)", h,
                             (cJSON_IsString(rv) && rv->valuestring) ? rv->valuestring : "?",
                             (cJSON_IsString(mv) && mv->valuestring) ? mv->valuestring : "?",
                             (cJSON_IsString(av) && av->valuestring) ? av->valuestring : "?");
                  if (msb.len > 900) break;
                }
              }
              tk_strncpy(it->members, sb_str(&msb), sizeof(it->members) - 1);
              sb_free(&msb);
            }
            if (tk_str_eq(it->groupId, s_group_sel)) selected_still = TRUE;
          }
        }
        if (!selected_still) {
          if (s_group_n > 0) tk_strncpy(s_group_sel, s_group_items[0].groupId, sizeof(s_group_sel) - 1);
          else s_group_sel[0] = '\0';
          s_group_sel_last_gseq = -1;
          force = TRUE;
        }
        group_ui_rebuild_list(dlg);
        {
          group_ui_item_t* sel = group_ui_find_item(s_group_sel);
          if (sel == NULL) {
            group_ui_load_history(dlg, NULL);
          } else if (force || sel->lastGseq != s_group_sel_last_gseq) {
            s_group_sel_last_gseq = sel->lastGseq;
            group_ui_load_history(dlg, sel);
          }
        }
      } else {
        char ebuf[256];
        group_ui_err_from_root(root, ebuf, sizeof(ebuf));
        group_ui_status(dlg, ebuf);
      }
      cJSON_Delete(root);
    }
  }
  cJSON_Delete(extra);
  TKMEM_FREE(err);
  TKMEM_FREE(line);
}

static ret_t on_group_tick(const timer_info_t* info) {
  (void)info;
  if (s_group_dlg != NULL) group_ui_refresh(s_group_dlg, FALSE);
  return RET_REPEAT;
}

static ret_t on_group_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_group_dlg = NULL;
  return RET_OK;
}

static ret_t on_group_create_click(void* ctx, event_t* e) {
  widget_t* dlg = s_group_dlg;
  char* name;
  cJSON* extra;
  char* line = NULL;
  char* err = NULL;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  name = remote_dlg_field(dlg, "ed_group_new");
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    TKMEM_FREE(name);
    return RET_OK;
  }
  {
    char* state_dir = app_state_dir();
    const char* cwd = (a.cwd != NULL && a.cwd[0] != '\0') ? a.cwd : (state_dir != NULL ? state_dir : ".");
    cJSON_AddStringToObject(extra, "name", (name != NULL && name[0] != '\0') ? name : "group");
    cJSON_AddStringToObject(extra, "cwd", cwd);
    TKMEM_FREE(state_dir);
  }
  if (!group_ui_action("group_create", extra, &line, &err)) {
    char sbuf[512];
    tk_snprintf(sbuf, sizeof(sbuf), "%s: %s", TR("Create group failed"), err == NULL ? "?" : err);
    group_ui_status(dlg, sbuf);
  } else if (line != NULL) {
    cJSON* root = cJSON_Parse(line);
    if (root != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
      if (cJSON_IsTrue(okv)) {
        cJSON* g = cJSON_GetObjectItemCaseSensitive(root, "group");
        cJSON* idv = (g == NULL) ? NULL : cJSON_GetObjectItemCaseSensitive(g, "groupId");
        if (cJSON_IsString(idv) && idv->valuestring != NULL) {
          tk_strncpy(s_group_sel, idv->valuestring, sizeof(s_group_sel) - 1);
          s_group_sel_last_gseq = -1;
        }
        group_ui_status(dlg, TR("Group created"));
        remote_edit_set(dlg, "ed_group_new", "");
      } else {
        char ebuf[256];
        group_ui_err_from_root(root, ebuf, sizeof(ebuf));
        group_ui_status(dlg, ebuf);
      }
      cJSON_Delete(root);
    }
  }
  cJSON_Delete(extra);
  TKMEM_FREE(err);
  TKMEM_FREE(line);
  TKMEM_FREE(name);
  group_ui_refresh(dlg, TRUE);
  return RET_OK;
}

static void group_ui_add_member_common(const char* role) {
  widget_t* dlg = s_group_dlg;
  char* handle;
  char* agent;
  cJSON* extra;
  cJSON* member;
  char* line = NULL;
  char* err = NULL;
  if (dlg == NULL) return;
  if (s_group_sel[0] == '\0') {
    group_ui_status(dlg, TR("Select a group first"));
    return;
  }
  handle = remote_dlg_field(dlg, "ed_member_handle");
  agent = remote_dlg_field(dlg, "ed_member_agent");
  if (handle == NULL || handle[0] == '\0') {
    group_ui_status(dlg, TR("Enter member handle"));
    TKMEM_FREE(handle);
    TKMEM_FREE(agent);
    return;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    TKMEM_FREE(handle);
    TKMEM_FREE(agent);
    return;
  }
  cJSON_AddStringToObject(extra, "groupId", s_group_sel);
  member = cJSON_CreateObject();
  cJSON_AddStringToObject(member, "handle", handle);
  cJSON_AddStringToObject(member, "role", role);
  cJSON_AddStringToObject(member, "agentKind",
                          (agent != NULL && agent[0] != '\0') ? agent : "pi");
  cJSON_AddItemToObject(extra, "member", member);
  if (!group_ui_action("group_add_member", extra, &line, &err)) {
    char sbuf[512];
    tk_snprintf(sbuf, sizeof(sbuf), "%s: %s", TR("Add member failed"), err == NULL ? "?" : err);
    group_ui_status(dlg, sbuf);
  } else if (line != NULL) {
    cJSON* root = cJSON_Parse(line);
    if (root != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
      if (cJSON_IsTrue(okv)) {
        group_ui_status(dlg, TR("Member added"));
        remote_edit_set(dlg, "ed_member_handle", "");
      } else {
        char ebuf[256];
        group_ui_err_from_root(root, ebuf, sizeof(ebuf));
        group_ui_status(dlg, ebuf);
      }
      cJSON_Delete(root);
    }
  }
  cJSON_Delete(extra);
  TKMEM_FREE(err);
  TKMEM_FREE(line);
  TKMEM_FREE(handle);
  TKMEM_FREE(agent);
  group_ui_refresh(dlg, TRUE);
}

static ret_t on_group_add_rev_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  group_ui_add_member_common("reviewer");
  return RET_OK;
}
static ret_t on_group_add_writer_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  group_ui_add_member_common("writer");
  return RET_OK;
}

static ret_t on_group_send_click(void* ctx, event_t* e) {
  widget_t* dlg = s_group_dlg;
  char* text;
  cJSON* extra;
  char* line = NULL;
  char* err = NULL;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  if (s_group_sel[0] == '\0') {
    group_ui_status(dlg, TR("Select a group first"));
    return RET_OK;
  }
  text = remote_dlg_field(dlg, "ed_group_msg");
  if (text == NULL || text[0] == '\0') {
    TKMEM_FREE(text);
    return RET_OK;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) {
    TKMEM_FREE(text);
    return RET_OK;
  }
  cJSON_AddStringToObject(extra, "groupId", s_group_sel);
  cJSON_AddStringToObject(extra, "text", text);
  if (!group_ui_action("group_post", extra, &line, &err)) {
    char sbuf[512];
    tk_snprintf(sbuf, sizeof(sbuf), "%s: %s", TR("Send failed"), err == NULL ? "?" : err);
    group_ui_status(dlg, sbuf);
  } else if (line != NULL) {
    cJSON* root = cJSON_Parse(line);
    if (root != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
      if (cJSON_IsTrue(okv)) {
        cJSON* gv = cJSON_GetObjectItemCaseSensitive(root, "gseq");
        char sbuf[128];
        tk_snprintf(sbuf, sizeof(sbuf), "%s #%d", TR("Sent"), (int)(cJSON_IsNumber(gv) ? gv->valuedouble : 0));
        group_ui_status(dlg, sbuf);
        remote_edit_set(dlg, "ed_group_msg", "");
        s_group_sel_last_gseq = -1;
      } else {
        char ebuf[256];
        group_ui_err_from_root(root, ebuf, sizeof(ebuf));
        group_ui_status(dlg, ebuf);
      }
      cJSON_Delete(root);
    }
  }
  cJSON_Delete(extra);
  TKMEM_FREE(err);
  TKMEM_FREE(line);
  TKMEM_FREE(text);
  group_ui_refresh(dlg, TRUE);
  return RET_OK;
}

static void group_ui_control(const char* op) {
  widget_t* dlg = s_group_dlg;
  cJSON* extra;
  char* line = NULL;
  char* err = NULL;
  if (dlg == NULL) return;
  if (s_group_sel[0] == '\0') {
    group_ui_status(dlg, TR("Select a group first"));
    return;
  }
  extra = cJSON_CreateObject();
  if (extra == NULL) return;
  cJSON_AddStringToObject(extra, "groupId", s_group_sel);
  cJSON_AddStringToObject(extra, "op", op);
  if (!group_ui_action("group_control", extra, &line, &err)) {
    char sbuf[512];
    tk_snprintf(sbuf, sizeof(sbuf), "%s: %s", TR("Control failed"), err == NULL ? "?" : err);
    group_ui_status(dlg, sbuf);
  } else if (line != NULL) {
    cJSON* root = cJSON_Parse(line);
    if (root != NULL) {
      cJSON* okv = cJSON_GetObjectItemCaseSensitive(root, "ok");
      if (cJSON_IsTrue(okv)) {
        char sbuf[128];
        tk_snprintf(sbuf, sizeof(sbuf), "%s: %s", op, TR("OK"));
        group_ui_status(dlg, sbuf);
      } else {
        char ebuf[256];
        group_ui_err_from_root(root, ebuf, sizeof(ebuf));
        group_ui_status(dlg, ebuf);
      }
      cJSON_Delete(root);
    }
  }
  cJSON_Delete(extra);
  TKMEM_FREE(err);
  TKMEM_FREE(line);
  group_ui_refresh(dlg, TRUE);
}

static ret_t on_group_pause_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  group_ui_control("pause");
  return RET_OK;
}
static ret_t on_group_resume_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  group_ui_control("resume");
  return RET_OK;
}
static ret_t on_group_refresh_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_group_sel_last_gseq = -1;
  if (s_group_dlg != NULL) group_ui_refresh(s_group_dlg, TRUE);
  return RET_OK;
}
static ret_t on_group_close_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_group_dlg != NULL) window_close(s_group_dlg);
  return RET_OK;
}

static ret_t on_group_open(void* ctx, event_t* e) {
  widget_t* dlg;
  (void)ctx;
  (void)e;
  if (s_group_dlg != NULL) return RET_OK;
  local_service_load();
  ensure_local_ui_nonce();
  dlg = open_dialog_no_fit("dlg_group");
  if (dlg == NULL) return RET_OK;
  s_group_dlg = dlg;
  s_group_sel_last_gseq = -1;
  widget_on(dlg, EVT_DESTROY, on_group_dlg_destroy, NULL);
  {
    widget_t* b = widget_lookup(dlg, "btn_group_create", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_create_click, NULL);
    b = widget_lookup(dlg, "btn_group_add_rev", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_add_rev_click, NULL);
    b = widget_lookup(dlg, "btn_group_add_writer", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_add_writer_click, NULL);
    b = widget_lookup(dlg, "btn_group_send", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_send_click, NULL);
    b = widget_lookup(dlg, "btn_group_refresh", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_refresh_click, NULL);
    b = widget_lookup(dlg, "btn_group_pause", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_pause_click, NULL);
    b = widget_lookup(dlg, "btn_group_resume", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_resume_click, NULL);
    b = widget_lookup(dlg, "btn_group_close", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_close_click, NULL);
  }
  group_ui_refresh(dlg, TRUE);
  widget_add_timer(dlg, on_group_tick, 1200);
  return RET_OK;
}
