/* 扩展提问卡片、RPC 命令、内容解析、事件处理与 i18n */
/* ------------------------------------------------ 扩展提问（聊天区里的卡片）
 *
 * 扩展用 ctx.ui.select / confirm / input / editor 问人时要回一个 extension_ui_response。
 * 以前是弹模态窗：挡住正在看的聊天、select 只能点固定选项、键盘还打不进去。
 * 现在改成往聊天区最后插一张“提问卡片”（IT_QUESTION）：选项是卡片上的 chip，
 * 也可以直接在底部输入框打字回车当答案（select 也能回自由文本——协议里 select 的
 * value 就是任意字符串）。应答要发回“提问的那个 pi 进程”（后台会话也会问）。
 */
#define MAX_PENDING_Q 8

typedef enum _q_state_t { Q_FREE = 0, Q_PENDING, Q_ANSWERED, Q_CANCELLED } q_state_t;

typedef struct _pending_q {
  char id[80];
  pi_t* pi;
  char method[16]; /* select | confirm | input | editor */
  char* title;
  char* body;    /* confirm 的正文 / input 的 placeholder / editor 的 prefill */
  char* options; /* select 选项：JSON 数组文本 */
  q_state_t state;
} pending_q_t;

static pending_q_t s_q[MAX_PENDING_Q];
static int32_t s_q_n = 0;

static void respond_ui_to(pi_t* pi, cJSON* resp) {
  if (resp == NULL) return;
  if (pi == NULL) pi = a.pi;
  if (pi == NULL) {
    cJSON_Delete(resp);
    return;
  }
  pi_send(pi, resp, NULL);
}

static void respond_value_to(pi_t* pi, const char* id, const char* value) {
  cJSON* r = cJSON_CreateObject();
  if (r == NULL) return;
  cJSON_AddStringToObject(r, "type", "extension_ui_response");
  cJSON_AddStringToObject(r, "id", id == NULL ? "" : id);
  if (value == NULL) {
    cJSON_AddBoolToObject(r, "cancelled", 1);
  } else {
    cJSON_AddStringToObject(r, "value", value);
  }
  respond_ui_to(pi, r);
}

static void respond_confirmed_to(pi_t* pi, const char* id, bool_t confirmed) {
  cJSON* r = cJSON_CreateObject();
  if (r == NULL) return;
  cJSON_AddStringToObject(r, "type", "extension_ui_response");
  cJSON_AddStringToObject(r, "id", id == NULL ? "" : id);
  if (confirmed) {
    cJSON_AddBoolToObject(r, "confirmed", 1);
  } else {
    cJSON_AddBoolToObject(r, "cancelled", 1);
  }
  respond_ui_to(pi, r);
}

static pending_q_t* q_find(const char* id) {
  int32_t i;
  if (id == NULL || id[0] == '\0') return NULL;
  for (i = 0; i < s_q_n; i++) {
    if (s_q[i].state == Q_PENDING && tk_str_eq(s_q[i].id, id)) return s_q + i;
  }
  return NULL;
}

static item_t* q_add_card(pending_q_t* q) {
  item_t* it;
  if (q == NULL) return NULL;
  it = tr_append(&(a.tr), IT_QUESTION, q->id);
  if (it == NULL) return NULL;
  it->tool = xstrdup(q->method);
  sb_set(&(it->text), q->title == NULL ? TR("Question") : q->title);
  if (q->body != NULL) sb_set(&(it->meta), q->body);
  if (q->options != NULL) sb_set(&(it->args), q->options);
  it->status = ST_RUNNING;
  it->settled = FALSE;
  it->start_ms = now_ms();
  it->dirty = TRUE;
  mark_chat_dirty();
  return it;
}

/* 槽位收尾：释放字符串并把槽位标成空闲，下次提问可复用。
   以前只改 state、s_q_n 一直涨，第 9 次提问起就全部被直接取消，字符串也一直漏。 */
static void q_release(pending_q_t* q) {
  if (q == NULL) return;
  TKMEM_FREE(q->title);
  TKMEM_FREE(q->body);
  TKMEM_FREE(q->options);
  memset(q, 0, sizeof(*q));
  q->state = Q_FREE;
}

/* 收到扩展的提问：登记 + 插卡片（不再弹窗） */
static void q_ask(pi_t* pi, const char* id, const char* method, const char* title,
                  const char* body, const char* options_json) {
  pending_q_t* q = NULL;
  int32_t i;
  if (id == NULL || method == NULL) return;
  for (i = 0; i < MAX_PENDING_Q; i++) {
    if (s_q[i].state == Q_FREE) {
      q = s_q + i;
      break;
    }
  }
  if (q == NULL) {
    /* 8 个同时未答都占满了：直接取消，总比让 pi 永远等着强 */
    if (tk_str_eq(method, "confirm"))
      respond_confirmed_to(pi, id, FALSE);
    else
      respond_value_to(pi, id, NULL);
    return;
  }
  memset(q, 0, sizeof(*q));
  copy_str(q->id, sizeof(q->id), id);
  copy_str(q->method, sizeof(q->method), method);
  q->pi = pi;
  q->title = xstrdup(title == NULL ? TR("Question") : title);
  q->body = body == NULL ? NULL : xstrdup(body);
  q->options = options_json == NULL ? NULL : xstrdup(options_json);
  q->state = Q_PENDING;
  if (s_q_n < i + 1) s_q_n = i + 1; /* 只用来遍历：高水位，可回退 */
  log_debug("piGui: 扩展提问 %s（%s）→ 聊天区卡片\n", method, id);
  q_add_card(q);
}

static void q_mark_done(pending_q_t* q, item_status_t st, const char* answer) {
  item_t* it = NULL;
  char id[sizeof(q->id)];
  if (q == NULL || q->state != Q_PENDING) return;
  copy_str(id, sizeof(id), q->id);
  it = tr_find(&(a.tr), id);
  if (it != NULL && it->type == IT_QUESTION) {
    it->status = st;
    it->settled = TRUE;
    it->end_ms = now_ms();
    if (answer != NULL) sb_set(&(it->result), answer);
    it->dirty = TRUE;
    mark_chat_dirty();
  }
  q_release(q);
  while (s_q_n > 0 && s_q[s_q_n - 1].state == Q_FREE) s_q_n--;
}

static void q_cleanup(void) {
  int32_t i;
  for (i = 0; i < s_q_n; i++) q_release(s_q + i);
  s_q_n = 0;
}

static void q_resolve_value(pending_q_t* q, const char* value) {
  if (q == NULL || q->state != Q_PENDING) return;
  respond_value_to(q->pi, q->id, value);
  q_mark_done(q, value == NULL ? ST_ABORTED : ST_DONE, value);
}

static void q_resolve_confirm(pending_q_t* q, bool_t yes) {
  if (q == NULL || q->state != Q_PENDING) return;
  respond_confirmed_to(q->pi, q->id, yes);
  q_mark_done(q, ST_DONE, yes ? TR("Yes") : TR("No"));
}

static void q_resolve_cancel(pending_q_t* q) {
  if (q == NULL || q->state != Q_PENDING) return;
  if (tk_str_eq(q->method, "confirm"))
    respond_confirmed_to(q->pi, q->id, FALSE);
  else
    respond_value_to(q->pi, q->id, NULL);
  q_mark_done(q, ST_ABORTED, NULL);
}

/* 卡片上点了一个 chip：select=选项号（-1=取消），confirm=0 确定/1 取消，input/editor=-1 取消 */
static void on_chat_question_click(item_t* it, int32_t index, const char* text) {
  pending_q_t* q = q_find(it == NULL ? NULL : it->key);
  if (q == NULL) return;
  /* 点完把焦点还给输入框：人接着打字就能直接进输入框（不用再点一下） */
  if (a.input != NULL) widget_set_focused(a.input, TRUE);
  if (tk_str_eq(q->method, "confirm")) {
    if (index == 0)
      q_resolve_confirm(q, TRUE);
    else
      q_resolve_confirm(q, FALSE);
    return;
  }
  if (index < 0) {
    q_resolve_cancel(q);
    return;
  }
  q_resolve_value(q, text == NULL ? "" : text);
}

/* 当前该由输入框回答的那个问题：只认当前前台进程（a.pi）的待答题。
   以前还会回退到“任意待答题”，于是后台会话/切走会话遗留的提问会把用户在输入框
   敲的普通消息当成答案吞掉；那些提问的卡片仍然可以点 chip 回答。 */
static pending_q_t* q_current(void) {
  int32_t i;
  if (a.pi == NULL) return NULL;
  for (i = 0; i < s_q_n; i++) {
    if (s_q[i].state == Q_PENDING && s_q[i].pi == a.pi) return s_q + i;
  }
  return NULL;
}

static bool_t text_is_yes(const char* s) {
  if (s == NULL) return FALSE;
  if (tk_str_ieq(s, "y") || tk_str_ieq(s, "yes") || tk_str_ieq(s, "ok") ||
      tk_str_ieq(s, "true") || tk_str_eq(s, "1") || tk_str_eq(s, "是") ||
      tk_str_eq(s, "好") || tk_str_eq(s, "对") || tk_str_eq(s, "确定") || tk_str_eq(s, "确认") ||
      tk_str_eq(s, "行") || tk_str_eq(s, "嗯"))
    return TRUE;
  return FALSE;
}

static bool_t text_is_no(const char* s) {
  if (s == NULL) return FALSE;
  if (tk_str_ieq(s, "n") || tk_str_ieq(s, "no") || tk_str_ieq(s, "false") ||
      tk_str_eq(s, "0") || tk_str_eq(s, "否") || tk_str_eq(s, "不") || tk_str_eq(s, "取消") ||
      tk_str_eq(s, "不行") || tk_str_eq(s, "没有"))
    return TRUE;
  return FALSE;
}

/* 输入框回车时先问这个：有待答问题就把这句话当答案用掉，不发成新 prompt。
 * 返回 0=没在用（照常发送），1=已当答案用掉（可以清输入框），2=处理了但要留着文字。 */
static int32_t q_try_answer_text(const char* text) {
  pending_q_t* q = q_current();
  if (q == NULL) return 0;
  if (tk_str_eq(q->method, "confirm")) {
    const char* t = text == NULL ? "" : text;
    char buf[64];
    int32_t n = 0;
    /* 去掉首尾空白再比 */
    while (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n') t++;
    while (*t != '\0' && n < (int32_t)sizeof(buf) - 1) buf[n++] = *t++;
    while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\t' || buf[n - 1] == '\r' || buf[n - 1] == '\n')) n--;
    buf[n] = '\0';
    if (text_is_yes(buf)) {
      q_resolve_confirm(q, TRUE);
      return 1;
    }
    if (text_is_no(buf)) {
      q_resolve_confirm(q, FALSE);
      return 1;
    }
    add_system_item(TR("Please answer yes or no (or click a button)."));
    return 2;
  }
  q_resolve_value(q, text == NULL ? "" : text);
  return 1;
}

/* 转录重建（从 pi 拉历史 / 切会话）后，把还等着答的问题卡片补回去 */
static void q_restore_cards(void) {
  int32_t i;
  for (i = 0; i < s_q_n; i++) {
    if (s_q[i].state != Q_PENDING) continue;
    if (tr_find(&(a.tr), s_q[i].id) != NULL) continue;
    q_add_card(s_q + i);
  }
}

/* 那个 pi 进程退了：它名下还等着答的题全标成已取消（不能再等一个不会回话的进程） */
static void q_cancel_for_pi(pi_t* pi) {
  int32_t i;
  if (pi == NULL) return;
  for (i = 0; i < s_q_n; i++) {
    if (s_q[i].state == Q_PENDING && s_q[i].pi == pi) q_mark_done(s_q + i, ST_ABORTED, NULL);
  }
}

static void layout_header_widgets(void);
static void empty_state_sync(void);
static char s_state_flash[256];

static void update_header(void) {
  bool_t remote = (a.session_host != NULL && a.session_host[0] != '\0') ? TRUE : FALSE;
  widget_t* header = (a.win != NULL) ? widget_lookup(a.win, "header", TRUE) : NULL;
  if (header != NULL) widget_use_style(header, remote ? "header_remote" : "header");
  if (a.lb_project != NULL) {
    widget_set_text_utf8(a.lb_project,
                         a.cwd == NULL ? TR("No session open") : dir_basename(a.cwd));
    widget_use_style(a.lb_project, remote ? "brand_remote" : "brand");
  }
  if (a.lb_session != NULL) {
    sb_t s;
    sb_init(&s);
    if (a.cwd != NULL) {
      if (remote) {
        sb_append(&s, "\xe2\x80\xba  ");
        sb_append(&s, a.session_host);
        if (a.session_name != NULL && a.session_name[0] != '\0') {
          sb_append(&s, "  \xe2\x80\xba  ");
          sb_append(&s, a.session_name);
        }
      } else if (a.session_name != NULL && a.session_name[0] != '\0') {
        sb_append(&s, "\xe2\x80\xba  ");
        sb_append(&s, a.session_name);
      }
    }
    widget_use_style(a.lb_session, "hdr_session");
    widget_set_text_utf8(a.lb_session, sb_str(&s));
    sb_free(&s);
  }
  if (a.lb_side_remote != NULL) {
    if (remote) {
      char rbuf[160];
      tk_snprintf(rbuf, sizeof(rbuf), "%s (%s)", a.session_host, TR("Remote"));
      widget_set_text_utf8(a.lb_side_remote, rbuf);
      widget_set_visible(a.lb_side_remote, TRUE);
    } else {
      widget_set_text_utf8(a.lb_side_remote, "");
      widget_set_visible(a.lb_side_remote, FALSE);
    }
  }
  if (a.lb_state != NULL) {
    sb_t st;
    const char* pstyle = "hdr_pill_off";
    sb_init(&st);
    if (s_state_flash[0] != '\0' && a.state_text != NULL &&
        tk_str_eq(a.state_text, s_state_flash)) {
      sb_append(&st, a.state_text);
      pstyle = "hdr_pill_ready";
    } else if (a.streaming) {
      sb_append(&st, "\xe2\x97\x8f ");
      sb_append(&st, TR("running"));
      pstyle = "hdr_pill_run";
    } else if (a.cwd != NULL && (a.state_ready || (a.pi != NULL && pi_is_alive(a.pi)))) {
      const char* raw = a.state_text;
      if (raw != NULL && raw[0] != '\0') {
        /* 去掉老的前缀 "· "，统一用圆点徽章风格 */
        if (strncmp(raw, "\xc2\xb7 ", 3) == 0) raw += 3;
        sb_append(&st, "\xe2\x97\x8f ");
        sb_append(&st, raw);
      } else {
        sb_append(&st, "\xe2\x97\x8f ");
        sb_append(&st, TR("ready"));
      }
      pstyle = "hdr_pill_ready";
    } else {
      sb_append(&st, "\xe2\x97\x8f ");
      sb_append(&st, TR("Not connected"));
      pstyle = "hdr_pill_off";
    }
    widget_use_style(a.lb_state, pstyle);
    widget_set_text_utf8(a.lb_state, sb_str(&st));
    sb_free(&st);
  }
  if (a.lb_usage != NULL) {
    bool_t has_u = (a.usage_text != NULL && a.usage_text[0] != '\0') ? TRUE : FALSE;
    widget_use_style(a.lb_usage, "hdr_pill");
    widget_set_text_utf8(a.lb_usage, has_u ? a.usage_text : "");
    widget_set_visible(a.lb_usage, has_u);
  }
  if (a.lb_total != NULL) {
    bool_t has_t = (a.usage_total_text != NULL && a.usage_total_text[0] != '\0') ? TRUE : FALSE;
    widget_use_style(a.lb_total, "hdr_pill");
    widget_set_text_utf8(a.lb_total, has_t ? a.usage_total_text : "");
    widget_set_visible(a.lb_total, has_t);
  }
  if (s_btnStop != NULL) {
    bool_t show_stop = (a.streaming || a.chat.waiting) ? TRUE : FALSE;
    widget_set_visible(s_btnStop, show_stop);
    widget_set_sensitive(s_btnStop, show_stop);
  }
  if (a.lb_mode != NULL) {
    sb_t s;
    sb_init(&s);
    if (a.streaming || a.chat.waiting) {
      sb_appendf(&s, a.queue_count > 0 ? TR("running · %d queued") : TR("running…"), a.queue_count);
    }
    widget_set_text_utf8(a.lb_mode, sb_str(&s));
    sb_free(&s);
  }
  layout_header_widgets();
  empty_state_sync();
}

static void set_state(const char* text) {
  TKMEM_FREE(a.state_text);
  a.state_text = xstrdup(text);
  update_header();
}

/* 状态行闪一句再回到原本那句（复制完成这类瞬时反馈用）。
 * 中间要是 pi 那边也改了状态行，就不插手了（下面这个判断就是防这个）。 */
static char s_state_saved[256];

static ret_t state_flash_tick(const timer_info_t* info) {
  (void)info;
  if (s_state_flash[0] != '\0' && a.state_text != NULL && tk_str_eq(a.state_text, s_state_flash)) {
    set_state(s_state_saved);
  }
  s_state_flash[0] = '\0';
  return RET_REMOVE;
}

static void state_flash(const char* text) {
  const char* cur = (a.state_text == NULL) ? "" : a.state_text;
  if (text == NULL) return;
  tk_strncpy_s(s_state_saved, sizeof(s_state_saved), cur, strlen(cur));
  tk_strncpy_s(s_state_flash, sizeof(s_state_flash), text, strlen(text));
  set_state(text);
  if (a.win != NULL) widget_add_timer(a.win, state_flash_tick, 1500);
}

/* ------------------------------------------------------------ 命令 */

static void cmd_get_state(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_state");
}

static void cmd_get_stats(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_session_stats");
}

static void cmd_get_models(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_available_models");
}

static void cmd_get_commands(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_commands");
}

static void cmd_get_thinking_levels(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_available_thinking_levels");
}

static void cmd_get_messages_legacy(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_messages");
}

/* 优先用 get_entries 拿完整会话入口（含压缩前的旧消息），失败/老版本 pi 再退回 get_messages。
 * get_messages 返回的是压缩后的有效模型上下文，压缩后重开会话会看不到摘要之前的历史。 */
static void cmd_get_messages(void) {
  cJSON* cmd;
  if (a.pi == NULL) return;
  cmd = cJSON_CreateObject();
  if (cmd == NULL) return;
  cJSON_AddStringToObject(cmd, "type", "get_entries");
  pi_send(a.pi, cmd, "get_entries");
}

/* ------------------------------------------------------------ 内容解析 */

static void content_to_text(cJSON* content, sb_t* out) {
  if (content == NULL) return;
  if (cJSON_IsString(content)) {
    sb_append(out, content->valuestring);
    return;
  }
  if (cJSON_IsArray(content)) {
    cJSON* item = NULL;
    bool_t first = TRUE;
    cJSON_ArrayForEach(item, content) {
      cJSON* type = JGET(item, "type");
      if (!cJSON_IsString(type)) continue;
      if (tk_str_eq(type->valuestring, "text")) {
        cJSON* t = JGET(item, "text");
        if (!first) sb_append(out, "\n\n");
        first = FALSE;
        if (cJSON_IsString(t)) sb_append(out, t->valuestring);
      } else if (tk_str_eq(type->valuestring, "image")) {
        if (!first) sb_append(out, "\n\n");
        first = FALSE;
        sb_append(out, TR("[image]"));
      }
    }
  }
}

/* ==================== 远端桌面会话图片异步拉取与本地缓存 ==================== */

#define RIMG_MAX 128

typedef struct _rimg_job_t {
  char* host_name;
  char* cwd;
  char* remote_path;
  char* local_path;
  int32_t state; /* 0=pending, 1=fetching, 2=done, 3=failed */
  bool_t notify;
} rimg_job_t;

static rimg_job_t s_rimg[RIMG_MAX];
static int32_t s_rimg_n = 0;
static tk_mutex_t* s_rimg_lock = NULL;
static tk_thread_t* s_rimg_thread = NULL;
static bool_t s_rimg_running = FALSE;
static bool_t s_rimg_stop = FALSE;

static char* rimg_cache_path(const char* host_id, const char* remote_path) {
  uint64_t h = 1469598103934665603ULL;
  const char* p;
  const char* dot = NULL;
  const char* ext = ".png";
  char* dir = NULL;
  char* sub = NULL;
  char* out = NULL;
  if (host_id == NULL || remote_path == NULL) return NULL;
  for (p = host_id; *p != '\0'; p++) {
    h ^= (uint8_t)*p;
    h *= 1099511628211ULL;
  }
  h ^= (uint8_t)'|';
  h *= 1099511628211ULL;
  for (p = remote_path; *p != '\0'; p++) {
    if (*p == '.') dot = p;
    h ^= (uint8_t)*p;
    h *= 1099511628211ULL;
  }
  if (dot != NULL && strlen(dot) <= 5) ext = dot;
  dir = app_state_dir();
  sub = path_join(dir, "images");
  path_ensure_dir(dir);
  path_ensure_dir(sub);
  out = xstrdupf("%s/rimg-%016llx%s", sub, (unsigned long long)h, ext);
  TKMEM_FREE(dir);
  TKMEM_FREE(sub);
  return out;
}

static void* rimg_worker(void* args) {
  (void)args;
  for (;;) {
    int32_t pick = -1;
    char* host_name = NULL;
    char* cwd = NULL;
    char* rpath = NULL;
    char* lpath = NULL;
    const remote_host_t* h;
    remote_host_t hcopy;
    bool_t ok = FALSE;
    memset(&hcopy, 0, sizeof(hcopy));

    if (s_rimg_lock != NULL) tk_mutex_lock(s_rimg_lock);
    if (!s_rimg_stop) {
      int32_t i;
      for (i = 0; i < s_rimg_n; i++) {
        if (s_rimg[i].state == 0) {
          s_rimg[i].state = 1;
          pick = i;
          host_name = xstrdup(s_rimg[i].host_name);
          cwd = s_rimg[i].cwd != NULL ? xstrdup(s_rimg[i].cwd) : NULL;
          rpath = xstrdup(s_rimg[i].remote_path);
          lpath = xstrdup(s_rimg[i].local_path);
          break;
        }
      }
    }
    if (pick < 0) {
      s_rimg_running = FALSE;
      if (s_rimg_lock != NULL) tk_mutex_unlock(s_rimg_lock);
      break;
    }
    if (s_rimg_lock != NULL) tk_mutex_unlock(s_rimg_lock);

    h = remote_host_find(host_name);
    if (h != NULL) {
      hcopy.name = xstrdup(h->name);
      hcopy.host = xstrdup(h->host);
      hcopy.port = h->port;
      hcopy.token = xstrdup(h->token);
      {
        uint8_t* bytes = NULL;
        int32_t blen = 0;
        char* mime = NULL;
        char* err = NULL;
        if (remote_read_image(&hcopy, cwd, rpath, &bytes, &blen, &mime, &err) && bytes != NULL &&
            blen > 0) {
          if (write_file_all(lpath, (const char*)bytes, (size_t)blen)) ok = TRUE;
        }
        TKMEM_FREE(bytes);
        TKMEM_FREE(mime);
        TKMEM_FREE(err);
      }
      TKMEM_FREE(hcopy.name);
      TKMEM_FREE(hcopy.host);
      TKMEM_FREE(hcopy.token);
    }

    if (s_rimg_lock != NULL) tk_mutex_lock(s_rimg_lock);
    if (pick >= 0 && pick < s_rimg_n) {
      s_rimg[pick].state = ok ? 2 : 3;
      if (ok) s_rimg[pick].notify = TRUE;
    }
    if (s_rimg_lock != NULL) tk_mutex_unlock(s_rimg_lock);

    TKMEM_FREE(host_name);
    TKMEM_FREE(cwd);
    TKMEM_FREE(rpath);
    TKMEM_FREE(lpath);
  }
  return NULL;
}

static void rimg_enqueue(const char* host_id, const char* cwd, const char* remote_path,
                         const char* local_path) {
  int32_t i;
  bool_t start_thread = FALSE;
  if (host_id == NULL || remote_path == NULL || local_path == NULL) return;
  if (s_rimg_lock == NULL) s_rimg_lock = tk_mutex_create();
  if (s_rimg_lock == NULL) return;
  tk_mutex_lock(s_rimg_lock);
  for (i = 0; i < s_rimg_n; i++) {
    if (tk_str_eq(s_rimg[i].local_path, local_path)) {
      tk_mutex_unlock(s_rimg_lock);
      return;
    }
  }
  if (s_rimg_n < RIMG_MAX) {
    s_rimg[s_rimg_n].host_name = xstrdup(host_id);
    s_rimg[s_rimg_n].cwd = cwd != NULL ? xstrdup(cwd) : NULL;
    s_rimg[s_rimg_n].remote_path = xstrdup(remote_path);
    s_rimg[s_rimg_n].local_path = xstrdup(local_path);
    s_rimg[s_rimg_n].state = 0;
    s_rimg[s_rimg_n].notify = FALSE;
    s_rimg_n++;
    if (!s_rimg_running && !s_rimg_stop) {
      s_rimg_running = TRUE;
      start_thread = TRUE;
    }
  }
  tk_mutex_unlock(s_rimg_lock);

  if (start_thread) {
    if (s_rimg_thread != NULL) {
      tk_thread_join(s_rimg_thread);
      tk_thread_destroy(s_rimg_thread);
      s_rimg_thread = NULL;
    }
    s_rimg_thread = tk_thread_create(rimg_worker, NULL);
    if (s_rimg_thread == NULL || tk_thread_start(s_rimg_thread) != RET_OK) {
      if (s_rimg_thread != NULL) tk_thread_destroy(s_rimg_thread);
      s_rimg_thread = NULL;
      tk_mutex_lock(s_rimg_lock);
      s_rimg_running = FALSE;
      tk_mutex_unlock(s_rimg_lock);
    }
  }
}

static void remote_img_poll(void) {
  bool_t any = FALSE;
  int32_t i, j;
  if (s_rimg_lock == NULL || s_rimg_n == 0) return;
  tk_mutex_lock(s_rimg_lock);
  for (i = 0; i < s_rimg_n; i++) {
    if (!s_rimg[i].notify) continue;
    s_rimg[i].notify = FALSE;
    for (j = 0; j < a.tr.n; j++) {
      item_t* it = a.tr.v[j];
      if (it != NULL && img_list_has(&(it->images), s_rimg[i].local_path)) {
        it->dirty = TRUE;
        any = TRUE;
      }
    }
  }
  tk_mutex_unlock(s_rimg_lock);
  if (any) {
    chat_layout(&(a.chat));
    if (a.sv_chat != NULL) sv_sync_bar(a.sv_chat, a.chat.total_h);
  }
}

static void remote_img_shutdown(void) {
  int32_t i;
  if (s_rimg_lock != NULL) {
    tk_mutex_lock(s_rimg_lock);
    s_rimg_stop = TRUE;
    tk_mutex_unlock(s_rimg_lock);
  }
  if (s_rimg_thread != NULL) {
    tk_thread_join(s_rimg_thread);
    tk_thread_destroy(s_rimg_thread);
    s_rimg_thread = NULL;
  }
  for (i = 0; i < s_rimg_n; i++) {
    TKMEM_FREE(s_rimg[i].host_name);
    TKMEM_FREE(s_rimg[i].cwd);
    TKMEM_FREE(s_rimg[i].remote_path);
    TKMEM_FREE(s_rimg[i].local_path);
  }
  s_rimg_n = 0;
  s_rimg_running = FALSE;
  s_rimg_stop = FALSE;
  if (s_rimg_lock != NULL) {
    tk_mutex_destroy(s_rimg_lock);
    s_rimg_lock = NULL;
  }
}

/* 把一条消息/工具结果里带的图片（文本里的图片路径 + base64 image block）收进 it->images。
   本机会话按本地文件是否存在收集；远端会话按路径异步经加密连接拉取到本地缓存，
   拉回后自动刷新缩略图并支持原生看图器点开。 */
static void item_set_images(item_t* it, cJSON* content) {
  if (it == NULL) return;
  sb_clear(&(it->images));
  if (content == NULL) return;
  if (a.session_host == NULL || a.session_host[0] == '\0') {
    img_collect_from_content(content, a.cwd, &(it->images));
    return;
  }
  {
    sb_t raw;
    size_t i = 0;
    sb_init(&raw);
    img_collect_from_content_ex(content, a.cwd, &raw, FALSE);
    while (i < raw.len && raw.p != NULL) {
      size_t start = i;
      char* p;
      while (i < raw.len && raw.p[i] != '\n') i++;
      p = xstrndup(raw.p + start, i - start);
      if (i < raw.len) i++;
      if (p != NULL && p[0] != '\0') {
        if (path_exists(p)) {
          if (!img_list_has(&(it->images), p)) {
            if (it->images.len > 0) sb_append_char(&(it->images), '\n');
            sb_append(&(it->images), p);
          }
        } else {
          char* lpath = rimg_cache_path(a.session_host, p);
          if (lpath != NULL) {
            if (!img_list_has(&(it->images), lpath)) {
              if (it->images.len > 0) sb_append_char(&(it->images), '\n');
              sb_append(&(it->images), lpath);
            }
            if (!path_exists(lpath)) {
              rimg_enqueue(a.session_host, a.cwd, p, lpath);
            }
            TKMEM_FREE(lpath);
          }
        }
      }
      TKMEM_FREE(p);
    }
    sb_free(&raw);
  }
}

static void content_to_thinking(cJSON* content, sb_t* out) {
  if (!cJSON_IsArray(content)) return;
  {
    cJSON* item = NULL;
    cJSON_ArrayForEach(item, content) {
      cJSON* type = JGET(item, "type");
      if (cJSON_IsString(type) && tk_str_eq(type->valuestring, "thinking")) {
        cJSON* t = JGET(item, "thinking");
        if (cJSON_IsString(t)) {
          if (out->len > 0) sb_append(out, "\n\n");
          sb_append(out, t->valuestring);
        }
      }
    }
  }
}

static void one_line(char* out, size_t size, const char* text) {
  size_t i = 0;
  size_t o = 0;
  if (text == NULL) {
    *out = '\0';
    return;
  }
  for (; text[i] != '\0' && o + 1 < size; i++) {
    if (text[i] == '\n' || text[i] == '\r') break;
    out[o++] = text[i];
  }
  if (text[i] != '\0' && o + 4 < size) {
    /* 按字节截容易把 UTF-8 半个字切下来（后面会变成乱码），先修边界 */
    o = utf8_trim_partial(out, o);
    out[o++] = ' ';
    out[o++] = '\xe2';
    out[o++] = '\x80';
    out[o++] = '\xa6';
    out[o] = '\0';
  } else {
    out[utf8_trim_partial(out, o)] = '\0';
  }
}

static void summarize_args(const char* tool, cJSON* args, sb_t* meta) {
  const char* keys[] = {"command", "path", "file_path", "pattern", "query", "url", "prompt"};
  uint32_t i;
  if (args == NULL) return;
  for (i = 0; i < ARRAY_SIZE(keys); i++) {
    cJSON* v = JGET(args, keys[i]);
    if (cJSON_IsString(v) && v->valuestring != NULL) {
      char line[180];
      one_line(line, sizeof(line), v->valuestring);
      sb_append(meta, line);
      return;
    }
  }
  {
    char* text = cJSON_PrintUnformatted(args);
    if (text != NULL) {
      char line[180];
      one_line(line, sizeof(line), text);
      sb_append(meta, line);
      TKMEM_FREE(text);
    }
  }
  (void)tool;
}

/* ------------------------------------------------------------ 事件处理 */

static void models_free(void) {
  int32_t i;
  for (i = 0; i < a.n_models; i++) {
    TKMEM_FREE(a.models[i].label);
    TKMEM_FREE(a.models[i].provider);
    TKMEM_FREE(a.models[i].id);
  }
  a.n_models = 0;
}

static void levels_free(void) {
  int32_t i;
  for (i = 0; i < a.n_levels; i++) TKMEM_FREE(a.levels[i]);
  a.n_levels = 0;
}

/* 选择弹窗（模型 / 思考等级 / 扩展 select） */

typedef enum _pick_kind_t {
  PICK_MODEL = 0,
  PICK_THINKING = 1,
  PICK_EXT = 2,
  PICK_LANG = 3,
  PICK_ROW_MENU = 4 /* 侧栏右键菜单（项少、不需要过滤框） */
} pick_kind_t;

typedef struct _pick_ctx_t {
  pick_kind_t kind;
  char ext_id[80];
  char* text;
} pick_ctx_t;

#define MAX_PICK_CTX 600
static pick_ctx_t* s_pick_ctx[MAX_PICK_CTX];
static int32_t s_pick_ctx_n = 0;
static char** s_pick_items = NULL;
static int32_t s_pick_items_n = 0;
/* picker_show 自己拷的一份 items。传进来的 items 是调用方的：扩展 select 那条路是
   show_ext_ui 里 TKMEM_FREE(items) 立刻释放（指向的字符串还是 rec 里 cJSON 的），
   以前过滤框打不进字就没进过 picker_rebuild，一过滤就读已释放内存 -> 段错。 */
static char** s_pick_owned = NULL;
static int32_t s_pick_owned_n = 0;
/* 跟 s_pick_items 一一对应的“每项自己的 ctx id”（右键菜单要用：
   同一个菜单里每一项得带不同的动作）。NULL = 全部用 s_pick_ext_id。 */
static char** s_pick_item_ids = NULL;
static pick_kind_t s_pick_kind = PICK_EXT;
static char s_pick_ext_id[80] = {0};
static widget_t* s_pick_dlg = NULL;
static widget_t* s_pick_sv = NULL;
static widget_t* s_pick_filter = NULL;

static pick_ctx_t* pick_ctx_new(pick_kind_t kind, const char* id, const char* text) {
  pick_ctx_t* c = NULL;
  if (s_pick_ctx_n >= MAX_PICK_CTX) return NULL;
  c = (pick_ctx_t*)TKMEM_ALLOC(sizeof(pick_ctx_t));
  if (c == NULL) return NULL;
  memset(c, 0, sizeof(pick_ctx_t));
  c->kind = kind;
  copy_str(c->ext_id, sizeof(c->ext_id), id);
  c->text = xstrdup(text == NULL ? "" : text);
  s_pick_ctx[s_pick_ctx_n++] = c;
  return c;
}

static void pick_ctxs_free(void) {
  int32_t i;
  for (i = 0; i < s_pick_ctx_n; i++) {
    TKMEM_FREE(s_pick_ctx[i]->text);
    TKMEM_FREE(s_pick_ctx[i]);
  }
  s_pick_ctx_n = 0;
}

static void pick_owned_free(void) {
  int32_t i;
  for (i = 0; i < s_pick_owned_n; i++) TKMEM_FREE(s_pick_owned[i]);
  TKMEM_FREE(s_pick_owned);
  s_pick_owned = NULL;
  s_pick_owned_n = 0;
}

static void update_model_button(void) {
  if (a.cb_model == NULL) return;
  widget_set_text_utf8(a.cb_model, a.model_label == NULL ? TR("Model") : a.model_label);
  if (a.win != NULL && a.win->w > 0) relayout_window();
}

static void update_thinking_button(void) {
  if (a.cb_thinking == NULL) return;
  widget_set_text_utf8(a.cb_thinking,
                       a.thinking_level == NULL ? TR("Thinking") : a.thinking_level);
  if (a.win != NULL && a.win->w > 0) relayout_window();
}

/* ---------------- 界面语言 ----------------
 * XML 里写的固定文案一律是英文（英文就是 key），窗口/弹窗刚建好时换成当前语言；
 * 代码里动态设的那些走各自的刷新函数（都是 TR(...)）。
 * 缺翻译就显示英文原文，不会出空白。 */
static ret_t i18n_tree_visit(void* ctx, const void* data) {
  char buf[512];
  widget_t* w = (widget_t*)data;
  (void)ctx;
  if (w == NULL || w->vt == NULL) return RET_OK;
  if (widget_get_text_utf8(w, buf, sizeof(buf)) == RET_OK && buf[0] != '\0') {
    const char* t = TR(buf);
    if (!tk_str_eq(t, buf)) widget_set_text_utf8(w, t);
  }
  if (tk_str_eq(w->vt->type, WIDGET_TYPE_EDIT)) {
    edit_t* ed = EDIT(w);
    if (ed->tips != NULL && ed->tips[0] != '\0') {
      const char* t = TR(ed->tips);
      if (!tk_str_eq(t, ed->tips)) edit_set_tips(w, t);
    }
  } else if (tk_str_eq(w->vt->type, WIDGET_TYPE_MLEDIT)) {
    mledit_t* me = MLEDIT(w);
    if (me->tips != NULL && me->tips[0] != '\0') {
      const char* t = TR(me->tips);
      if (!tk_str_eq(t, me->tips)) mledit_set_tips(w, t);
    }
  }
  return RET_OK;
}

static void i18n_apply_tree(widget_t* root) {
  if (root != NULL) widget_foreach(root, i18n_tree_visit, NULL);
}

/* 左侧竖栏 + 侧栏树 + 搜索框 + 空态：统一使用单色线框矢量图标（vgcanvas），
 * 摆脱彩色 emoji 的杂乱色块，在 100%~200% DPI 下均保持锐利边缘。 */
enum {
  ICON_RAIL_FOLDER = 1,
  ICON_RAIL_REFRESH = 2,
  ICON_RAIL_GLOBE = 3,
  ICON_RAIL_MONITOR = 4,
  ICON_RAIL_INFO = 5,
  ICON_FILTER_SEARCH = 6,
  ICON_SIDE_FOLDER = 7,
  ICON_SIDE_SERVER = 8,
  ICON_EMPTY_FOLDER = 9,
  ICON_CHIP_MODEL = 10,
  ICON_CHIP_CLIP = 11,
  ICON_BTN_SEND = 12,
};

static int32_t s_spinner_frame = 0;

static void draw_vector_icon(canvas_t* c, int32_t kind, float_t cx, float_t cy, float_t sz,
                             color_t col, float_t lw) {
  vgcanvas_t* vg = (c != NULL) ? canvas_get_vgcanvas(c) : NULL;
  float_t h = sz * 0.5f;
  if (vg == NULL) return;
  vgcanvas_save(vg);
  vgcanvas_translate(vg, (float_t)c->ox, (float_t)c->oy);
  vgcanvas_set_antialias(vg, TRUE);
  vgcanvas_set_stroke_color(vg, col);
  vgcanvas_set_fill_color(vg, col);
  vgcanvas_set_line_width(vg, lw);
  vgcanvas_set_line_cap(vg, "round");
  vgcanvas_set_line_join(vg, "round");

  switch (kind) {
    case ICON_RAIL_FOLDER:
    case ICON_SIDE_FOLDER: {
      float_t x0 = cx - h * 0.92f, x1 = cx + h * 0.92f;
      float_t y0 = cy - h * 0.72f, y1 = cy + h * 0.72f;
      float_t tab_x = cx - h * 0.12f;
      float_t tab_y = cy - h * 0.36f;
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, x0, y0 + h * 0.18f);
      vgcanvas_line_to(vg, x0, y1 - h * 0.12f);
      vgcanvas_line_to(vg, x1, y1 - h * 0.12f);
      vgcanvas_line_to(vg, x1, tab_y);
      vgcanvas_line_to(vg, tab_x, tab_y);
      vgcanvas_line_to(vg, tab_x - h * 0.24f, y0);
      vgcanvas_line_to(vg, x0 + h * 0.12f, y0);
      vgcanvas_close_path(vg);
      vgcanvas_stroke(vg);
      break;
    }
    case ICON_RAIL_REFRESH: {
      float_t r = h * 0.78f;
      /* 上半弧 + 右上箭头 */
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx, cy, r, -2.55f, -0.35f, FALSE);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx + r * 0.96f, cy - r * 0.80f);
      vgcanvas_line_to(vg, cx + r * 0.94f, cy - r * 0.28f);
      vgcanvas_line_to(vg, cx + r * 0.44f, cy - r * 0.32f);
      vgcanvas_stroke(vg);
      /* 下半弧 + 左下箭头 */
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx, cy, r, 0.58f, 2.78f, FALSE);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx - r * 0.96f, cy + r * 0.80f);
      vgcanvas_line_to(vg, cx - r * 0.94f, cy + r * 0.28f);
      vgcanvas_line_to(vg, cx - r * 0.44f, cy + r * 0.32f);
      vgcanvas_stroke(vg);
      break;
    }
    case ICON_RAIL_GLOBE: {
      float_t r = h * 0.84f;
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx, cy, r, 0.0f, 6.283185f, FALSE);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx - r, cy);
      vgcanvas_line_to(vg, cx + r, cy);
      vgcanvas_move_to(vg, cx, cy - r);
      vgcanvas_line_to(vg, cx, cy + r);
      vgcanvas_stroke(vg);
      /* 两侧经线弧 */
      vgcanvas_begin_path(vg);
      vgcanvas_ellipse(vg, cx, cy, r * 0.48f, r);
      vgcanvas_stroke(vg);
      break;
    }
    case ICON_RAIL_MONITOR: {
      float_t rw = sz * 0.88f, rh = sz * 0.58f;
      float_t x0 = cx - rw * 0.5f, y0 = cy - h * 0.72f;
      vgcanvas_begin_path(vg);
      vgcanvas_rounded_rect(vg, x0, y0, rw, rh, 2.0f);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx, y0 + rh);
      vgcanvas_line_to(vg, cx, cy + h * 0.76f);
      vgcanvas_move_to(vg, cx - h * 0.46f, cy + h * 0.76f);
      vgcanvas_line_to(vg, cx + h * 0.46f, cy + h * 0.76f);
      vgcanvas_stroke(vg);
      break;
    }
    case ICON_RAIL_INFO: {
      float_t r = h * 0.84f;
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx, cy, r, 0.0f, 6.283185f, FALSE);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx, cy - h * 0.08f);
      vgcanvas_line_to(vg, cx, cy + h * 0.42f);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx, cy - h * 0.36f, tk_max(1.0f, lw * 0.65f), 0.0f, 6.283185f, FALSE);
      vgcanvas_fill(vg);
      break;
    }
    case ICON_FILTER_SEARCH: {
      float_t r = h * 0.62f;
      float_t ox = cx - h * 0.14f, oy = cy - h * 0.14f;
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, ox, oy, r, 0.0f, 6.283185f, FALSE);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, ox + r * 0.72f, oy + r * 0.72f);
      vgcanvas_line_to(vg, cx + h * 0.78f, cy + h * 0.78f);
      vgcanvas_stroke(vg);
      break;
    }
    case ICON_SIDE_SERVER: {
      /* 双层机架服务器线框图标（远端主机标志） */
      float_t rw = sz * 0.86f, rh = sz * 0.36f;
      float_t x0 = cx - rw * 0.5f;
      float_t y0 = cy - rh - sz * 0.06f;
      float_t y1 = cy + sz * 0.06f;
      vgcanvas_begin_path(vg);
      vgcanvas_rounded_rect(vg, x0, y0, rw, rh, 1.8f);
      vgcanvas_rounded_rect(vg, x0, y1, rw, rh, 1.8f);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, x0 + rw * 0.24f, y0 + rh * 0.5f, tk_max(0.9f, lw * 0.55f), 0.0f, 6.283185f, FALSE);
      vgcanvas_arc(vg, x0 + rw * 0.24f, y1 + rh * 0.5f, tk_max(0.9f, lw * 0.55f), 0.0f, 6.283185f, FALSE);
      vgcanvas_fill(vg);
      break;
    }
    case ICON_EMPTY_FOLDER: {
      /* 空态居中大号文件夹+分支节点图标 */
      float_t x0 = cx - h * 0.90f, x1 = cx + h * 0.90f;
      float_t y0 = cy - h * 0.72f, y1 = cy + h * 0.68f;
      float_t tab_x = cx - h * 0.08f;
      float_t tab_y = cy - h * 0.34f;
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, x0, y0 + h * 0.14f);
      vgcanvas_line_to(vg, x0, y1);
      vgcanvas_line_to(vg, x1, y1);
      vgcanvas_line_to(vg, x1, tab_y);
      vgcanvas_line_to(vg, tab_x, tab_y);
      vgcanvas_line_to(vg, tab_x - h * 0.24f, y0);
      vgcanvas_line_to(vg, x0 + h * 0.12f, y0);
      vgcanvas_close_path(vg);
      vgcanvas_stroke(vg);
      /* 内部右下角节点分支示意 */
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx - h * 0.18f, cy + h * 0.18f);
      vgcanvas_line_to(vg, cx + h * 0.34f, cy - h * 0.04f);
      vgcanvas_move_to(vg, cx - h * 0.18f, cy + h * 0.18f);
      vgcanvas_line_to(vg, cx + h * 0.34f, cy + h * 0.36f);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx - h * 0.22f, cy + h * 0.18f, lw * 1.15f, 0.0f, 6.283185f, FALSE);
      vgcanvas_arc(vg, cx + h * 0.38f, cy - h * 0.05f, lw * 1.15f, 0.0f, 6.283185f, FALSE);
      vgcanvas_arc(vg, cx + h * 0.38f, cy + h * 0.37f, lw * 1.15f, 0.0f, 6.283185f, FALSE);
      vgcanvas_fill(vg);
      break;
    }
    case ICON_CHIP_MODEL: {
      /* 交叉椭圆原子/模型图标 */
      float_t rx = h * 0.88f, ry = h * 0.38f;
      vgcanvas_save(vg);
      vgcanvas_translate(vg, cx, cy);
      vgcanvas_rotate(vg, 0.58f);
      vgcanvas_begin_path(vg);
      vgcanvas_ellipse(vg, 0.0f, 0.0f, rx, ry);
      vgcanvas_stroke(vg);
      vgcanvas_rotate(vg, -1.16f);
      vgcanvas_begin_path(vg);
      vgcanvas_ellipse(vg, 0.0f, 0.0f, rx, ry);
      vgcanvas_stroke(vg);
      vgcanvas_restore(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx, cy, tk_max(1.0f, lw * 0.7f), 0.0f, 6.283185f, FALSE);
      vgcanvas_fill(vg);
      break;
    }
    case ICON_CHIP_CLIP: {
      /* 简洁回形针图标 */
      float_t r = h * 0.34f;
      vgcanvas_save(vg);
      vgcanvas_translate(vg, cx, cy);
      vgcanvas_rotate(vg, -0.78f);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, -h * 0.55f, -r);
      vgcanvas_line_to(vg, h * 0.45f, -r);
      vgcanvas_arc(vg, h * 0.45f, 0.0f, r, -1.5708f, 1.5708f, FALSE);
      vgcanvas_line_to(vg, -h * 0.35f, r);
      vgcanvas_arc(vg, -h * 0.35f, r * 0.35f, r * 0.65f, 1.5708f, 4.7124f, FALSE);
      vgcanvas_line_to(vg, h * 0.25f, -r * 0.3f);
      vgcanvas_stroke(vg);
      vgcanvas_restore(vg);
      break;
    }
    case ICON_BTN_SEND: {
      /* 简洁纸飞机发送图标 */
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx - h * 0.85f, cy - h * 0.62f);
      vgcanvas_line_to(vg, cx + h * 0.90f, cy);
      vgcanvas_line_to(vg, cx - h * 0.85f, cy + h * 0.62f);
      vgcanvas_line_to(vg, cx - h * 0.48f, cy);
      vgcanvas_close_path(vg);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx - h * 0.48f, cy);
      vgcanvas_line_to(vg, cx + h * 0.25f, cy);
      vgcanvas_stroke(vg);
      break;
    }
    default:
      break;
  }
  vgcanvas_restore(vg);
}

static ret_t on_rail_icon_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  int32_t kind = (int32_t)(intptr_t)ctx;
  if (pe == NULL || pe->c == NULL || w == NULL) return RET_OK;
  {
    bool_t hot = (w->state != NULL && (tk_str_eq(w->state, WIDGET_STATE_OVER) ||
                                       tk_str_eq(w->state, WIDGET_STATE_PRESSED)));
    color_t col = hot ? color_init(0xF0, 0xF6, 0xFC, 0xFF) : color_init(0x8B, 0x94, 0x9E, 0xFF);
    float_t sz = (float_t)SC(18);
    float_t lw = tk_max(1.3f, 1.55f * app_scale());
    draw_vector_icon(pe->c, kind, (float_t)w->w * 0.5f, (float_t)w->h * 0.5f, sz, col, lw);
  }
  return RET_OK;
}

static ret_t on_filter_icon_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  (void)ctx;
  if (pe == NULL || pe->c == NULL || w == NULL) return RET_OK;
  draw_vector_icon(pe->c, ICON_FILTER_SEARCH, (float_t)SC(15), (float_t)w->h * 0.5f,
                   (float_t)SC(13), color_init(0x6E, 0x76, 0x81, 0xFF),
                   tk_max(1.2f, 1.35f * app_scale()));
  return RET_OK;
}

static ret_t on_side_folder_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  bool_t open = ((intptr_t)ctx != 0) ? TRUE : FALSE;
  if (pe == NULL || pe->c == NULL || w == NULL) return RET_OK;
  draw_vector_icon(pe->c, ICON_SIDE_FOLDER, (float_t)w->w * 0.5f, (float_t)w->h * 0.5f,
                   (float_t)SC(13),
                   open ? color_init(0xC9, 0xD1, 0xD9, 0xFF) : color_init(0x7D, 0x85, 0x90, 0xFF),
                   tk_max(1.1f, 1.25f * app_scale()));
  return RET_OK;
}

static ret_t on_side_server_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  bool_t offline = ((intptr_t)ctx != 0) ? TRUE : FALSE;
  if (pe == NULL || pe->c == NULL || w == NULL) return RET_OK;
  draw_vector_icon(pe->c, ICON_SIDE_SERVER, (float_t)w->w * 0.5f, (float_t)w->h * 0.5f,
                   (float_t)SC(14),
                   offline ? color_init(0xF8, 0x71, 0x71, 0xFF) : color_init(0x2D, 0xD4, 0xBF, 0xFF),
                   tk_max(1.15f, 1.3f * app_scale()));
  return RET_OK;
}

static ret_t on_empty_icon_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  (void)ctx;
  if (pe == NULL || pe->c == NULL || w == NULL) return RET_OK;
  draw_vector_icon(pe->c, ICON_EMPTY_FOLDER, (float_t)w->w * 0.5f, (float_t)w->h * 0.5f,
                   (float_t)SC(26), color_init(0x8B, 0x94, 0x9E, 0xFF),
                   tk_max(1.4f, 1.65f * app_scale()));
  return RET_OK;
}

static ret_t on_model_btn_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  vgcanvas_t* vg = (pe != NULL && pe->c != NULL) ? canvas_get_vgcanvas(pe->c) : NULL;
  (void)ctx;
  if (w == NULL || pe == NULL || pe->c == NULL || w->w < SC(56)) return RET_OK;
  {
    bool_t hot = (w->state != NULL && (tk_str_eq(w->state, WIDGET_STATE_OVER) ||
                                       tk_str_eq(w->state, WIDGET_STATE_PRESSED)));
    color_t col = hot ? color_init(0xE6, 0xED, 0xF3, 0xFF) : color_init(0x8B, 0x94, 0x9E, 0xFF);
    float_t lw = tk_max(1.1f, 1.25f * app_scale());
    draw_vector_icon(pe->c, ICON_CHIP_MODEL, (float_t)SC(14), (float_t)w->h * 0.5f,
                     (float_t)SC(12), col, lw);
    /* 右侧小下拉箭头 ⌄ */
    if (vg != NULL) {
      float_t ax = (float_t)w->w - (float_t)SC(12);
      float_t ay = (float_t)w->h * 0.5f;
      float_t d = (float_t)SC(3);
      vgcanvas_save(vg);
      vgcanvas_translate(vg, (float_t)pe->c->ox, (float_t)pe->c->oy);
      vgcanvas_set_antialias(vg, TRUE);
      vgcanvas_set_stroke_color(vg, col);
      vgcanvas_set_line_width(vg, lw);
      vgcanvas_set_line_cap(vg, "round");
      vgcanvas_set_line_join(vg, "round");
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, ax - d, ay - d * 0.5f);
      vgcanvas_line_to(vg, ax, ay + d * 0.55f);
      vgcanvas_line_to(vg, ax + d, ay - d * 0.5f);
      vgcanvas_stroke(vg);
      vgcanvas_restore(vg);
    }
  }
  return RET_OK;
}

static ret_t on_clip_btn_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  (void)ctx;
  if (w == NULL || pe == NULL || pe->c == NULL || w->w < SC(44)) return RET_OK;
  {
    bool_t hot = (w->state != NULL && (tk_str_eq(w->state, WIDGET_STATE_OVER) ||
                                       tk_str_eq(w->state, WIDGET_STATE_PRESSED)));
    color_t col = hot ? color_init(0xE6, 0xED, 0xF3, 0xFF) : color_init(0x8B, 0x94, 0x9E, 0xFF);
    draw_vector_icon(pe->c, ICON_CHIP_CLIP, (float_t)SC(14), (float_t)w->h * 0.5f,
                     (float_t)SC(12), col, tk_max(1.1f, 1.25f * app_scale()));
  }
  return RET_OK;
}

static ret_t on_send_btn_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  (void)ctx;
  if (w == NULL || pe == NULL || pe->c == NULL || w->w < SC(56)) return RET_OK;
  draw_vector_icon(pe->c, ICON_BTN_SEND, (float_t)SC(17), (float_t)w->h * 0.5f,
                   (float_t)SC(12), color_init(0xFF, 0xFF, 0xFF, 0xFF),
                   tk_max(1.25f, 1.4f * app_scale()));
  return RET_OK;
}

static ret_t on_mode_spinner_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  vgcanvas_t* vg = (pe != NULL && pe->c != NULL) ? canvas_get_vgcanvas(pe->c) : NULL;
  (void)ctx;
  if (w == NULL || vg == NULL || !(a.streaming || a.chat.waiting)) return RET_OK;
  {
    float_t cx = (float_t)SC(9);
    float_t cy = (float_t)w->h * 0.5f;
    float_t r = (float_t)SC(6);
    float_t lw = tk_max(1.3f, 1.5f * app_scale());
    float_t a0 = (float_t)(s_spinner_frame % 12) * 0.5236f;
    vgcanvas_save(vg);
    vgcanvas_translate(vg, (float_t)pe->c->ox, (float_t)pe->c->oy);
    vgcanvas_set_antialias(vg, TRUE);
    vgcanvas_set_line_width(vg, lw);
    vgcanvas_set_line_cap(vg, "round");
    /* 底层淡圆环 */
    vgcanvas_set_stroke_color(vg, color_init(0x23, 0x30, 0x42, 0xFF));
    vgcanvas_begin_path(vg);
    vgcanvas_arc(vg, cx, cy, r, 0.0f, 6.283185f, FALSE);
    vgcanvas_stroke(vg);
    /* 青蓝色旋转弧 */
    vgcanvas_set_stroke_color(vg, color_init(0x38, 0xBD, 0xF8, 0xFF));
    vgcanvas_begin_path(vg);
    vgcanvas_arc(vg, cx, cy, r, a0, a0 + 2.2f, FALSE);
    vgcanvas_stroke(vg);
    vgcanvas_restore(vg);
  }
  return RET_OK;
}

static const struct {
  const char* name;
  int32_t kind;
} s_rail_icons[] = {
    {"btn_folder", ICON_RAIL_FOLDER},
    {"btn_refresh", ICON_RAIL_REFRESH},
    {"btn_lang", ICON_RAIL_GLOBE},
    {"btn_remote", ICON_RAIL_MONITOR},
    {"btn_about", ICON_RAIL_INFO},
};

static void rail_apply_icons(widget_t* win) {
  int32_t i = 0;
  widget_t* fl = NULL;
  if (win == NULL) return;
  for (i = 0; i < (int32_t)(sizeof(s_rail_icons) / sizeof(s_rail_icons[0])); i++) {
    widget_t* w = widget_lookup(win, s_rail_icons[i].name, TRUE);
    if (w != NULL) {
      widget_set_text_utf8(w, "");
      if (!widget_get_prop_bool(w, "pi_icon_bound", FALSE)) {
        widget_set_prop_bool(w, "pi_icon_bound", TRUE);
        widget_on(w, EVT_AFTER_PAINT, on_rail_icon_paint, (void*)(intptr_t)s_rail_icons[i].kind);
      }
    }
  }
  fl = widget_lookup(win, "filter", TRUE);
  if (fl != NULL && !widget_get_prop_bool(fl, "pi_icon_bound", FALSE)) {
    widget_set_prop_bool(fl, "pi_icon_bound", TRUE);
    widget_on(fl, EVT_AFTER_PAINT, on_filter_icon_paint, NULL);
  }
  {
    widget_t* wm = widget_lookup(win, "model", TRUE);
    widget_t* wc = widget_lookup(win, "btn_clip", TRUE);
    widget_t* ws = widget_lookup(win, "btn_send", TRUE);
    widget_t* wmd = widget_lookup(win, "lb_mode", TRUE);
    if (wm != NULL && !widget_get_prop_bool(wm, "pi_icon_bound", FALSE)) {
      widget_set_prop_bool(wm, "pi_icon_bound", TRUE);
      widget_on(wm, EVT_AFTER_PAINT, on_model_btn_paint, NULL);
    }
    if (wc != NULL && !widget_get_prop_bool(wc, "pi_icon_bound", FALSE)) {
      widget_set_prop_bool(wc, "pi_icon_bound", TRUE);
      widget_on(wc, EVT_AFTER_PAINT, on_clip_btn_paint, NULL);
    }
    if (ws != NULL && !widget_get_prop_bool(ws, "pi_icon_bound", FALSE)) {
      widget_set_prop_bool(ws, "pi_icon_bound", TRUE);
      widget_on(ws, EVT_AFTER_PAINT, on_send_btn_paint, NULL);
    }
    if (wmd != NULL && !widget_get_prop_bool(wmd, "pi_icon_bound", FALSE)) {
      widget_set_prop_bool(wmd, "pi_icon_bound", TRUE);
      widget_on(wmd, EVT_AFTER_PAINT, on_mode_spinner_paint, NULL);
    }
  }
}

static void rail_icon_fonts(widget_t* win) {
  (void)win;
}

/* 换语言后要重设的固定文案（名字对 main.xml）。左侧那四个是图标，不在这儿。
 * 主窗口不能重跑 i18n_apply_tree（里面的文案已经被代码换成当前语言了），所以手工点名。 */
static const struct {
  const char* name;
  const char* key;
} s_static_texts[] = {
    {"lb_side_title", "Sessions"}, {"btn_clip", "Attach"},
    {"btn_clip_x", "Clear"},      {"btn_stop", "Stop"},
    {"btn_send", "Send"},         {"lb_jump", "Back to bottom"},
};

static void i18n_refresh_ui(void) {
  int32_t i = 0;
  const int32_t n = (int32_t)(sizeof(s_static_texts) / sizeof(s_static_texts[0]));
  if (a.win == NULL) return;
  for (i = 0; i < n; i++) {
    widget_t* w = widget_lookup(a.win, s_static_texts[i].name, TRUE);
    if (w != NULL) widget_set_text_utf8(w, TR(s_static_texts[i].key));
  }
  rail_apply_icons(a.win); /* 四个竖栏图标不跟着语言变（换错了也能找到） */
  if (a.input != NULL)
    mledit_set_tips(a.input, TR("Type a message  ·  Enter sends  ·  Shift+Enter newline"));
  {
    widget_t* f = widget_lookup(a.win, "filter", TRUE);
    if (f != NULL) edit_set_tips(f, TR("Filter sessions…"));
  }
  if (s_btnSelDel != NULL) widget_set_text_utf8(s_btnSelDel, TR("Delete"));
  if (s_btnSelDone != NULL) widget_set_text_utf8(s_btnSelDone, TR("Done"));
  sel_bar_text();
  update_model_button();
  update_thinking_button();
  update_header();
  update_side_foot();
  update_attach_ui();
  relayout_window();
  refresh_sidebar_now();
  add_system_item_f(TR("Interface language switched to %s"), i18n_current_label());
}

static ret_t on_pick_item(void* ctx, event_t* e) {
  pick_ctx_t* c = (pick_ctx_t*)ctx;
  bool_t close_after = TRUE;
  (void)e;
  if (c == NULL) return RET_OK;
  switch (c->kind) {
    case PICK_MODEL: {
      int32_t i;
      for (i = 0; i < a.n_models; i++) {
        if (tk_str_eq(a.models[i].label, c->text)) {
          cJSON* cmd = cJSON_CreateObject();
          if (cmd != NULL) {
            char* req_id;
            cJSON_AddStringToObject(cmd, "type", "set_model");
            cJSON_AddStringToObject(cmd, "provider", a.models[i].provider);
            cJSON_AddStringToObject(cmd, "modelId", a.models[i].id);
            req_id = pi_send(a.pi, cmd, "setmodel");
            TKMEM_FREE(req_id);
          }
          TKMEM_FREE(a.model_label);
          a.model_label = xstrdup(a.models[i].label);
          update_model_button();
          break;
        }
      }
    } break;
    case PICK_THINKING: {
      cJSON* cmd = cJSON_CreateObject();
      if (cmd != NULL) {
        char* req_id;
        cJSON_AddStringToObject(cmd, "type", "set_thinking_level");
        cJSON_AddStringToObject(cmd, "level", c->text);
        req_id = pi_send(a.pi, cmd, "setthinking");
        TKMEM_FREE(req_id);
      }
      TKMEM_FREE(a.thinking_level);
      a.thinking_level = xstrdup(c->text);
      update_thinking_button();
    } break;
    case PICK_LANG: {
      const lang_info_t* l = i18n_lang_by_label(c->text);
      log_debug("piGui: 选语言 %s\n", c->text == NULL ? "?" : c->text);
      if (l != NULL && !tk_str_eq(l->code, i18n_lang())) {
        if (!i18n_set_and_save_lang(l->code))
          add_system_item_f(TR("Language file missing: %s"), l->code);
        else
          i18n_refresh_ui();
      }
    } break;
    case PICK_ROW_MENU: {
      char idbuf[80];
      widget_t* old_dlg = s_pick_dlg;
      tk_strncpy(idbuf, c->ext_id, sizeof(idbuf) - 1);
      idbuf[sizeof(idbuf) - 1] = '\0';
      log_debug("piGui: 右键菜单选了 %s（id=%s）\n", c->text == NULL ? "?" : c->text, idbuf);
      /* 先关旧菜单再执行动作：动作本身可能再弹新菜单/对话框（如「打开项目文件夹」），
         不能等执行完又把新弹出来的东西当成旧菜单关掉。 */
      s_pick_dlg = NULL;
      if (old_dlg != NULL) window_close(old_dlg);
      close_after = FALSE;
      row_menu_act(idbuf);
    } break;
    case PICK_EXT:
    default:
      respond_value_to(a.pi, c->ext_id, c->text);
      break;
  }
  if (close_after && s_pick_dlg != NULL) {
    window_close(s_pick_dlg);
    s_pick_dlg = NULL;
  }
  return RET_OK;
}

static void picker_rebuild(void) {
  int32_t i;
  int32_t y = 0;
  char filter[256] = {0};
  if (s_pick_sv == NULL) return;
  if (s_pick_filter != NULL) widget_get_text_utf8(s_pick_filter, filter, sizeof(filter));
  chat_destroy_rows(s_pick_sv);
  pick_ctxs_free(); /* 旧按钮连带它们的 ctx 一起消失：不释放每过滤一字就泄一批，
                       堆到 MAX_PICK_CTX 后 pick_ctx_new 返 NULL，条目点击全静默失效 */
  for (i = 0; i < s_pick_items_n; i++) {
    const char* text = s_pick_items[i];
    const char* id = s_pick_item_ids != NULL ? s_pick_item_ids[i] : s_pick_ext_id;
    if (*filter != '\0' && !str_contains_ci(text, filter)) continue;
    {
      widget_t* btn = button_create(s_pick_sv, 0, y, s_pick_sv->w, 38);
      widget_set_name(btn, "pitem"); /* 测试脚本靠这个名 + text= 认菜单项 */
      widget_use_style(btn, "plist"); /* 列表条目靠左（chip 现在是动作按钮，文字居中） */
      widget_set_text_utf8(btn, text);
      widget_on(btn, EVT_CLICK, on_pick_item, pick_ctx_new(s_pick_kind, id, text));
      y += 40;
    }
  }
  scroll_view_set_virtual_h(s_pick_sv, y + 6);
  widget_invalidate_force(s_pick_sv, NULL);
}

static ret_t on_pick_filter_changed(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  picker_rebuild();
  return RET_OK;
}

static ret_t on_pick_cancel(void* ctx, event_t* e);

/* 过滤框里的按键：Enter = 选当前过滤出来的第一项（不用摸鼠标），Esc = 取消。
 * 扩展为什么要回答的时候，键盘也能把话说完。 */
static ret_t on_pick_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  char filter[256] = {0};
  int32_t i;
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_ESCAPE) {
    on_pick_cancel(NULL, e);
    return RET_STOP;
  }
  if (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER) {
    if (s_pick_filter != NULL) widget_get_text_utf8(s_pick_filter, filter, sizeof(filter));
    for (i = 0; i < s_pick_items_n; i++) {
      const char* text = s_pick_items[i];
      const char* id = s_pick_item_ids != NULL ? s_pick_item_ids[i] : s_pick_ext_id;
      if (*filter != '\0' && !str_contains_ci(text, filter)) continue;
      on_pick_item(pick_ctx_new(s_pick_kind, id, text), e);
      return RET_STOP;
    }
  }
  return RET_OK;
}

static ret_t on_pick_cancel(void* ctx, event_t* e) {
  (void)ctx;
  if (s_pick_kind == PICK_EXT && s_pick_ext_id[0] != '\0') respond_value_to(a.pi, s_pick_ext_id, NULL);
  if (s_pick_dlg != NULL) window_close(s_pick_dlg);
  s_pick_dlg = NULL;
  (void)e;
  return RET_OK;
}

static void picker_show(const char* title, char** items, char** ids, int32_t n, pick_kind_t kind,
                        const char* ext_id) {
  widget_t* dlg = open_dialog("dlg_select");
  if (dlg == NULL) return;
  pick_ctxs_free();
  disable_im_recursive(dlg);
  s_pick_dlg = dlg;
  s_pick_kind = kind;
  s_pick_item_ids = ids;
  s_pick_sv = widget_lookup(dlg, "options", TRUE);
  if (s_pick_sv != NULL)
    widget_on(s_pick_sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, s_pick_sv);
  s_pick_filter = widget_lookup(dlg, "filter", TRUE);
  /* items 是调用方持有的（扩展 select 那条路传完就 TKMEM_FREE，字符串还是 rec 里的
     cJSON），拷一份自己用，别借指针。 */
  pick_owned_free();
  if (n > 0 && items != NULL) {
    int32_t i;
    s_pick_owned = (char**)TKMEM_ZALLOCN(char*, n);
    if (s_pick_owned != NULL) {
      for (i = 0; i < n; i++) s_pick_owned[i] = xstrdup(items[i] == NULL ? "" : items[i]);
      s_pick_owned_n = n;
    }
  }
  s_pick_items = s_pick_owned;
  s_pick_items_n = s_pick_owned == NULL ? 0 : n;
  copy_str(s_pick_ext_id, sizeof(s_pick_ext_id), ext_id);
  set_dialog_text(dlg, "lb_title", title);
  widget_on(widget_lookup(dlg, "btn_cancel", TRUE), EVT_CLICK, on_pick_cancel, NULL);
  if (s_pick_filter != NULL) {
    widget_set_text_utf8(s_pick_filter, "");
    widget_on(s_pick_filter, EVT_VALUE_CHANGED, on_pick_filter_changed, NULL);
    /* 边打边过滤：AWTK 的 edit 敲键时只发 VALUE_CHANGING，VALUE_CHANGED 要失焦才发 */
    widget_on(s_pick_filter, EVT_VALUE_CHANGING, on_pick_filter_changed, NULL);
    widget_on(s_pick_filter, EVT_KEY_DOWN, on_pick_key, NULL);
  }
  picker_rebuild();
  /* 过滤框一开就能打字（同样得自己指输入法目标，理由见 dlg_focus_edit_for_im） */
  dlg_focus_edit_for_im(dlg, "filter");
}

/* 「语言」按钮：弹一个列表，选完就换（存到 %LOCALAPPDATA%\piGui\lang.txt，下次启动照用）。
 * 列表项用该语言自己写的名字（简体中文 / English / 日本語 …）。 */
static char* s_lang_items[16];
static int32_t s_lang_items_n = 0;

static ret_t on_btn_lang(void* ctx, event_t* e) {
  int32_t i = 0;
  int32_t n = 0;
  int32_t cap = (int32_t)(sizeof(s_lang_items) / sizeof(s_lang_items[0]));
  const lang_info_t* langs = i18n_langs(&n);
  (void)ctx;
  (void)e;
  if (s_lang_items_n == 0) {
    for (i = 0; i < n && i < cap; i++) {
      s_lang_items[i] = xstrdup(i18n_lang_label(langs + i));
      if (s_lang_items[i] != NULL) s_lang_items_n = i + 1;
    }
  }
  if (s_lang_items_n <= 0) return RET_OK;
  log_debug("piGui: 按了「语言」（当前=%s）\n", i18n_lang());
  /* 标题带上当前语言代码：就算现在处在看不懂的语言里，也能认出 (de) 这种代码 */
  {
    char* title = xstrdupf(TR("Interface language (%s)"), i18n_lang());
    picker_show(title == NULL ? TR("Interface language") : title, s_lang_items, NULL,
                s_lang_items_n,
                PICK_LANG, NULL);
    TKMEM_FREE(title);
  }
  return RET_OK;
}

static void update_model_label(const char* provider, const char* id, const char* name) {
  sb_t s;
  sb_init(&s);
  sb_append(&s, provider == NULL ? "?" : provider);
  sb_append_char(&s, '/');
  sb_append(&s, id == NULL ? "?" : id);
  if (name != NULL && id != NULL && !tk_str_eq(name, id)) sb_appendf(&s, " · %s", name);
  TKMEM_FREE(a.model_label);
  a.model_label = xstrdup(sb_str(&s));
  sb_free(&s);
  update_model_button();
}

static void apply_model(cJSON* model) {
  update_model_label(jstr(model, "provider"), jstr(model, "id"), jstr(model, "name"));
}

static void on_tool_start(item_t* it, const char* tool, cJSON* args, int64_t when) {
  if (it->tool == NULL && tool != NULL) it->tool = xstrdup(tool);
  it->status = ST_RUNNING;
  it->start_ms = when;
  it->end_ms = 0;
  if (args != NULL) {
    char* text = cJSON_PrintUnformatted(args);
    if (text != NULL) {
      sb_set(&(it->args), text);
      TKMEM_FREE(text);
    }
    sb_set(&(it->meta), "");
    summarize_args(tool, args, &(it->meta));
  }
  it->dirty = TRUE;
  mark_chat_dirty();
}

static void on_tool_end(item_t* it, cJSON* result, bool_t is_error, double duration_ms) {
  if (result != NULL) {
    sb_t txt;
    cJSON* content = cJSON_IsObject(result) ? JGET(result, "content") : result;
    sb_init(&txt);
    if (cJSON_IsObject(result)) {
      content_to_text(content, &txt);
      if (txt.len == 0) {
        char* raw = cJSON_PrintUnformatted(result);
        if (raw != NULL) {
          sb_set(&txt, raw);
          TKMEM_FREE(raw);
        }
      }
    } else {
      content_to_text(content, &txt);
    }
    sb_set(&(it->result), sb_str(&txt));
    sb_free(&txt);
    item_set_images(it, content);
  }
  it->status = is_error ? ST_ERROR : ST_DONE;
  it->end_ms = it->start_ms + (int64_t)duration_ms;
  if (it->end_ms < it->start_ms) it->end_ms = now_ms();
  if (a.tr.pending > 0) a.tr.pending--;
  it->dirty = TRUE;
  mark_chat_dirty();
}

static item_t* ensure_tool_item(const char* call_id, const char* tool) {
  item_t* it = tr_find(&(a.tr), call_id);
  if (it == NULL) {
    it = add_item(IT_TOOL, call_id);
    if (it != NULL) a.tr.pending++;
  }
  if (it != NULL && it->tool == NULL && tool != NULL) it->tool = xstrdup(tool);
  return it;
}

static void blocks_reset(void) {
  int32_t i;
  for (i = 0; i < 16; i++) sb_free(&(a.blocks[i]));
  for (i = 0; i < 16; i++) sb_init(&(a.blocks[i]));
}

static void blocks_join(item_t* it) {
  int32_t i;
  sb_clear(&(it->text));
  for (i = 0; i < 16; i++) {
    if (a.blocks[i].len == 0) continue;
    if (it->text.len > 0) sb_append(&(it->text), "\n\n");
    sb_append(&(it->text), sb_str(&(a.blocks[i])));
  }
}

static void apply_assistant_message(item_t* it, cJSON* msg) {
  cJSON* content = JGET(msg, "content");
  sb_t text;
  sb_init(&text);
  content_to_text(content, &text);
  sb_set(&(it->text), sb_str(&text));
  sb_free(&text);
  item_set_images(it, content);

  if (cJSON_IsArray(content)) {
    cJSON* item = NULL;
    cJSON_ArrayForEach(item, content) {
      cJSON* type = JGET(item, "type");
      if (!cJSON_IsString(type)) continue;
      if (tk_str_eq(type->valuestring, "toolCall")) {
        const char* id = jstr(item, "id");
        const char* name = jstr(item, "name");
        item_t* tool = ensure_tool_item(id, name);
        if (tool != NULL) {
          cJSON* args = JGET(item, "arguments");
          if (args != NULL) {
            char* raw = cJSON_PrintUnformatted(args);
            if (raw != NULL) {
              sb_set(&(tool->args), raw);
              TKMEM_FREE(raw);
            }
            sb_set(&(tool->meta), "");
            summarize_args(name, args, &(tool->meta));
          }
          if (tool->status == ST_RUNNING) {
            tool->status = ST_DONE;
            if (a.tr.pending > 0) a.tr.pending--;
          }
          tool->dirty = TRUE;
        }
      } else if (tk_str_eq(type->valuestring, "thinking")) {
        sb_t th;
        sb_init(&th);
        content_to_thinking(content, &th);
        if (th.len > 0) {
          item_t* find = tr_last(&(a.tr), IT_THINKING);
          if (find == NULL || find->settled) {
            find = add_item(IT_THINKING, NULL);
          }
          if (find != NULL) {
            sb_set(&(find->text), sb_str(&th));
            find->status = ST_DONE;
            find->settled = TRUE;
            find->dirty = TRUE;
          }
        }
        sb_free(&th);
      }
    }
  }
  it->settled = TRUE;
  it->streaming = FALSE;
  it->status = ST_DONE; /* 之前只改了 settled/streaming，status 还停在 ST_RUNNING，
                           导致这次进程中实时收到的回复不显示 Fork（只有历史加载的才显示） */
  it->end_ms = now_ms();
  it->dirty = TRUE;
  mark_chat_dirty();
}

static void on_message_start(cJSON* rec) {
  cJSON* msg = JGET(rec, "message");
  const char* role = jstr(msg, "role");
  if (role == NULL) return;
  if (tk_str_eq(role, "user")) {
    /* 排队消息真正开始执行时，pi 会发 message_start(role=user)；
       即使 queue_update 早于 queued 回执到达，这里也把“已排队”提示清掉 */
    if (s_q_armed && !s_q_clear_pending) queue_undo_clear();
    item_t* it = add_item(IT_USER, NULL);
    if (it != NULL) {
      cJSON* meta = JGET(msg, "meta");
      cJSON* caller = meta == NULL ? NULL : JGET(meta, "caller");
      if (!cJSON_IsString(caller)) {
        cJSON* rmeta = JGET(rec, "meta");
        caller = rmeta == NULL ? NULL : JGET(rmeta, "caller");
      }
      if (cJSON_IsString(caller) && caller->valuestring != NULL)
        sb_append(&(it->caller), caller->valuestring);
      content_to_text(JGET(msg, "content"), &(it->text));
      item_set_images(it, JGET(msg, "content"));
      it->settled = TRUE;
    }
  } else if (tk_str_eq(role, "assistant")) {
    item_t* it = add_item(IT_ASSISTANT, NULL);
    if (it != NULL) {
      it->streaming = TRUE;
      it->status = ST_RUNNING;
      a.cur_assistant = it;
      blocks_reset();
    }
  }
}

static void on_message_update(cJSON* rec) {
  cJSON* ev = JGET(rec, "assistantMessageEvent");
  const char* type = jstr(ev, "type");
  item_t* it = a.cur_assistant;
  int32_t idx = (int32_t)jnum(ev, "contentIndex", 0);
  if (type == NULL || it == NULL) return;

  if (idx < 0 || idx >= 16) idx = 0;

  if (tk_str_eq(type, "text_start")) {
    sb_clear(&(a.blocks[idx]));
  } else if (tk_str_eq(type, "text_delta")) {
    const char* delta = jstr(ev, "delta");
    if (delta != NULL) {
      sb_append(&(a.blocks[idx]), delta);
      sb_append(&(it->text), delta);
      it->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "text_end")) {
    const char* content = jstr(ev, "content");
    if (content != NULL) {
      sb_set(&(a.blocks[idx]), content);
      blocks_join(it);
      it->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "thinking_start")) {
    item_t* th = tr_last(&(a.tr), IT_THINKING);
    if (th == NULL || th->settled) {
      th = add_item(IT_THINKING, NULL);
      if (th != NULL) {
        th->status = ST_RUNNING;
        th->start_ms = now_ms();
      }
    }
  } else if (tk_str_eq(type, "thinking_delta")) {
    const char* delta = jstr(ev, "delta");
    item_t* th = tr_last(&(a.tr), IT_THINKING);
    if (delta != NULL && th != NULL) {
      sb_append(&(th->text), delta);
      th->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "thinking_end")) {
    const char* content = jstr(ev, "content");
    item_t* th = tr_last(&(a.tr), IT_THINKING);
    if (th != NULL) {
      if (content != NULL && *content != '\0') sb_set(&(th->text), content);
      th->settled = TRUE;
      th->status = ST_DONE;
      th->end_ms = now_ms();
      th->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "toolcall_start")) {
    const char* id = jstr(ev, "id");
    const char* name = jstr(ev, "toolName");
    item_t* tool = ensure_tool_item(id, name);
    if (tool != NULL) on_tool_start(tool, name, NULL, now_ms());
  } else if (tk_str_eq(type, "toolcall_end")) {
    cJSON* call = JGET(ev, "toolCall");
    const char* id = jstr(call, "id");
    item_t* tool = id == NULL ? tr_last(&(a.tr), IT_TOOL) : ensure_tool_item(id, jstr(call, "name"));
    if (tool != NULL) {
      cJSON* args = JGET(call, "arguments");
      if (args != NULL) {
        char* raw = cJSON_PrintUnformatted(args);
        if (raw != NULL) {
          sb_set(&(tool->args), raw);
          TKMEM_FREE(raw);
        }
        sb_set(&(tool->meta), "");
        summarize_args(tool->tool, args, &(tool->meta));
      }
      tool->dirty = TRUE;
      mark_chat_dirty();
    }
  }
}

static void on_message_end(cJSON* rec) {
  cJSON* msg = JGET(rec, "message");
  const char* role = jstr(msg, "role");
  if (role == NULL) return;
  if (tk_str_eq(role, "assistant") && a.cur_assistant != NULL) {
    apply_assistant_message(a.cur_assistant, msg);
    a.cur_assistant = NULL;
  } else if (tk_str_eq(role, "user")) {
    item_t* it = tr_last(&(a.tr), IT_USER);
    if (it != NULL) {
      /* message_start 时已经填过一次，这里以最终内容为准，先清空避免重复 */
      sb_clear(&(it->text));
      content_to_text(JGET(msg, "content"), &(it->text));
      item_set_images(it, JGET(msg, "content"));
      it->settled = TRUE;
      it->dirty = TRUE;
      mark_chat_dirty();
    }
  }
}

/* 从 messages 的第 start 条开始渲染（start>0 时顶部放一条“更早”提示） */
static void render_from(cJSON* messages, int32_t start) {
  cJSON* msg = NULL;
  int32_t seen = 0;
  tr_clear(&(a.tr));
  a.cur_assistant = NULL;
  if (!cJSON_IsArray(messages)) {
    hint_new_session_add();
    return;
  }
  if (start > 0) {
    item_t* it = tr_append(&(a.tr), IT_SYSTEM, NULL);
    if (it != NULL) {
      sb_appendf(&(it->text), TR("(%d earlier messages; scroll up to load them)"), start);
      it->settled = TRUE;
    }
  }
  cJSON_ArrayForEach(msg, messages) {
    const char* role;
    if (seen++ < start) continue;
    role = jstr(msg, "role");
    if (role == NULL) continue;
    if (tk_str_eq(role, "user")) {
      item_t* it = tr_append(&(a.tr), IT_USER, NULL);
      if (it != NULL) {
        content_to_text(JGET(msg, "content"), &(it->text));
        item_set_images(it, JGET(msg, "content"));
        it->settled = TRUE;
      }
    } else if (tk_str_eq(role, "assistant")) {
      item_t* it = tr_append(&(a.tr), IT_ASSISTANT, NULL);
      if (it != NULL) apply_assistant_message(it, msg);
    } else if (tk_str_eq(role, "toolResult")) {
      const char* call_id = jstr(msg, "toolCallId");
      item_t* tool = call_id == NULL ? NULL : tr_find(&(a.tr), call_id);
      if (tool == NULL) {
        tool = tr_append(&(a.tr), IT_TOOL, call_id);
        if (tool != NULL) tool->tool = xstrdup(jstr(msg, "toolName"));
      }
      if (tool != NULL) {
        sb_t txt;
        sb_init(&txt);
        content_to_text(JGET(msg, "content"), &txt);
        sb_set(&(tool->result), sb_str(&txt));
        sb_free(&txt);
        item_set_images(tool, JGET(msg, "content"));
        tool->status = jbool(msg, "isError") ? ST_ERROR : ST_DONE;
        tool->dirty = TRUE;
      }
    } else if (tk_str_eq(role, "system")) {
      item_t* it = tr_append(&(a.tr), IT_SYSTEM, NULL);
      if (it != NULL) {
        content_to_text(JGET(msg, "content"), &(it->text));
        item_set_images(it, JGET(msg, "content"));
        it->settled = TRUE;
      }
    }
  }
  a.tr.pending = 0;
  hint_new_session_add(); /* 上面 tr_clear 把新会话提示抹了，补回来 */
  q_restore_cards();      /* 还等着答的提问卡片也补回去 */
  log_debug("piGui: 历史消息条目=%d（从第 %d 条开始）\n", a.tr.n, start);
  platform_mem_probe("历史渲染前");
  chat_rebuild(&(a.chat));
  platform_mem_probe("历史渲染后");
}

/* 留住本次 get_messages 的全部消息，先只渲染最近 MAX_LOAD_ITEMS 条；
 * 整轮折叠后若内容还不够撑满一屏且前面还有历史消息，自动多拉几批，避免“无法往上滚加载”。 */
static void load_messages(cJSON* messages) {
  if (!cJSON_IsArray(messages)) return;
  a.msgs_total = cJSON_GetArraySize(messages);
  TKMEM_FREE(a.msgs_json);
  a.msgs_json = cJSON_PrintUnformatted(messages);
  a.msg_start = a.msgs_total > MAX_LOAD_ITEMS ? (a.msgs_total - MAX_LOAD_ITEMS) : 0;
  a.chat.follow = TRUE;
  render_from(messages, a.msg_start);
  while (a.msg_start > 0 && a.sv_chat != NULL && a.sv_chat->h > 0 &&
         a.chat.total_h <= a.sv_chat->h + 40) {
    a.msg_start = a.msg_start > MAX_LOAD_ITEMS ? (a.msg_start - MAX_LOAD_ITEMS) : 0;
    render_from(messages, a.msg_start);
  }
  if (a.sv_chat != NULL) sv_sync_bar(a.sv_chat, a.chat.total_h);
}

/* 向上滚到头：再加载更早的 MAX_LOAD_ITEMS 条，并保住当前阅读位置 */
static void load_earlier(void) {
  cJSON* arr = NULL;
  widget_t* sv = a.sv_chat;
  int32_t new_start, old_total, old_off;
  if (a.msgs_json == NULL || a.msg_start <= 0) return;
  new_start = a.msg_start - MAX_LOAD_ITEMS;
  if (new_start < 0) new_start = 0;
  old_total = a.chat.total_h;
  old_off = sv != NULL ? (int32_t)SCROLL_VIEW(sv)->yoffset : 0;
  arr = cJSON_Parse(a.msgs_json);
  if (arr == NULL) return;
  a.msg_start = new_start;
  a.chat.follow = FALSE; /* 在读历史，别再自动跳到底 */
  log_debug("piGui: 加载更早消息 -> 从第 %d 条开始\n", new_start);
  render_from(arr, new_start);
  /* 若新加载的一批消息恰好全部并入已有折叠组导致高度未变，且前面还有更早消息，继续往前拉一批 */
  while (a.msg_start > 0 && a.chat.total_h <= old_total) {
    a.msg_start = a.msg_start > MAX_LOAD_ITEMS ? (a.msg_start - MAX_LOAD_ITEMS) : 0;
    render_from(arr, a.msg_start);
  }
  cJSON_Delete(arr);
  if (sv != NULL) {
    int32_t delta = a.chat.total_h - old_total;
    int32_t target = old_off + (delta > 0 ? delta + 8 : 0);
    int32_t max_off = tk_max(0, a.chat.total_h - sv->h);
    if (target > max_off) target = max_off;
    if (target < 0) target = 0;
    scroll_view_set_offset(sv, 0, target);
    sv_sync_bar(sv, a.chat.total_h);
  }
}

/* 把 pi get_entries 返回的 entries 还原成完整消息数组：从 leafId 沿 parentId 走当前分支，
 * 只取 type=message 的原始消息（跳过 compaction 摘要本身，但保留压缩前的旧消息）。
 * 这样 UI 展示的是完整历史，同时 pi 发给模型的上下文仍按它自己的压缩结果。 */
static cJSON* messages_from_entries(cJSON* entries, const char* leaf_id) {
  int32_t n, i;
  int32_t np = 0;
  int32_t guard = 0;
  cJSON** path = NULL;
  cJSON* messages = NULL;
  const char* cur = leaf_id;
  if (!cJSON_IsArray(entries)) return NULL;
  n = cJSON_GetArraySize(entries);
  if (n <= 0) return NULL;
  if (cur == NULL || *cur == '\0') {
    cJSON* last = cJSON_GetArrayItem(entries, n - 1);
    cur = jstr(last, "id");
    if (cur == NULL || *cur == '\0') return NULL;
  }
  path = (cJSON**)TKMEM_ALLOC(sizeof(cJSON*) * (size_t)n);
  if (path == NULL) return NULL;
  while (cur != NULL && *cur != '\0' && guard < n) {
    cJSON* found = NULL;
    cJSON* e = NULL;
    cJSON_ArrayForEach(e, entries) {
      if (tk_str_eq(jstr(e, "id"), cur)) {
        found = e;
        break;
      }
    }
    if (found == NULL) break;
    path[np++] = found;
    cur = jstr(found, "parentId");
    guard++;
  }
  if (np <= 0) {
    TKMEM_FREE(path);
    return NULL;
  }
  messages = cJSON_CreateArray();
  if (messages == NULL) {
    TKMEM_FREE(path);
    return NULL;
  }
  for (i = np - 1; i >= 0; i--) {
    cJSON* e = path[i];
    if (tk_str_eq(jstr(e, "type"), "message")) {
      cJSON* msg = JGET(e, "message");
      if (cJSON_IsObject(msg)) {
        cJSON* copy = cJSON_Duplicate(msg, 1);
        if (copy != NULL) cJSON_AddItemToArray(messages, copy);
      }
    }
  }
  TKMEM_FREE(path);
  return messages;
}

static void show_ext_ui(pi_t* pi, cJSON* rec);

