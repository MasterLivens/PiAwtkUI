/* 输入区、@文件补全、附件芯片条与排队撤回 */
/* ------------------------------------------------------------ 输入区 */

static void get_input_text(sb_t* out) {
  static char buf[INPUT_BUF];
  if (a.input == NULL) return;
  widget_get_text_utf8(a.input, buf, sizeof(buf));
  sb_set(out, buf);
}

static void clear_input(void) {
  if (a.input != NULL) widget_set_text_utf8(a.input, "");
}

/* ------------------------------------------------------------ 输入框 @文件补全 */

#define MENTION_SHOW_MAX 60
#define MENTION_VISIBLE_ROWS 7

typedef struct _mention_job_t {
  char* cwd;
  char* host_id;
  remote_host_t host_cfg;
  bool_t has_host_cfg;
  mention_index_t idx;
  tk_mutex_t* mu;
  tk_thread_t* th;
  volatile int32_t cancel;
  bool_t done;
} mention_job_t;

static widget_t* s_wMention = NULL;
static widget_t* s_mention_sv = NULL;
static widget_t* s_mention_rows[MENTION_SHOW_MAX];
static int32_t s_mention_rows_n = 0;
static mention_token_t s_mention_tok;
static bool_t s_mention_active = FALSE;
static bool_t s_mention_suppress = FALSE;
static bool_t s_mention_updating = FALSE;
static int32_t s_mention_sel = 0;
static mention_suggestion_t s_mention_sugs[MENTION_SHOW_MAX];
static int32_t s_mention_sugs_n = 0;
static char s_mention_last_query[MENTION_QUERY_MAX] = "";
static mention_index_t s_mention_cache;
static char* s_mention_cache_cwd = NULL;
static char* s_mention_cache_host = NULL;
static bool_t s_mention_cache_ready = FALSE;
static mention_job_t* s_mention_job = NULL;

static void mention_sync(void);
static void mention_accept(void);

static void* mention_scan_thread(void* ctx) {
  mention_job_t* j = (mention_job_t*)ctx;
  if (j->host_id != NULL && j->host_id[0] != '\0') {
    if (j->has_host_cfg && !j->cancel) {
      remote_file_item_t* items = NULL;
      int32_t n = 0;
      bool_t trunc = FALSE;
      char* err = NULL;
      if (remote_list_files(&j->host_cfg, j->cwd, MENTION_SCAN_MAX, &items, &n, &trunc, &err)) {
        int32_t i;
        for (i = 0; i < n && !j->cancel; i++) {
          mention_index_push(&j->idx, items[i].path, items[i].is_dir, MENTION_SCAN_MAX);
        }
        j->idx.truncated = trunc;
        remote_files_free(items, n);
      } else {
        log_debug("piGui: 远端 @ 扫描失败 host=%s cwd=%s err=%s\n", j->host_id,
                  j->cwd == NULL ? "" : j->cwd, err == NULL ? "?" : err);
      }
      TKMEM_FREE(err);
    }
  } else {
    mention_scan(&j->idx, j->cwd, MENTION_SCAN_MAX, &j->cancel);
  }
  tk_mutex_lock(j->mu);
  j->done = TRUE;
  tk_mutex_unlock(j->mu);
  return NULL;
}

static void mention_job_free(mention_job_t* j, bool_t cancel) {
  if (j == NULL) return;
  if (j->th != NULL) {
    if (cancel) j->cancel = 1;
    tk_thread_join(j->th);
    tk_thread_destroy(j->th);
    j->th = NULL;
  }
  mention_index_free(&j->idx);
  TKMEM_FREE(j->cwd);
  TKMEM_FREE(j->host_id);
  TKMEM_FREE(j->host_cfg.name);
  TKMEM_FREE(j->host_cfg.host);
  TKMEM_FREE(j->host_cfg.token);
  if (j->mu != NULL) tk_mutex_destroy(j->mu);
  TKMEM_FREE(j);
}

static void mention_scan_cancel(void) {
  if (s_mention_job != NULL) {
    mention_job_t* j = s_mention_job;
    s_mention_job = NULL;
    mention_job_free(j, TRUE);
  }
}

static void mention_start_scan(const char* cwd, const char* host_id) {
  mention_job_t* j;
  if (cwd == NULL || cwd[0] == '\0') return;
  mention_scan_cancel();
  j = TKMEM_ZALLOC(mention_job_t);
  if (j == NULL) return;
  mention_index_init(&j->idx);
  j->cwd = xstrdup(cwd);
  j->host_id = (host_id != NULL && host_id[0] != '\0') ? xstrdup(host_id) : NULL;
  if (j->host_id != NULL) {
    const remote_host_t* h = remote_host_find(j->host_id);
    if (h != NULL) {
      j->host_cfg.name = h->name != NULL ? xstrdup(h->name) : NULL;
      j->host_cfg.host = h->host != NULL ? xstrdup(h->host) : NULL;
      j->host_cfg.port = h->port;
      j->host_cfg.token = h->token != NULL ? xstrdup(h->token) : NULL;
      j->has_host_cfg = TRUE;
    }
  }
  j->mu = tk_mutex_create();
  if (j->cwd == NULL || j->mu == NULL) {
    mention_job_free(j, FALSE);
    return;
  }
  j->th = tk_thread_create(mention_scan_thread, j);
  if (j->th == NULL || tk_thread_start(j->th) != RET_OK) {
    mention_job_free(j, FALSE);
    return;
  }
  s_mention_job = j;
}

static void mention_ensure_cache(void) {
  const char* cwd = a.cwd;
  const char* host = a.session_host;
  if (cwd == NULL || cwd[0] == '\0') return;
  if (s_mention_cache_ready && s_mention_cache_cwd != NULL &&
      path_same(cwd, s_mention_cache_cwd) && host_same_id(host, s_mention_cache_host))
    return;
  if (s_mention_job != NULL && s_mention_job->cwd != NULL &&
      path_same(cwd, s_mention_job->cwd) && host_same_id(host, s_mention_job->host_id))
    return;
  mention_index_free(&s_mention_cache);
  TKMEM_FREE(s_mention_cache_cwd);
  s_mention_cache_cwd = NULL;
  TKMEM_FREE(s_mention_cache_host);
  s_mention_cache_host = NULL;
  s_mention_cache_ready = FALSE;
  mention_start_scan(cwd, host);
}

static void mention_poll_scan(void) {
  bool_t done = FALSE;
  mention_job_t* j;
  if (s_mention_job == NULL) return;
  j = s_mention_job;
  tk_mutex_lock(j->mu);
  done = j->done;
  tk_mutex_unlock(j->mu);
  if (!done) return;
  s_mention_job = NULL;
  if (j->th != NULL) {
    tk_thread_join(j->th);
    tk_thread_destroy(j->th);
    j->th = NULL;
  }
  if (!j->cancel && a.cwd != NULL && j->cwd != NULL && path_same(a.cwd, j->cwd) &&
      host_same_id(a.session_host, j->host_id)) {
    mention_index_free(&s_mention_cache);
    s_mention_cache = j->idx;
    mention_index_init(&j->idx);
    TKMEM_FREE(s_mention_cache_cwd);
    s_mention_cache_cwd = xstrdup(j->cwd);
    TKMEM_FREE(s_mention_cache_host);
    s_mention_cache_host = j->host_id != NULL ? xstrdup(j->host_id) : NULL;
    s_mention_cache_ready = TRUE;
    if (s_mention_active) mention_sync();
  }
  mention_job_free(j, FALSE);
}

static void widget_origin_in_win(widget_t* w, widget_t* root, int32_t* ox, int32_t* oy) {
  int32_t x = 0, y = 0;
  widget_t* p = w;
  while (p != NULL && p != root) {
    x += p->x;
    y += p->y;
    p = p->parent;
  }
  if (ox != NULL) *ox = x;
  if (oy != NULL) *oy = y;
}

static void mention_popup_ensure(void) {
  if (s_wMention != NULL || a.win == NULL) return;
  s_wMention = view_create(a.win, 0, 0, SC(420), SC(210));
  if (s_wMention == NULL) return;
  widget_set_name(s_wMention, "mention_popup");
  widget_use_style(s_wMention, "mention_menu");
  widget_set_prop_bool(s_wMention, WIDGET_PROP_FOCUSABLE, FALSE);
  s_mention_sv = scroll_view_create(s_wMention, SC(4), SC(4), SC(412), SC(202));
  if (s_mention_sv != NULL) {
    widget_set_name(s_mention_sv, "mention_list");
    widget_on(s_mention_sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, s_mention_sv);
  }
  widget_set_visible(s_wMention, FALSE);
  widget_set_sensitive(s_wMention, FALSE);
  style_scale_apply_tree(s_wMention);
}

static void mention_popup_hide(void) {
  if (s_wMention != NULL) {
    widget_set_visible(s_wMention, FALSE);
    widget_set_sensitive(s_wMention, FALSE);
  }
  s_mention_sugs_n = 0;
  s_mention_rows_n = 0;
}

static void mention_relayout(void) {
  int32_t ix = 0, iy = 0;
  int32_t pw, ph, x, y, row_h, rows;
  if (s_wMention == NULL || a.win == NULL || a.input == NULL || !s_wMention->visible) return;
  widget_origin_in_win(a.input, a.win, &ix, &iy);
  row_h = SC(28);
  rows = s_mention_sugs_n > MENTION_VISIBLE_ROWS ? MENTION_VISIBLE_ROWS : s_mention_sugs_n;
  if (rows < 1) rows = 1;
  pw = a.input->w + SC(24);
  if (pw < SC(260)) pw = SC(260);
  if (pw > SC(560)) pw = SC(560);
  if (pw > a.win->w - SC(16)) pw = a.win->w - SC(16);
  ph = rows * row_h + SC(8);
  x = ix - SC(12);
  if (x < SC(8)) x = SC(8);
  if (x + pw > a.win->w - SC(8)) x = a.win->w - pw - SC(8);
  y = iy - ph - SC(6);
  if (y < SC(8)) y = iy + a.input->h + SC(6);
  if (y + ph > a.win->h - SC(8)) y = a.win->h - ph - SC(8);
  if (y < SC(8)) y = SC(8);
  widget_move_resize(s_wMention, x, y, pw, ph);
  if (s_mention_sv != NULL) widget_move_resize(s_mention_sv, SC(4), SC(4), pw - SC(8), ph - SC(8));
}

static void mention_repaint_selection(void) {
  int32_t i;
  int32_t row_h = SC(28);
  for (i = 0; i < s_mention_rows_n; i++) {
    if (s_mention_rows[i] == NULL) continue;
    widget_use_style(s_mention_rows[i], i == s_mention_sel ? "menuitem_hl" : "menuitem");
    widget_invalidate_force(s_mention_rows[i], NULL);
  }
  if (s_mention_sv != NULL && s_mention_rows_n > 0) {
    int32_t off = (int32_t)SCROLL_VIEW(s_mention_sv)->yoffset;
    int32_t top = s_mention_sel * row_h;
    int32_t bottom = top + row_h;
    if (top < off) {
      scroll_view_set_offset(s_mention_sv, 0, top);
    } else if (bottom > off + s_mention_sv->h) {
      scroll_view_set_offset(s_mention_sv, 0, bottom - s_mention_sv->h);
    }
  }
}

static ret_t on_mention_item_click(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  if (idx >= 0 && idx < s_mention_sugs_n) {
    s_mention_sel = idx;
    mention_accept();
  }
  return RET_STOP;
}

static void mention_popup_rebuild(void) {
  int32_t i, y = 0;
  int32_t row_h = SC(28);
  mention_popup_ensure();
  if (s_wMention == NULL || s_mention_sv == NULL) return;
  if (s_mention_sel >= s_mention_sugs_n) s_mention_sel = 0;
  if (s_mention_sel < 0) s_mention_sel = 0;
  chat_destroy_rows(s_mention_sv);
  s_mention_rows_n = 0;
  memset(s_mention_rows, 0, sizeof(s_mention_rows));
  for (i = 0; i < s_mention_sugs_n && i < MENTION_SHOW_MAX; i++) {
    char disp[1024];
    widget_t* btn;
    tk_snprintf(disp, sizeof(disp), "%s%s", s_mention_sugs[i].path,
                s_mention_sugs[i].is_dir ? "/" : "");
    btn = button_create(s_mention_sv, 0, y, s_mention_sv->w, row_h);
    if (btn == NULL) continue;
    widget_set_name(btn, "mitem");
    widget_use_style(btn, i == s_mention_sel ? "menuitem_hl" : "menuitem");
    widget_set_prop_bool(btn, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
    widget_set_text_utf8(btn, disp);
    widget_on(btn, EVT_CLICK, on_mention_item_click, (void*)(intptr_t)i);
    s_mention_rows[s_mention_rows_n++] = btn;
    y += row_h;
  }
  scroll_view_set_virtual_h(s_mention_sv, y + SC(4));
  widget_set_visible(s_wMention, TRUE);
  widget_set_sensitive(s_wMention, TRUE);
  mention_relayout();
  mention_repaint_selection();
  style_scale_apply_tree(s_wMention);
  widget_invalidate_force(s_wMention, NULL);
}

static void mention_sync(void) {
  sb_t text;
  uint32_t cursor_w;
  uint32_t cursor_byte = 0;
  mention_token_t tok;
  int32_t n;
  if (a.input == NULL || s_mention_updating) return;
  if (s_mention_suppress) {
    mention_popup_hide();
    return;
  }
  sb_init(&text);
  get_input_text(&text);
  cursor_w = mledit_get_cursor(a.input);
  if (cursor_w > a.input->text.size) cursor_w = a.input->text.size;
  if (cursor_w > 0) {
    char* pref = tk_utf8_dup_utf16(a.input->text.str, (int32_t)cursor_w);
    if (pref != NULL) {
      cursor_byte = (uint32_t)strlen(pref);
      TKMEM_FREE(pref);
    }
  }
  if (cursor_byte > text.len) cursor_byte = (uint32_t)text.len;
  if (!mention_token_parse(sb_str(&text), cursor_byte, &tok)) {
    sb_free(&text);
    s_mention_active = FALSE;
    s_mention_last_query[0] = '\0';
    mention_popup_hide();
    return;
  }
  s_mention_tok = tok;
  s_mention_active = TRUE;
  if (!tk_str_eq(s_mention_last_query, tok.query)) {
    tk_strncpy(s_mention_last_query, tok.query, sizeof(s_mention_last_query) - 1);
    s_mention_sel = 0;
  }
  sb_free(&text);
  mention_ensure_cache();
  if (!s_mention_cache_ready || s_mention_cache_cwd == NULL || a.cwd == NULL ||
      !path_same(a.cwd, s_mention_cache_cwd)) {
    mention_popup_hide();
    return;
  }
  n = mention_filter(&s_mention_cache, s_mention_tok.query, s_mention_sugs, MENTION_SHOW_MAX);
  if (n <= 0) {
    mention_popup_hide();
    return;
  }
  s_mention_sugs_n = n;
  if (s_mention_sel >= n) s_mention_sel = 0;
  mention_popup_rebuild();
}

static void mention_accept(void) {
  mention_suggestion_t sug;
  char comp[1024];
  sb_t old;
  sb_t neu;
  uint32_t at, end, new_cursor_byte;
  uint32_t new_cursor_w;
  int32_t comp_len;
  wstr_t ws;
  if (!s_mention_active || s_mention_sugs_n <= 0 || s_mention_sel < 0 ||
      s_mention_sel >= s_mention_sugs_n || a.input == NULL)
    return;
  sug = s_mention_sugs[s_mention_sel];
  comp_len = mention_build_completion(sug.path, sug.is_dir, s_mention_tok.quoted, comp,
                                      (int32_t)sizeof(comp));
  if (comp_len <= 0) return;
  sb_init(&old);
  get_input_text(&old);
  at = s_mention_tok.at_byte;
  end = s_mention_tok.cursor_byte;
  if (at > old.len) at = (uint32_t)old.len;
  if (end > old.len) end = (uint32_t)old.len;
  if (end < at) end = at;
  if (s_mention_tok.quoted && end < old.len && old.p[end] == '"') end++;
  sb_init(&neu);
  sb_append_n(&neu, sb_str(&old), at);
  sb_append(&neu, comp);
  if (end < old.len) sb_append(&neu, sb_str(&old) + end);
  new_cursor_byte = at + (uint32_t)comp_len;
  wstr_init(&ws, 0);
  wstr_set_utf8_with_len(&ws, sb_str(&neu), new_cursor_byte);
  new_cursor_w = ws.size;
  wstr_reset(&ws);
  s_mention_updating = TRUE;
  widget_set_text_utf8(a.input, sb_str(&neu));
  mledit_set_cursor(a.input, new_cursor_w);
  s_mention_updating = FALSE;
  sb_free(&neu);
  sb_free(&old);
  s_mention_suppress = FALSE;
  s_mention_sel = 0;
  widget_set_focused(a.input, TRUE);
  mention_sync();
}

static bool_t mention_handle_key(key_event_t* evt) {
  if (evt == NULL || !s_mention_active || s_wMention == NULL || !s_wMention->visible ||
      s_mention_sugs_n <= 0)
    return FALSE;
  if (evt->key == TK_KEY_UP || evt->key == TK_KEY_DOWN) {
    if (s_mention_sugs_n > 1) {
      if (evt->key == TK_KEY_UP)
        s_mention_sel = s_mention_sel <= 0 ? s_mention_sugs_n - 1 : s_mention_sel - 1;
      else
        s_mention_sel = s_mention_sel + 1 >= s_mention_sugs_n ? 0 : s_mention_sel + 1;
      mention_repaint_selection();
    }
    return TRUE;
  }
  if (evt->key == TK_KEY_TAB) {
    mention_accept();
    return TRUE;
  }
  if (evt->key == TK_KEY_RETURN && !evt->shift) {
    mention_accept();
    return TRUE;
  }
  if (evt->key == TK_KEY_ESCAPE) {
    s_mention_suppress = TRUE;
    s_mention_active = FALSE;
    mention_popup_hide();
    return TRUE;
  }
  return FALSE;
}

static ret_t on_input_value_changed(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_mention_updating) return RET_OK;
  s_mention_suppress = FALSE;
  mention_sync();
  return RET_OK;
}

static ret_t on_input_key_up_mention(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_mention_updating) return RET_OK;
  if (!s_mention_suppress) mention_sync();
  return RET_OK;
}

static void mention_shutdown(void) {
  mention_scan_cancel();
  mention_index_free(&s_mention_cache);
  TKMEM_FREE(s_mention_cache_cwd);
  s_mention_cache_cwd = NULL;
  TKMEM_FREE(s_mention_cache_host);
  s_mention_cache_host = NULL;
  s_mention_cache_ready = FALSE;
  s_mention_active = FALSE;
  s_mention_sugs_n = 0;
  s_mention_rows_n = 0;
  s_wMention = NULL;
  s_mention_sv = NULL;
}

/* ------------------------------------------------------------ 附件 */

static bool_t ext_is_image(const char* path) {
  return mime_from_ext(path) != NULL ? TRUE : FALSE;
}

/* ---- 输入区里的附件图标条 ----
 * 以前只用一个 label 把文件名拼成一行；现在一个附件一个图标（图片优先画缩略图，其它文件用 📄），
 * 鼠标移上去右上角冒出 ×，点 × 只去掉这一个（不用“全部清除”）。
 * 图标条挂在 composer 里输入框上方；composer 会因它变高（见 relayout_window）。 */
#define ATT_CHIP_BASE 38

/* 按路径删：点击时记下的下标等到 idle 里可能已经过期（同一拍点了两个 ×、
   或中间列表变了），用路径找才不会删错。 */
static void att_remove_path(const char* path) {
  int32_t i;
  if (path == NULL || path[0] == '\0') return;
  for (i = 0; i < a.n_attach; i++) {
    if (a.attach[i].path != NULL && tk_str_eq(a.attach[i].path, path)) break;
  }
  if (i >= a.n_attach) return;
  TKMEM_FREE(a.attach[i].path);
  for (; i + 1 < a.n_attach; i++) a.attach[i] = a.attach[i + 1];
  a.n_attach--;
  memset(&a.attach[a.n_attach], 0, sizeof(a.attach[0]));
  update_attach_ui();
}

static ret_t att_close_idle(const idle_info_t* info) {
  char* path = (char*)info->ctx;
  att_remove_path(path);
  TKMEM_FREE(path);
  return RET_REMOVE;
}

/* 附件图标：缩略图/图标 + 悬停时右上角画一个红色 × （自绘，不用子按钮：
   子按钮显隐在 GPU 的离屏快照/缓存下刷不稳，而且 ≤38px 的小方块里命中/失焦都别扭）。
   点在 × 那一块上就删这个附件（下一拍删，别在派发里拆自己）。 */
static void att_chip_badge_rect(widget_t* chip, int32_t* bx, int32_t* by, int32_t* bs) {
  int32_t b = SC(18);
  *bs = b;
  *bx = chip->w - b - SC(1);
  *by = SC(1);
}

static ret_t on_att_chip_paint(void* ctx, event_t* e) {
  widget_t* chip = WIDGET(e->target);
  paint_event_t* pe = paint_event_cast(e);
  canvas_t* c = pe == NULL ? NULL : pe->c;
  const char* path;
  bool_t hover = FALSE;
  (void)ctx;
  if (chip == NULL || c == NULL) return RET_OK;
  path = widget_get_prop_str(chip, "imgpath", NULL);
  if (path != NULL) {
    bitmap_t* bmp = img_file_bitmap(path, NULL, NULL);
    int32_t pad = SC(3);
    if (bmp != NULL && chip->w > 2 * pad && chip->h > 2 * pad)
      img_draw_fit(c, bmp, pad, pad, chip->w - 2 * pad, chip->h - 2 * pad, FALSE);
  }
  hover = widget_get_prop_bool(chip, "hover", FALSE);
  if (!hover && window_manager() != NULL) {
    point_t p = {0, 0};
    xy_t px = window_manager_get_pointer_x(window_manager());
    xy_t py = window_manager_get_pointer_y(window_manager());
    widget_to_screen(chip, &p);
    if (px >= p.x && py >= p.y && px < p.x + chip->w && py < p.y + chip->h) hover = TRUE;
  }
  /* 始终在右上角显示清晰的关闭红 ×，悬停时加亮为鲜红，避免因 Enter 事件丢失或未发现关闭入口 */
  {
    int32_t bx = 0, by = 0, bs = 0;
    int32_t m;
    att_chip_badge_rect(chip, &bx, &by, &bs);
    canvas_set_fill_color(c, hover ? color_init(231, 76, 60, 255) : color_init(192, 57, 43, 225));
    canvas_fill_rect(c, bx, by, bs, bs);
    m = SC(4);
    {
      int32_t i;
      int32_t span = bs - 2 * m;
      int32_t t = tk_max(1, SC(2));
      if (span > 0) {
        canvas_set_fill_color(c, color_init(255, 255, 255, 255));
        for (i = 0; i < span; i++) {
          canvas_fill_rect(c, bx + m + i, by + m + i, t, t);
          canvas_fill_rect(c, bx + bs - m - t - i, by + m + i, t, t);
        }
      }
    }
  }
  return RET_OK;
}

static ret_t on_att_chip_enter(void* ctx, event_t* e) {
  widget_t* chip = (widget_t*)ctx;
  (void)e;
  if (chip == NULL) return RET_OK;
  if (!widget_get_prop_bool(chip, "hover", FALSE)) {
    widget_set_prop_bool(chip, "hover", TRUE);
    widget_invalidate_force(chip, NULL);
    if (chip->parent != NULL) widget_invalidate_force(chip->parent, NULL);
  }
  return RET_OK;
}

/* 鼠标离开图标后等一小会儿再收 ×：光标移到 × 那块上时也可能触发 LEAVE，
   定时器里再看指针还在不在图标框内。定时器挂在 chip 上，chip 被销毁时自动撤。 */
static ret_t att_chip_hide_timer(const timer_info_t* info) {
  widget_t* chip = WIDGET(info->ctx);
  point_t p;
  xy_t px, py;
  if (chip == NULL) return RET_REMOVE;
  p.x = 0;
  p.y = 0;
  widget_to_screen(chip, &p);
  px = window_manager_get_pointer_x(window_manager());
  py = window_manager_get_pointer_y(window_manager());
  if (px >= p.x && py >= p.y && px < p.x + chip->w && py < p.y + chip->h) return RET_REMOVE;
  widget_set_prop_bool(chip, "hover", FALSE);
  widget_invalidate_force(chip, NULL);
  if (chip->parent != NULL) widget_invalidate_force(chip->parent, NULL);
  return RET_REMOVE;
}

static ret_t on_att_chip_leave(void* ctx, event_t* e) {
  widget_t* chip = (widget_t*)ctx;
  (void)e;
  if (chip != NULL) widget_add_timer(chip, att_chip_hide_timer, 140);
  return RET_OK;
}

static ret_t on_att_chip_down(void* ctx, event_t* e) {
  widget_t* chip = (widget_t*)ctx;
  pointer_event_t* pe = pointer_event_cast(e);
  point_t p;
  int32_t lx, ly, bx = 0, by = 0, bs = 0;
  const char* path;
  char* copy;
  if (chip == NULL || pe == NULL) return RET_OK;
  p.x = 0;
  p.y = 0;
  widget_to_screen(chip, &p);
  lx = (int32_t)pe->x - p.x;
  ly = (int32_t)pe->y - p.y;
  att_chip_badge_rect(chip, &bx, &by, &bs);
  if (lx < bx || ly < by || lx >= bx + bs || ly >= by + bs) return RET_OK;
  path = widget_get_prop_str(chip, "attpath", NULL);
  if (path != NULL && path[0] != '\0') {
    copy = xstrdup(path);
    if (copy != NULL) {
      idle_add(att_close_idle, copy);
      return RET_STOP;
    }
  }
  return RET_OK;
}

static void att_bar_ensure(void) {
  if (s_attBar != NULL || s_wComposer == NULL) return;
  s_attBar = view_create(s_wComposer, SC(12), SC(7), SC(200), SC(ATT_CHIP_BASE));
  if (s_attBar == NULL) return;
  widget_set_name(s_attBar, "attbar");
  widget_set_visible(s_attBar, FALSE);
  /* AWTK 命中测试只看 sensitive/enable，不看 visible：隐藏的 attbar 若仍 sensitive，
     会盖在输入框第一行上把点击吃掉（鼠标是箭头、点了焦点还丢）。 */
  widget_set_sensitive(s_attBar, FALSE);
}

static void att_bar_rebuild(void) {
  int32_t i;
  int32_t chip = SC(ATT_CHIP_BASE);
  int32_t gap = SC(6);
  att_bar_ensure();
  if (s_attBar == NULL) return;
  widget_destroy_children(s_attBar);
  for (i = 0; i < a.n_attach; i++) {
    const char* path = a.attach[i].path;
    widget_t* c = view_create(s_attBar, i * (chip + gap), 0, chip, chip);
    if (c == NULL) continue;
    widget_set_name(c, "attchip");
    widget_use_style(c, "att_chip");
    widget_set_prop_str(c, "attpath", path == NULL ? "" : path);
    widget_set_prop_bool(c, "hover", FALSE);
    widget_set_pointer_cursor(c, WIDGET_CURSOR_HAND);
    widget_on(c, EVT_POINTER_ENTER, on_att_chip_enter, c);
    widget_on(c, EVT_POINTER_MOVE, on_att_chip_enter, c);
    widget_on(c, EVT_POINTER_LEAVE, on_att_chip_leave, c);
    widget_on(c, EVT_POINTER_DOWN, on_att_chip_down, c);
    widget_on(c, EVT_AFTER_PAINT, on_att_chip_paint, NULL);
    if (a.attach[i].is_image && path != NULL && img_file_bitmap(path, NULL, NULL) != NULL) {
      widget_set_prop_str(c, "imgpath", path);
    } else {
      widget_t* lb = label_create(c, 0, 0, chip, chip);
      if (lb != NULL) {
        widget_set_name(lb, "atticon");
        widget_use_style(lb, "att_icon");
        widget_set_text_utf8(lb, a.attach[i].is_image ? "\xf0\x9f\x96\xbc" : "\xf0\x9f\x93\x84");
        widget_set_sensitive(lb, FALSE);
      }
    }
  }
  widget_invalidate_force(s_attBar, NULL);
  if (s_attBar->parent != NULL) widget_invalidate_force(s_attBar->parent, NULL);
}

static void att_bar_relayout(void) {
  int32_t i;
  int32_t chip = SC(ATT_CHIP_BASE);
  int32_t gap = SC(6);
  if (s_attBar == NULL || s_attBar->children == NULL) return;
  for (i = 0; i < (int32_t)s_attBar->children->size; i++) {
    widget_t* c = WIDGET(s_attBar->children->elms[i]);
    widget_move_resize(c, i * (chip + gap), 0, chip, chip);
  }
}

static void update_attach_ui(void) {
  if (s_btnClipX != NULL) widget_set_visible(s_btnClipX, a.n_attach > 0 ? TRUE : FALSE);
  if (s_lbAttach != NULL) widget_set_visible(s_lbAttach, FALSE); /* 旧的一行文件名不显示了，改图标条 */
  s_att_gen++;
  relayout_window();
}

static void attach_clear(void) {
  int32_t i;
  for (i = 0; i < a.n_attach; i++) {
    TKMEM_FREE(a.attach[i].path);
    a.attach[i].path = NULL;
    a.attach[i].is_image = FALSE;
  }
  a.n_attach = 0;
  update_attach_ui();
}

static void attach_add(const char* path) {
  int32_t i;
  if (path == NULL || *path == '\0') return;
  for (i = 0; i < a.n_attach; i++) {
    if (a.attach[i].path != NULL && tk_str_eq(a.attach[i].path, path)) return;
  }
  if (a.n_attach >= MAX_ATTACH) {
    add_system_item(TR("At most 8 attachments"));
    return;
  }
  /* 附件一律只传路径，所以这里不读文件内容（以前图片要先读一遍判断大小，白读几 MB） */
  a.attach[a.n_attach].path = xstrdup(path);
  a.attach[a.n_attach].is_image = ext_is_image(path);
  a.n_attach++;
  update_attach_ui();
}

/* 把一组路径（clip_paste / clip_pick 返回的）参加附件并释放 */
static void add_attachments(char** paths, int32_t n) {
  int32_t i;
  for (i = 0; i < n; i++) {
    if (paths != NULL && paths[i] != NULL) attach_add(paths[i]);
  }
  for (i = 0; i < n; i++) {
    if (paths != NULL) TKMEM_FREE(paths[i]);
  }
  TKMEM_FREE(paths);
}

/* 计算当前会话对应的粘贴附件目录（优先放在当前 pi 会话目录的 attachments/ 子目录，
 * 避免落进系统 %TEMP% 导致历史文件丢失；可用 PIGUI_PASTE_DIR 覆盖）。 */
static char* session_attachments_dir(void) {
  char* ov = platform_get_env("PIGUI_PASTE_DIR");
  if (ov != NULL && ov[0] != '\0') return ov;
  TKMEM_FREE(ov);
  if ((a.session_host == NULL || a.session_host[0] == '\0') &&
      a.session_path != NULL && a.session_path[0] != '\0') {
    char* parent = path_parent(a.session_path);
    if (parent != NULL && parent[0] != '\0') {
      char* dst = path_join(parent, "attachments");
      TKMEM_FREE(parent);
      if (dst != NULL) return dst;
    }
    TKMEM_FREE(parent);
  }
  if ((a.session_host == NULL || a.session_host[0] == '\0') &&
      a.cwd != NULL && a.cwd[0] != '\0') {
    project_t* p = catalog_find_project(&(a.catalog), a.cwd);
    if (p != NULL && p->n > 0 && p->items[0] != NULL && p->items[0]->path != NULL) {
      char* parent = path_parent(p->items[0]->path);
      if (parent != NULL && parent[0] != '\0') {
        char* dst = path_join(parent, "attachments");
        TKMEM_FREE(parent);
        if (dst != NULL) return dst;
      }
      TKMEM_FREE(parent);
    }
  }
  {
    const char* root = sessions_root_dir();
    if (root != NULL && root[0] != '\0') return path_join(root, "attachments");
  }
  return NULL;
}

/* Ctrl+V：剪贴板里是文件（资源管理器复制）或图片（截图，只在内存里）
   就归档到当前 pi 对话目录的 attachments/ 下，再挂为附件 */
static void paste_as_attachment(void) {
  char** paths = NULL;
  char* dst_dir = session_attachments_dir();
  int32_t n = clip_paste_to(dst_dir, &paths);
  TKMEM_FREE(dst_dir);
  if (n <= 0) return;
  add_attachments(paths, n);
  log_debug("piGui: 粘贴了 %d 个附件\n", n);
}

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_PASTE=1 三秒后模拟一次“粘贴附件” */
static ret_t paste_test_timer(const timer_info_t* timer) {
  log_debug("piGui: 测试：模拟粘贴附件\n");
  paste_as_attachment();
  (void)timer;
  return RET_REMOVE;
}

/* 开发用：PIGUI_KEY="ctrl+v,ctrl+=" 发合成按键。
   SendKeys 在这种环境送不进 SDL 窗口，所以从窗口这一层调 widget_on_keydown，
   走的是真实链路：窗口 before_children → 焦点控件 before_children → 控件自己。 */
static char s_key_seq[256];
static int32_t s_key_pos = 0;

static int32_t key_code_of(const char* s) {
  if (s == NULL || *s == '\0') return 0;
  if (tk_str_eq(s, "enter") || tk_str_eq(s, "return")) return TK_KEY_RETURN;
  if (tk_str_eq(s, "esc") || tk_str_eq(s, "escape")) return TK_KEY_ESCAPE;
  if (tk_str_eq(s, "tab")) return TK_KEY_TAB;
  if (tk_str_eq(s, "space")) return TK_KEY_SPACE;
  if (s[1] == '\0') {
    char c = s[0];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return (int32_t)c;
  }
  return 0;
}

static ret_t key_seq_timer(const timer_info_t* timer) {
  char tok[48];
  char* parts[4];
  int32_t npart = 0, i = 0;
  bool_t more;
  const char* p = s_key_seq + s_key_pos;
  key_event_t evt;
  (void)timer;

  log_debug("piGui: 按键序列 tick 位置=%d\n", s_key_pos);
  while (*p != '\0' && *p == ',') p++;
  s_key_pos = (int32_t)(p - s_key_seq);
  if (*p == '\0') return RET_REMOVE;

  while (*p != '\0' && *p != ',' && i < (int32_t)sizeof(tok) - 1) tok[i++] = *p++;
  tok[i] = '\0';
  s_key_pos = (int32_t)(p - s_key_seq);

  parts[npart++] = tok;
  for (i = 0; tok[i] != '\0' && npart < 4; i++) {
    if (tok[i] == '+') {
      tok[i] = '\0';
      parts[npart++] = tok + i + 1;
    }
  }

  /* 后面还有没有键：决定这次发完是继续还是收工（要在发之前判断，
     否则最后一个键会被当成“序列已结束”而漏发） */
  more = s_key_seq[s_key_pos] != '\0';
  key_event_init(&evt, EVT_KEY_DOWN, a.win, 0);
  evt.key = (uint32_t)key_code_of(parts[npart - 1]);
  if (evt.key == 0) {
    log_debug("piGui: 测试：不认的按键 %s\n", tok);
    return more ? RET_REPEAT : RET_REMOVE;
  }
  for (i = 0; i + 1 < npart; i++) {
    if (tk_str_icmp(parts[i], "ctrl") == 0) {
      evt.ctrl = TRUE;
      evt.lctrl = TRUE;
    } else if (tk_str_icmp(parts[i], "alt") == 0) {
      evt.alt = TRUE;
      evt.lalt = TRUE;
    } else if (tk_str_icmp(parts[i], "shift") == 0) {
      evt.shift = TRUE;
      evt.lshift = TRUE;
    }
  }
  log_debug("piGui: 测试：按键 %s code=%u ctrl=%d\n", tok, evt.key, evt.ctrl);
  widget_on_keydown(a.win, &evt);
  return more ? RET_REPEAT : RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (paste/key 注入测试钩子) */

static ret_t on_btn_clip(void* ctx, event_t* e) {
  char** paths = NULL;
  int32_t n;
  (void)ctx;
  (void)e;
  /* 用系统自带的文件框（可多选）：AWTK 自带的 file_chooser 在 MinGW 下不可靠 */
  n = clip_pick(a.last_dir, &paths);
  if (n <= 0) return RET_OK;
  add_attachments(paths, n);
  if (a.attach[0].path != NULL) {
    char* dir = path_parent(a.attach[0].path);
    if (dir != NULL) {
      TKMEM_FREE(a.last_dir);
      a.last_dir = dir;
    }
  }
  return RET_OK;
}

static ret_t on_btn_clip_clear(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  attach_clear();
  return RET_OK;
}

/* 把文件/图片拖进窗口也能加附件（SDL 会发 EVT_DROP_FILE） */
static ret_t on_drop_file(void* ctx, event_t* e) {
  drop_file_event_t* d = drop_file_event_cast(e);
  (void)ctx;
  if (d == NULL || d->filename == NULL) return RET_OK;
  attach_add(d->filename);
  return RET_STOP;
}

/* ------------------------------------------------ 排队消息撤回（Alt+Q）
 * 消息发出去后 pi 回 disposition=queued：除了聊天区那条提示，输入框顶部用小字
 * 显示排队消息的首行 + “Alt+Q 撤回重新编辑”。按 Alt+Q 发 clear_queue，回执到了
 * 把原始输入（文本 + 附件）放回输入框。消息离开队列（开始执行/切会话）就撤掉这次机会。 */
static ret_t on_queue_steer_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  queue_undo_promote();
  return RET_STOP;
}

static void queue_bar_ensure(void) {
  if (s_lbQueued != NULL || s_wComposer == NULL) return;
  s_lbQueued = label_create(s_wComposer, SC(12), SC(4), SC(200), SC(22));
  if (s_lbQueued == NULL) return;
  widget_set_name(s_lbQueued, "lb_queued");
  widget_use_style(s_lbQueued, "t_queued");
  style_scale_visit(s_lbQueued);
  widget_set_prop_bool(s_lbQueued, WIDGET_PROP_ELLIPSES, TRUE);
  widget_set_prop_bool(s_lbQueued, WIDGET_PROP_WORD_WRAP, FALSE);
  widget_set_sensitive(s_lbQueued, FALSE); /* 纯显示，别挡住输入框点击 */
  widget_set_visible(s_lbQueued, FALSE);
  s_btnQueuedSteer = button_create(s_wComposer, SC(220), SC(3), SC(26), SC(22));
  if (s_btnQueuedSteer != NULL) {
    widget_set_name(s_btnQueuedSteer, "btn_queue_steer");
    widget_use_style(s_btnQueuedSteer, "qsteer");
    style_scale_visit(s_btnQueuedSteer);
    widget_set_prop_bool(s_btnQueuedSteer, WIDGET_PROP_FOCUSABLE, FALSE);
    widget_set_text_utf8(s_btnQueuedSteer, "\xe2\x86\x91"); /* ↑：点它把排队改成插队 */
    widget_on(s_btnQueuedSteer, EVT_CLICK, on_queue_steer_click, NULL);
    widget_set_visible(s_btnQueuedSteer, FALSE);
    widget_set_sensitive(s_btnQueuedSteer, FALSE);
  }
}

static void queue_bar_update(void) {
  bool_t icon_on = FALSE;
  bool_t mine = (s_q_owner != NULL && s_q_owner == a.pi) ? TRUE : FALSE;
  queue_bar_ensure();
  if (s_lbQueued == NULL) return;
  if (!s_q_armed || !mine) {
    if (s_lbQueued->visible) widget_set_visible(s_lbQueued, FALSE);
    if (s_btnQueuedSteer != NULL) {
      widget_set_visible(s_btnQueuedSteer, FALSE);
      widget_set_sensitive(s_btnQueuedSteer, FALSE);
    }
  } else {
    char first[180];
    size_t n = 0;
    const char* p = s_q_raw_text == NULL ? "" : s_q_raw_text;
    char buf[512];
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    while (*p != '\0' && *p != '\n' && *p != '\r' && n + 1 < sizeof(first)) {
      first[n++] = *p++;
    }
    while (n > 0 && (first[n - 1] == ' ' || first[n - 1] == '\t')) n--;
    first[n] = '\0';
    if (first[0] == '\0') {
      if (s_q_attach_n > 0 && s_q_attach[0] != NULL)
        tk_snprintf(first, sizeof(first), "%s", dir_basename(s_q_attach[0]));
      else
        tk_snprintf(first, sizeof(first), "%s", TR("(empty message)"));
    }
    widget_use_style(s_lbQueued, s_q_steer ? "t_steer" : "t_queued");
    if (s_q_steer) {
      tk_snprintf(buf, sizeof(buf), TR("Steering: %s  ·  Alt+Q to withdraw and edit"), first);
    } else {
      tk_snprintf(buf, sizeof(buf), TR("Queued: %s  ·  Alt+Q withdraw  ·  Alt+I steer"), first);
      icon_on = TRUE;
    }
    widget_set_text_utf8(s_lbQueued, buf);
    widget_set_sensitive(s_lbQueued, FALSE);
    widget_set_visible(s_lbQueued, TRUE);
    if (s_btnQueuedSteer != NULL) {
      widget_set_visible(s_btnQueuedSteer, icon_on);
      widget_set_sensitive(s_btnQueuedSteer, icon_on);
    }
  }
  relayout_window();
}

static void queue_undo_free_snapshot(void) {
  int32_t i;
  TKMEM_FREE(s_q_sent_msg);
  TKMEM_FREE(s_q_raw_text);
  for (i = 0; i < s_q_attach_n; i++) {
    TKMEM_FREE(s_q_attach[i]);
    s_q_attach[i] = NULL;
  }
  s_q_attach_n = 0;
}

static void queue_undo_prepare(const char* raw_text, bool_t steer) {
  int32_t i;
  /* 新发一条：旧的排队撤回机会作废（队列里现在有新的这条） */
  queue_undo_free_snapshot();
  s_q_owner = a.pi;
  s_q_restore_pending = FALSE;
  s_q_sent_pending = TRUE;
  s_q_armed = FALSE;
  s_q_clear_pending = FALSE;
  s_q_promote_pending = FALSE;
  s_q_interrupt_pending = FALSE;
  s_q_steer = steer;
  s_q_sent_msg = xstrdup(raw_text == NULL ? "" : raw_text); /* 先占位，后面换成完整 msg */
  s_q_raw_text = xstrdup(raw_text == NULL ? "" : raw_text);
  for (i = 0; i < a.n_attach && i < MAX_ATTACH; i++) {
    if (a.attach[i].path != NULL) s_q_attach[s_q_attach_n++] = xstrdup(a.attach[i].path);
  }
  if (s_lbQueued != NULL && s_lbQueued->visible) {
    widget_set_visible(s_lbQueued, FALSE);
    relayout_window();
  }
}

/* 发送时把完整 msg（含附件说明）记下来，用来在 queue_update 里判断这条还在不在队列里 */
static void queue_undo_set_sent_msg(const char* full_msg) {
  if (!s_q_sent_pending) return;
  TKMEM_FREE(s_q_sent_msg);
  s_q_sent_msg = xstrdup(full_msg == NULL ? "" : full_msg);
}

static void queue_undo_arm(void) {
  s_q_sent_pending = FALSE;
  s_q_armed = TRUE;
  s_q_clear_pending = FALSE;
  s_q_promote_pending = FALSE;
  s_q_interrupt_pending = FALSE;
  queue_bar_update();
}

static void queue_undo_clear(void) {
  bool_t had_ui = s_q_armed && s_lbQueued != NULL && s_lbQueued->visible;
  queue_undo_free_snapshot();
  s_q_sent_pending = FALSE;
  s_q_armed = FALSE;
  s_q_clear_pending = FALSE;
  s_q_promote_pending = FALSE;
  s_q_interrupt_pending = FALSE;
  s_q_steer = FALSE;
  s_q_owner = NULL;
  s_q_restore_pending = FALSE;
  if (had_ui || (s_lbQueued != NULL && s_lbQueued->visible)) {
    if (s_lbQueued != NULL) widget_set_visible(s_lbQueued, FALSE);
    relayout_window();
  }
}

static bool_t queue_owner_active(void) {
  int32_t i;
  if (s_q_owner == NULL) return FALSE;
  if (s_q_owner == a.pi) return (a.streaming || a.run_started_ms > 0) ? TRUE : FALSE;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi == s_q_owner) return s_wk[i].streaming;
  }
  return FALSE;
}

static void queue_undo_on_disposition(const char* disp) {
  if (!s_q_sent_pending) return;
  if (disp != NULL && tk_str_eq(disp, "queued")) {
    /* 极端时序：这条排队消息可能在 queued 回执到达前就已经跑完并 settled；
       这时不要再把“已排队”提示挂回去 */
    if (queue_owner_active()) queue_undo_arm();
    else queue_undo_clear();
  } else {
    /* started / handled / 空：没进队列，没有可撤回的 */
    queue_undo_clear();
  }
}

static bool_t queue_undo_withdraw(void) {
  cJSON* cmd;
  if (!s_q_armed) return FALSE;
  if (s_q_clear_pending) return TRUE;
  if (s_q_owner == NULL || s_q_owner != a.pi || !pi_is_alive(s_q_owner)) return FALSE;
  cmd = cJSON_CreateObject();
  if (cmd == NULL) return FALSE;
  cJSON_AddStringToObject(cmd, "type", "clear_queue");
  pi_send(s_q_owner, cmd, "clear_queue");
  s_q_clear_pending = TRUE;
  log_debug("piGui: Alt+Q 撤回排队消息\n");
  return TRUE;
}

/* 把当前这条排队消息改成插队：clear_queue 清掉 pi 的两个队列，再把快照按 steer 重发。
 * 这是 pi 现有 RPC 能做的原子替代（没有单独的 move-to-steer 命令）。 */
static bool_t queue_undo_promote(void) {
  cJSON* cmd;
  if (!s_q_armed || s_q_clear_pending || s_q_promote_pending || s_q_interrupt_pending)
    return FALSE;
  if (s_q_owner == NULL || s_q_owner != a.pi || !pi_is_alive(s_q_owner) || s_q_sent_msg == NULL)
    return FALSE;
  cmd = cJSON_CreateObject();
  if (cmd == NULL) return FALSE;
  cJSON_AddStringToObject(cmd, "type", "clear_queue");
  pi_send(s_q_owner, cmd, "clear_queue");
  s_q_promote_pending = TRUE;
  s_q_armed = FALSE;
  queue_bar_update();
  log_debug("piGui: Alt+I / 点排队图标：中断当前任务并立即跑排队消息\n");
  return TRUE;
}

/* 清掉 pi 的排队队列后，先 abort 当前整个任务；等 abort 回执后再把这条临时改成普通 prompt 发出去。
 * 不向 pi 发 streamingBehavior=steer（那个只是插到下一次模型调用前，不会中断当前工具/循环）。 */
static void queue_undo_finish_promote(void) {
  pi_t* owner = s_q_owner;
  if (!s_q_promote_pending) return;
  s_q_promote_pending = FALSE;
  if (s_q_sent_msg == NULL || owner == NULL || !pi_is_alive(owner)) {
    queue_undo_clear();
    return;
  }
  s_q_interrupt_pending = TRUE;
  s_q_armed = FALSE;
  s_q_clear_pending = FALSE;
  pi_send_simple(owner, "abort");
  log_debug("piGui: 插队：已请求中断当前任务，等待中止后发送排队消息\n");
  queue_bar_update();
}

static void queue_undo_finish_interrupt(void) {
  cJSON* cmd;
  pi_t* owner = s_q_owner;
  if (!s_q_interrupt_pending) return;
  s_q_interrupt_pending = FALSE;
  if (s_q_sent_msg == NULL || owner == NULL || !pi_is_alive(owner)) {
    queue_undo_clear();
    return;
  }
  cmd = cJSON_CreateObject();
  if (cmd == NULL) {
    queue_undo_clear();
    return;
  }
  cJSON_AddStringToObject(cmd, "type", "prompt");
  cJSON_AddStringToObject(cmd, "streamingBehavior", "followUp");
  cJSON_AddStringToObject(cmd, "message", s_q_sent_msg);
  s_q_steer = TRUE;
  s_q_sent_pending = TRUE;
  s_q_armed = FALSE;
  s_q_clear_pending = FALSE;
  s_q_promote_pending = FALSE;
  {
    char* id = pi_send(owner, cmd, "interrupt");
    if (id == NULL) {
      queue_undo_clear();
      if (owner == a.pi) add_system_item(TR("Send failed"));
    } else {
      TKMEM_FREE(id);
      if (owner == a.pi) {
        a.streaming = TRUE;
        a.run_started_ms = now_ms();
        chat_tick_live(&(a.chat), TRUE, a.run_started_ms, 0);
        set_state(TR("· working"));
        worker_fg_sync();
      }
    }
  }
  queue_bar_update();
}

static void queue_undo_apply_restore(void) {
  int32_t i;
  char* raw = s_q_raw_text;
  s_q_raw_text = NULL; /* 交给输入框，别被 clear 释放掉 */
  if (a.input != NULL) widget_set_text_utf8(a.input, raw == NULL ? "" : raw);
  TKMEM_FREE(raw);
  attach_clear();
  for (i = 0; i < s_q_attach_n; i++) {
    if (s_q_attach[i] != NULL) attach_add(s_q_attach[i]);
  }
  if (a.input != NULL) widget_set_focused(a.input, TRUE);
  queue_undo_clear();
  state_flash(TR("Withdrawn from queue"));
}

static void queue_undo_restore_then_clear(void) {
  if (s_q_owner != NULL && s_q_owner != a.pi) {
    /* 撤回操作是从原会话发起的，但回执回来时用户已经切到别的会话：
       不能把原会话的文本塞进当前输入框（否则会发给另一个会话），等切回原会话再恢复。 */
    s_q_restore_pending = TRUE;
    s_q_sent_pending = FALSE;
    s_q_armed = FALSE;
    s_q_clear_pending = FALSE;
    s_q_promote_pending = FALSE;
    queue_bar_update();
    return;
  }
  queue_undo_apply_restore();
}

static void queue_undo_foreground_changed(void) {
  if (s_q_restore_pending && s_q_owner != NULL && s_q_owner == a.pi) {
    s_q_restore_pending = FALSE;
    queue_undo_apply_restore();
    return;
  }
  queue_bar_update();
}

static void queue_undo_on_queue_update(cJSON* rec) {
  cJSON* lists[2];
  int32_t li;
  if (!s_q_armed || s_q_clear_pending || s_q_promote_pending) return;
  if (s_q_sent_msg == NULL) return;
  lists[0] = JGET(rec, "followUp");
  lists[1] = JGET(rec, "steering");
  for (li = 0; li < 2; li++) {
    cJSON* arr = lists[li];
    cJSON* it = NULL;
    if (!cJSON_IsArray(arr)) continue;
    cJSON_ArrayForEach(it, arr) {
      if (cJSON_IsString(it) && tk_str_eq(it->valuestring, s_q_sent_msg)) return; /* 还在队列里 */
    }
  }
  /* 已经不在了：要么开始执行了，要么被别处清了 —— 撤回机会作废 */
  queue_undo_clear();
}

static void send_current_text_ex(const char* text, bool_t steer) {
  cJSON* cmd;
  sb_t msg;
  int32_t i;
  if ((text == NULL || *text == '\0') && a.n_attach == 0) return;
  /* 还有扩展提的问题等着答：这句话当答案用掉，不发成新消息。
     空格子回车（只挂附件）不算答案；答完只清文字，不动用户已经挂好的附件。 */
  if (text != NULL && *text != '\0') {
    int32_t qr = q_try_answer_text(text);
    if (qr == 1) {
      clear_input();
      return;
    }
    if (qr == 2) return;
  }
  /* 开口了就不再提醒“在这里输入”，界面里那条提示也拿掉 */
  hint_new_session_clear();
  if (!pi_is_alive(a.pi)) {
    add_system_item(TR("pi is not running; cannot send"));
    return;
  }
  cmd = cJSON_CreateObject();
  if (cmd == NULL) return;
  sb_init(&msg);
  if (text != NULL) sb_append(&msg, text);

  if (a.n_attach > 0) {
    /* 本机直接传路径；远端会话先将附件二进制加密上传到远端会话 attachments/ 目录，再把远端真实路径交给 pi。 */
    const remote_host_t* rhost =
        (a.session_host != NULL && a.session_host[0] != '\0') ? remote_host_find(a.session_host)
                                                              : NULL;
    char* uploaded[MAX_ATTACH];
    int32_t uploaded_n = 0;
    bool_t upload_ok = TRUE;
    memset(uploaded, 0, sizeof(uploaded));
    if (rhost != NULL) {
      for (i = 0; i < a.n_attach; i++) {
        const char* lpath = a.attach[i].path;
        char* rpath = NULL;
        char* uerr = NULL;
        if (lpath == NULL) continue;
        if (!remote_upload_attachment(rhost, a.cwd, a.session_path, lpath, &rpath, &uerr)) {
          add_system_item_f("Upload attachment failed (%s): %s", dir_basename(lpath),
                            uerr != NULL ? uerr : "error");
          TKMEM_FREE(uerr);
          upload_ok = FALSE;
          break;
        }
        TKMEM_FREE(uerr);
        uploaded[uploaded_n++] = rpath;
      }
      if (!upload_ok) {
        for (i = 0; i < uploaded_n; i++) TKMEM_FREE(uploaded[i]);
        cJSON_Delete(cmd);
        sb_free(&msg);
        return;
      }
    }
    sb_append(&msg, msg.len == 0 ? "" : "\n\n");
    sb_append(&msg, TR("Attachments (read these files with tools):"));
    if (rhost != NULL) {
      for (i = 0; i < uploaded_n; i++) {
        if (uploaded[i] != NULL) sb_appendf(&msg, "\n- %s", uploaded[i]);
        TKMEM_FREE(uploaded[i]);
      }
    } else {
      for (i = 0; i < a.n_attach; i++) {
        const char* path = a.attach[i].path;
        if (path == NULL) continue;
        sb_appendf(&msg, "\n- %s", path);
      }
    }
  }
  if (msg.len == 0) sb_append(&msg, TR("(empty message)"));

  /* 不管本地以为自己在不在跑，一律发 prompt + streamingBehavior=followUp，让 pi 自己定：
   * 闲着就 disposition=started（真的开始这一轮），在跑就 disposition=queued（本轮完自动接上）。
   *
   * 以前是本地按 a.streaming 选 follow_up 还是 prompt。a.streaming 一旦和 pi 对不上（事件
   * 漏了一条、响应慢了一步），就会在 pi 已经闲着的时候发 follow_up —— pi 对闲着的 follow_up
   * 只回 disposition=queued 就把消息攒在队列里永远不动，界面就一句“已排队：当前这轮结束后
   * 自动开始”。人那边就是“我回它的话，发出去只提示正在排队，永远没反应”。 */
  cJSON_AddStringToObject(cmd, "type", "prompt");
  cJSON_AddStringToObject(cmd, "streamingBehavior", steer ? "steer" : "followUp");
  cJSON_AddStringToObject(cmd, "message", sb_str(&msg));
  queue_undo_prepare(text, steer);
  queue_undo_set_sent_msg(sb_str(&msg));
  {
    bool_t was_streaming = a.streaming;
    char* id = pi_send(a.pi, cmd, was_streaming ? (steer ? "steer" : "followup") : "prompt");
    if (id == NULL) {
      queue_undo_clear();
      add_system_item(TR("Send failed"));
    } else if (!was_streaming) {
      a.run_started_ms = now_ms();
      chat_tick_live(&(a.chat), TRUE, a.run_started_ms, 0);
    }
    TKMEM_FREE(id);
  }
  sb_free(&msg);
  clear_input();
  attach_clear();
}

static void send_current_text(const char* text) {
  send_current_text_ex(text, FALSE);
}

/* 回车/点发送不立刻读输入框，而是延后 20ms 到下一轮事件循环：
 * Windows 中文输入法确认候选时，回车 keydown 可能先于 IME 提交的文字
 * (SDL_TEXTINPUT) 到达；立刻 get_input_text() 会读到空文字，只把附件发出去，
 * 随后提交的文字留在输入框里，再按回车就变成上一条任务还在跑时的排队消息。
 * 等一个短定时器，让同一批/紧随的输入法提交事件先进入 edit，再统一读取发送。 */
static bool_t s_input_send_pending = FALSE;
static bool_t s_input_send_steer = FALSE;
static void send_input_text_now(bool_t steer) {
  sb_t text;
  sb_init(&text);
  get_input_text(&text);
  send_current_text_ex(sb_str(&text), steer);
  sb_free(&text);
}
static ret_t send_input_timer(const timer_info_t* info) {
  bool_t steer = s_input_send_steer;
  (void)info;
  s_input_send_pending = FALSE;
  s_input_send_steer = FALSE;
  send_input_text_now(steer);
  return RET_REMOVE;
}
static void schedule_send_input(bool_t steer) {
  if (s_input_send_pending || a.input == NULL) return;
  s_input_send_pending = TRUE;
  s_input_send_steer = steer;
  if (timer_add(send_input_timer, NULL, 20) == 0) {
    s_input_send_pending = FALSE;
    s_input_send_steer = FALSE;
    send_input_text_now(steer);
  }
}

static void stop_run(void) {
  bool_t had_queue;
  if (!pi_is_alive(a.pi)) return;
  had_queue = (a.queue_count > 0 ||
               (s_q_owner == a.pi && (s_q_armed || s_q_sent_pending || s_q_clear_pending ||
                                       s_q_promote_pending || s_q_interrupt_pending)))
                  ? TRUE
                  : FALSE;
  if (had_queue) {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd != NULL) cJSON_AddStringToObject(cmd, "type", "clear_queue");
    pi_send(a.pi, cmd, "clearq");
  }
  /* 停止时立刻清掉本会话的排队条/插队按钮（不能等 clear_queue 回执，
     abort 可能会先回、pi 也可能不再回 queue_update）。 */
  if (s_q_owner == a.pi) queue_undo_clear();
  if (a.queue_count != 0 || had_queue) {
    a.queue_count = 0;
    worker_fg_sync();
    update_header();
  }
  pi_send_simple(a.pi, "abort");
  set_state(TR("· stopping…"));
}

static ret_t on_send_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  schedule_send_input(FALSE);
  return RET_OK;
}

static ret_t on_input_key(void* ctx, event_t* e) {
  key_event_t* evt = key_event_cast(e);
  (void)ctx;
  if (evt == NULL) return RET_OK;
  if (platform_env_get_bool("PIGUI_KEYDEBUG"))
    log_debug("piGui: 按键(输入框) key=%d ctrl=%d shift=%d alt=%d\n", evt->key, evt->ctrl,
              evt->shift, evt->alt);
  if (mention_handle_key(evt)) return RET_STOP;

  if (evt->key == TK_KEY_RETURN) {
    if (evt->shift) return RET_OK; /* 插入换行 */
    schedule_send_input(FALSE);
    return RET_STOP;
  }
  if (evt->key == TK_KEY_ESCAPE) {
    if (a.streaming) stop_run();
    return RET_STOP;
  }
  if (evt->key == TK_KEY_v && evt->ctrl && !evt->shift && !evt->alt) {
    /* 剪贴板里是文件或图片 → 当附件；否则当普通文字粘贴（让输入框自己贴） */
    if (clip_has_attachment()) {
      paste_as_attachment();
      return RET_STOP;
    }
    if (platform_env_get_bool("PIGUI_KEYDEBUG")) {
      const char* t = clip_board_get_text();
      log_debug("piGui: 剪贴板文本（AWTK 读到）=%s\n", t == NULL ? "(null)" : t);
    }
    return RET_OK;
  }
  return RET_OK;
}

static ret_t on_btn_model(void* ctx, event_t* e) {
  int32_t i;
  (void)ctx;
  (void)e;
  if (a.n_models <= 0) {
    cmd_get_models();
    add_system_item(TR("Model list not ready yet; try again in a moment"));
    return RET_OK;
  }
  {
    char** items = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)a.n_models);
    if (items == NULL) return RET_OK;
    for (i = 0; i < a.n_models; i++) items[i] = a.models[i].label;
    dropdown_show(a.cb_model, items, a.n_models, PICK_MODEL, a.model_label);
    TKMEM_FREE(items);
  }
  return RET_OK;
}

static ret_t on_btn_thinking(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (a.n_levels <= 0) {
    cmd_get_thinking_levels();
    add_system_item(TR("This model has no thinking levels"));
    return RET_OK;
  }
  dropdown_show(a.cb_thinking, a.levels, a.n_levels, PICK_THINKING, a.thinking_level);
  return RET_OK;
}

static ret_t on_btn_stop(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  stop_run();
  return RET_OK;
}

static ret_t on_filter_changed(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  mark_sidebar_dirty();
  return RET_OK;
}

