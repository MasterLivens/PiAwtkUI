/* 确认框、右键菜单、下拉菜单、会话改名与聊天区复制 */
static void send_current_text(const char* text);
/* ---------- 确认框（M02 删 / M03 停）---------- */
typedef struct _del_ctx {
  char** paths;
  int32_t n;
} del_ctx_t;

static del_ctx_t* s_del_ctx = NULL;  /* 同一时间只有一个确认框 */
static del_ctx_t* s_stop_ctx = NULL; /* M03（停止）那份 */

static void del_ctx_free(del_ctx_t* d) {
  int32_t i;
  if (d == NULL) return;
  for (i = 0; i < d->n; i++) TKMEM_FREE(d->paths[i]);
  TKMEM_FREE(d->paths);
  TKMEM_FREE(d);
}

/* 确认框里列标题用：从 catalog 里找标题，找不到就用文件名 */
static const char* session_title_of(const char* path, char* buf, size_t n) {
  session_info_t* s = NULL;
  if (path != NULL && catalog_find_session(path, &s) && s != NULL && s->title != NULL &&
      *s->title != '\0') {
    tk_snprintf(buf, n, "%s", s->title);
  } else {
    tk_snprintf(buf, n, "%s", dir_basename(path == NULL ? (char*)"?" : path));
  }
  return buf;
}

static void do_delete(char** paths, int32_t n);
static ret_t on_del_stop(void* ctx, event_t* e);

/* 一份路径数组拷进确认框的 ctx（确认框生命周期里可能重描目录，不能拿原数组） */
static del_ctx_t* del_ctx_new(char** paths, int32_t n) {
  del_ctx_t* d = NULL;
  int32_t i;
  if (paths == NULL || n <= 0) return NULL;
  d = (del_ctx_t*)TKMEM_ALLOC(sizeof(del_ctx_t));
  if (d == NULL) return NULL;
  d->paths = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)n);
  if (d->paths == NULL) {
    TKMEM_FREE(d);
    return NULL;
  }
  for (i = 0; i < n; i++) d->paths[i] = xstrdup(paths[i] == NULL ? (char*)"" : paths[i]);
  d->n = n;
  return d;
}

/* 名单文本（M02/M03 共用）：每行「标题  状态词」，超 8 行只计数 */
static void session_list_text(sb_t* s, char** paths, int32_t n) {
  int32_t i;
  for (i = 0; i < n && i < 8; i++) {
    char t[256];
    sb_appendf(s, "%s%s  %s", i > 0 ? "\n" : "", (char*)session_title_of(paths[i], t, sizeof(t)),
               session_state_word(session_state_auto(paths[i])));
  }
  if (n > 8) sb_appendf(s, TR("\n…and %d more"), (int)(n - 8));
}

static ret_t on_del_ok(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  if (d == NULL) return RET_OK;
  log_debug("piGui: 删会话确认框：按了「确定」（%d 个）\n", (int)d->n);
  if (s_del_ctx == d) s_del_ctx = NULL;
  do_delete(d->paths, d->n);
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

static ret_t on_del_cancel(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  log_debug("piGui: 删会话确认框：按了「取消」\n");
  if (s_del_ctx == d) s_del_ctx = NULL;
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

/* M02 里的「只停止」：停进程不删会话。勾选不丢、不弹第二层确认（已经在确认框里了）。 */
static ret_t on_del_stop(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  if (d == NULL) return RET_OK;
  log_debug("piGui: 删会话确认框：按了「只停止」（%d 个）\n", (int)d->n);
  if (s_del_ctx == d) s_del_ctx = NULL;
  do_stop(d->paths, d->n, TRUE);
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

/* ---------- M03：停正在跑的会话要确认（用户定）---------- */
static ret_t on_stop_ok(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  if (d == NULL) return RET_OK;
  log_debug("piGui: 停止确认框：按了「停止这一轮」（%d 个）\n", (int)d->n);
  if (s_stop_ctx == d) s_stop_ctx = NULL;
  do_stop(d->paths, d->n, FALSE);
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

static ret_t on_stop_cancel(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  log_debug("piGui: 停止确认框：按了「取消」\n");
  if (s_stop_ctx == d) s_stop_ctx = NULL;
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

static void ask_stop(char** paths, int32_t n) {
  widget_t* dlg = NULL;
  del_ctx_t* d = NULL;
  sb_t s;
  char title[160];
  int32_t i, busy = 0;

  if (paths == NULL || n <= 0) return;
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return;
  d = del_ctx_new(paths, n);
  if (d == NULL) {
    window_close(dlg);
    return;
  }
  del_ctx_free(s_stop_ctx);
  s_stop_ctx = d;

  for (i = 0; i < n; i++) {
    if (session_state_auto(paths[i]) == SS_BUSY) busy++;
  }
  if (n == 1) {
    char t[256];
    tk_snprintf(title, sizeof(title), TR("Stop \"%s\"'s pi?"),
                (char*)session_title_of(paths[0], t, sizeof(t)));
  } else {
    tk_snprintf(title, sizeof(title), TR("Stop pi for %d sessions?"), (int)n);
  }
  sb_init(&s);
  session_list_text(&s, paths, n);
  sb_append(&s, "\n\n");
  if (n == 1) sb_append(&s, TR("It is running this turn. Stopping will interrupt it; what was "
                               "already generated stays, and the session file is untouched."));
  else
    sb_appendf(&s, TR("%d of them are running; stopping will interrupt them."), (int)busy);
  sb_append(&s, "\n");
  sb_append(&s, TR("After stopping you can keep sending messages, or delete it."));
  set_dialog_text(dlg, "lb_title", title);
  set_dialog_text(dlg, "lb_msg", sb_str(&s));
  set_dialog_text(dlg, "btn_ok", n == 1 ? TR("Stop this run") : TR("Stop"));
  sb_free(&s);
  {
    widget_t* btn_stop = widget_lookup(dlg, "btn_stop", TRUE);
    /* M03 只要两个按钮。不可见同旰还要“不敏感”：AWTK 做命中测试时不会跳过错掉的控件
       （实测：隐掉的那颗照样接得到点击，一点就“按了只停止”）。 */
    if (btn_stop != NULL) {
      widget_set_visible(btn_stop, FALSE);
      widget_set_sensitive(btn_stop, FALSE);
    }
  }
  dlg_fit(dlg);
  widget_on(widget_lookup(dlg, "btn_ok", TRUE), EVT_CLICK, on_stop_ok, d);
  widget_on(widget_lookup(dlg, "btn_cancel", TRUE), EVT_CLICK, on_stop_cancel, d);
}

/* 删之前先看状态：只有一条、而且不在跑 → 直接进回收（不弹确认），靠 F02 撤销；
   多条或含“真在跑” → M02。可逆的动作不该弹确认框。 */
static void delete_or_ask(char** paths, int32_t n) {
  int32_t i, busy = 0;
  if (paths == NULL || n <= 0) return;
  for (i = 0; i < n; i++) {
    if (session_state_auto(paths[i]) == SS_BUSY) busy++;
  }
  if (n == 1 && busy == 0) {
    log_debug("piGui: 单条删除不在跑 → 不弹确认，直接进回收\n");
    do_delete(paths, n);
  } else {
    ask_delete(paths, n);
  }
}

/* 停一个会话的 pi（不动文件、不进撤销栈）。keep_sel=TRUE：多选里停完勾选还在。 */
static void do_stop(char** paths, int32_t n, bool_t keep_sel) {
  int32_t i, stopped = 0, was_idle = 0, failed = 0;
  char fail_msg[256] = "";
  for (i = 0; i < n; i++) {
    const char* p = paths[i];
    const char* host = session_host_of_path(p);
    bool_t remote = (host != NULL && host[0] != '\0') ? TRUE : FALSE;
    bool_t any_stopped = FALSE;
    bool_t hub_failed = FALSE;
    int32_t wi;
    if (p == NULL || *p == '\0') continue;
    for (wi = 0; wi < s_wk_n; wi++) {
      worker_t* wk = &s_wk[wi];
      if (wk->pi == NULL) continue;
      if (wk->session_path != NULL && path_same(wk->session_path, p) &&
          host_same_id(wk->host_id, host)) {
        log_debug("piGui: 停会话的桌面连接 %s\n", p);
        worker_close(wk);
        any_stopped = TRUE;
      }
    }
    /* Hub 模式（远端或本机服务在线）：worker_close 只断桌面 WS 订阅，必须同步调 stop_session
     * 真正停掉 Hub 托管的共享 pi 进程并等待其退出。 */
    if (remote) {
      const remote_host_t* rh = remote_host_find(host);
      char* err = NULL;
      bool_t hub_stopped = FALSE;
      if (rh != NULL) {
        if (remote_stop_session(rh, p, &hub_stopped, &err)) {
          if (hub_stopped) any_stopped = TRUE;
        } else {
          hub_failed = TRUE;
          if (fail_msg[0] == '\0') {
            if (err != NULL && strstr(err, "unknown action") != NULL) {
              tk_snprintf(fail_msg, sizeof(fail_msg),
                          TR("Remote agent is outdated (missing stop_session); please restart the remote agent."));
            } else {
              tk_snprintf(fail_msg, sizeof(fail_msg), TR("Could not stop remote session: %s"),
                          err == NULL ? "?" : err);
            }
          }
          log_warn("piGui: 停止远端 Hub 会话失败 %s: %s\n", p, err == NULL ? "?" : err);
        }
        TKMEM_FREE(err);
      }
    } else if (local_hub_is_running()) {
      remote_host_t lh;
      char* err = NULL;
      bool_t hub_stopped = FALSE;
      local_hub_fill_host(&lh);
      if (remote_stop_session(&lh, p, &hub_stopped, &err)) {
        if (hub_stopped) any_stopped = TRUE;
      } else {
        hub_failed = TRUE;
        if (fail_msg[0] == '\0') {
          if (err != NULL && strstr(err, "unknown action") != NULL) {
            tk_snprintf(fail_msg, sizeof(fail_msg),
                        TR("Local service is outdated (missing stop_session); please restart Local Service."));
          } else {
            tk_snprintf(fail_msg, sizeof(fail_msg), TR("Could not stop local Hub session: %s"),
                        err == NULL ? "?" : err);
          }
        }
        log_warn("piGui: 停止本机 Hub 会话失败 %s: %s\n", p, err == NULL ? "?" : err);
      }
      TKMEM_FREE(err);
    }
    if (hub_failed) {
      failed++;
    } else if (any_stopped) {
      stopped++;
    } else {
      was_idle++;
    }
  }
  app_logf("步骤：停会话进程 停=%d 败=%d 本来没开=%d", (int)stopped, (int)failed, (int)was_idle);
  if (a.pi == NULL) set_state(TR("· disconnected"));
  update_header();
  catalog_rescan(); /* 保留折叠状态；内部会 refresh_sidebar_now 重建行 */
  (void)keep_sel;
  sel_refresh(); /* 同步多选条：计数/停止按钮禁用态/工具条显隐 */
  update_side_foot();
  if (failed > 0 && fail_msg[0] != '\0') {
    state_flash(fail_msg);
    add_system_item(fail_msg);
  }
  if (stopped > 0) {
    char msg[256];
    tk_snprintf(msg, sizeof(msg), TR("Stopped pi for %d session(s); session files are kept."),
                (int)stopped);
    if (was_idle > 0) {
      sb_t s;
      sb_init(&s);
      sb_append(&s, msg);
      sb_appendf(&s, TR(" (%d were not open)"), (int)was_idle);
      add_system_item(sb_str(&s));
      sb_free(&s);
    } else {
      add_system_item(msg);
    }
  } else if (failed == 0) {
    add_system_item(TR("The session is not open; nothing to stop."));
  }
}

static void ask_delete(char** paths, int32_t n) {
  widget_t* dlg = NULL;
  del_ctx_t* d = NULL;
  widget_t* btn_ok = NULL;
  widget_t* btn_stop = NULL;
  sb_t s;
  char title[160];
  int32_t i, busy = 0, open = 0;

  if (paths == NULL || n <= 0) return;
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return;

  d = del_ctx_new(paths, n);
  if (d == NULL) {
    window_close(dlg);
    return;
  }
  del_ctx_free(s_del_ctx);
  s_del_ctx = d;

  for (i = 0; i < n; i++) {
    session_state_t st = session_state_auto(paths[i]);
    if (st == SS_BUSY) busy++;
    else if (st != SS_IDLE) open++;
  }
  if (n == 1) {
    char t[256];
    tk_snprintf(title, sizeof(title), TR("Delete \"%s\"?"), (char*)session_title_of(paths[0], t, sizeof(t)));
  } else {
    tk_snprintf(title, sizeof(title), TR("Delete %d sessions?"), (int)n);
  }

  /* 正文就是一份名单（每行带状态词）+ 一行代价说明。回收路径写到会话记录里（那儿还能复制）。
     只有“真在跑”才说会先停：以前拿 pi_is_alive() 当“在跑”，于是只是点开过的会话也被说成在跑。 */
  sb_init(&s);
  session_list_text(&s, paths, n);
  if (busy > 0) {
    sb_append(&s, "\n\n");
    sb_appendf(&s, TR("%d of them are running; stopping will interrupt them."), (int)busy);
  } else {
    sb_append(&s, "\n\n");
    sb_append(&s, TR("They go to the trash folder, not deleted."));
  }
  set_dialog_text(dlg, "lb_title", title);
  set_dialog_text(dlg, "lb_msg", sb_str(&s));
  set_dialog_text(dlg, "btn_ok", TR("Move to trash"));
  sb_free(&s);
  btn_ok = widget_lookup(dlg, "btn_ok", TRUE);
  if (btn_ok != NULL) widget_use_style(btn_ok, "danger"); /* 红实心：破坏性主按钮 */
  btn_stop = widget_lookup(dlg, "btn_stop", TRUE);
  if (btn_stop != NULL) {
    /* 只在“有进程可停”时露出来；从这儿停不再弹第二层确认（一次操作只确认一次）。
       藏起来时还要标成不敏感，否则 AWTK 的命中测试还会把它算进去。 */
    const bool_t can_stop = (open + busy > 0);
    widget_set_visible(btn_stop, can_stop);
    widget_set_sensitive(btn_stop, can_stop);
    set_dialog_text(dlg, "btn_stop", TR("Stop only"));
  }
  dlg_fit(dlg); /* 文案换了再排一次：正文区要长要短都按窗口算 */
  if (btn_ok != NULL) widget_on(btn_ok, EVT_CLICK, on_del_ok, d);
  if (btn_stop != NULL) widget_on(btn_stop, EVT_CLICK, on_del_stop, d);
  widget_on(widget_lookup(dlg, "btn_cancel", TRUE), EVT_CLICK, on_del_cancel, d);
  /* 删除框故意不设默认按钮：Enter 不该把东西删掉（要删得 Tab 到「挪到回收」再 Space）。 */
}

/* 真干活：先停进程，再把文件挪进回收目录，最后重扫侧栏 */
static void do_delete(char** paths, int32_t n) {
  int32_t i, moved = 0, failed = 0, stopped = 0;
  bool_t remote_changed = FALSE;
  bool_t deleted_active = FALSE;
  char trash[1024];
  char fail_msg[512];
  char first_title[256];
  trash[0] = '\0';
  fail_msg[0] = '\0';
  first_title[0] = '\0';

  undo_clear(); /* 「撤销刚才的删除」只记这一批：菜单里那条不该把上一次的也拖进来 */

  for (i = 0; i < n; i++) {
    const char* p = paths[i];
    const char* host = NULL;
    bool_t remote = FALSE;
    bool_t file_exists = TRUE;
    bool_t is_active = FALSE;
    worker_t* w = NULL;
    char dst[1024];
    if (p == NULL || *p == '\0') continue;
    /* 在 catalog_rescan 把条目清掉之前先把真实标题记下来 */
    if (first_title[0] == '\0') session_title_of(p, first_title, sizeof(first_title));
    host = session_host_of_path(p);
    remote = (host != NULL && host[0] != '\0') ? TRUE : FALSE;
    if (!remote) file_exists = path_exists(p);
    is_active =
        (a.session_path != NULL && path_same(a.session_path, p) && host_same_id(a.session_host, host))
            ? TRUE
            : FALSE;
    /* 关闭所有匹配该路径的 worker（含后台与已退出但仍占槽位的前台 worker），
     * 一律走 worker_close() 清理 owning worker，禁止绕过 worker 直接释放 a.pi 留下悬空指针。 */
    {
      int32_t wi;
      for (wi = 0; wi < s_wk_n; wi++) {
        worker_t* wk = &s_wk[wi];
        bool_t match = FALSE;
        if (wk->pi == NULL && !wk->fg) continue;
        if (wk->session_path != NULL && path_same(wk->session_path, p) &&
            host_same_id(wk->host_id, host)) {
          match = TRUE;
        } else if (is_active && wk->fg) {
          match = TRUE;
        }
        if (match) {
          log_debug("piGui: 删会话前先停它的进程 %s\n", p);
          worker_close(wk);
          stopped++;
        }
      }
      if (is_active) {
        w = fg_worker();
        if (w != NULL) {
          worker_close(w);
          stopped++;
        } else if (a.pi != NULL) {
          /* 按指针反查 owning worker；绝不直接 destroy 无主指针，防止留下悬空 worker->pi */
          bool_t closed_owner = FALSE;
          for (wi = 0; wi < s_wk_n; wi++) {
            if (s_wk[wi].pi == a.pi) {
              worker_close(&s_wk[wi]);
              stopped++;
              closed_owner = TRUE;
              break;
            }
          }
          if (!closed_owner && a.pi != NULL) {
            log_warn("piGui: do_delete 发现无主 a.pi 指针，仅置空不直接释放\n");
            q_cancel_for_pi(a.pi);
            if (s_q_owner == a.pi) queue_undo_clear();
            a.pi = NULL;
          }
        }
      }
    }
    if (s_focus_path[0] != '\0' && path_same(s_focus_path, p)) {
      s_focus_path[0] = '\0';
    }
    if (is_active) {
      /* 正打开的就是被删的这个：彻底清空会话与项目上下文，回到干净空态 */
      deleted_active = TRUE;
      TKMEM_FREE(a.cwd);
      a.cwd = NULL;
      TKMEM_FREE(a.session_path);
      a.session_path = NULL;
      TKMEM_FREE(a.session_host);
      a.session_host = NULL;
      TKMEM_FREE(a.session_name);
      a.session_name = NULL;
      TKMEM_FREE(a.usage_text);
      a.usage_text = NULL;
      TKMEM_FREE(a.usage_total_text);
      a.usage_total_text = NULL;
      tr_clear(&(a.tr));
      a.cur_assistant = NULL;
      a.streaming = FALSE;
      a.state_ready = FALSE;
      a.run_started_ms = 0;
      a.queue_count = 0;
      chat_rebuild(&(a.chat));
      update_header();
    }
    dst[0] = '\0';
    if (remote) {
      const remote_host_t* rh = remote_host_find(host);
      char* err = NULL;
      char* rtrash = NULL;
      if (rh != NULL && remote_delete_session(rh, p, &rtrash, &err)) {
        tk_strncpy(dst, rtrash == NULL ? "" : rtrash, sizeof(dst) - 1);
        dst[sizeof(dst) - 1] = '\0';
        moved++;
        undo_add_host(p, dst, host); /* 这一批记下来：右键菜单里有“撤销刚才的删除” */
        remote_catalog_cache_forget_session(p);
        remote_changed = TRUE;
      } else {
        failed++;
        if (fail_msg[0] == '\0') {
          tk_snprintf(fail_msg, sizeof(fail_msg), TR("Could not delete remote session: %s"),
                      err == NULL ? "?" : err);
        }
        log_warn("piGui: 删除远程会话失败 %s: %s\n", p, err == NULL ? "?" : err);
      }
      TKMEM_FREE(rtrash);
      TKMEM_FREE(err);
    } else {
      bool_t hub_ok = TRUE;
      /* 若本机服务在线，先请本机 Hub 停止并等待该会话共享 pi 进程退出（即便磁盘文件已不存在也要先停，
       * 防止残留 pi 事后写回复活残缺文件）；停进程失败或旧服务不支持 stop_session 时一律拒绝移动文件。 */
      if (local_hub_is_running()) {
        remote_host_t lh;
        char* err = NULL;
        local_hub_fill_host(&lh);
        if (!remote_stop_session(&lh, p, NULL, &err)) {
          hub_ok = FALSE;
          if (fail_msg[0] == '\0') {
            if (err != NULL && strstr(err, "unknown action") != NULL) {
              tk_snprintf(
                  fail_msg, sizeof(fail_msg),
                  TR("Local service is outdated (missing stop_session). Please restart Local Service in Remote Hosts before deleting."));
            } else {
              tk_snprintf(fail_msg, sizeof(fail_msg), TR("Could not stop local Hub session: %s"),
                          err == NULL ? "?" : err);
            }
          }
          log_warn("piGui: 删除前停止本机 Hub 会话失败 %s: %s\n", p, err == NULL ? "?" : err);
        }
        TKMEM_FREE(err);
      }
      if (!file_exists) {
        failed++;
      } else if (hub_ok && sessions_delete_file(p, dst, sizeof(dst))) {
        moved++;
        undo_add_host(p, dst, NULL);
      } else {
        failed++;
      }
    }
    if (dst[0] != '\0' && trash[0] == '\0') {
      /* 报“这一批的目录”（trash/<时间戳>/…），说清这一批都在那儿 */
      char* up1 = path_parent(dst);
      char* up2 = up1 == NULL ? NULL : path_parent(up1);
      tk_snprintf(trash, sizeof(trash), "%s", up2 == NULL ? dst : up2);
      TKMEM_FREE(up1);
      TKMEM_FREE(up2);
    }
  }
  if (remote_changed) remote_catalog_refresh_async();
  app_logf("步骤：删会话 成=%d 败=%d 回收=%s", (int)moved, (int)failed,
           trash[0] == '\0' ? "-" : trash);
  if (moved == 0) undo_clear(); /* 一个都没挪走就别给“撤销”（菜单里那项会是空的） */
  sel_clear();
  s_sel_mode = FALSE;
  catalog_rescan(); /* 删掉的会话从列表消失；保留折叠状态并内部重建行 */
  sel_refresh();    /* 隐藏多选条、回收它占的 34px、还原「Sessions」标题 */
  if (a.pi == NULL) set_state(TR("· disconnected"));
  update_header();
  update_side_foot();

  /* 会话记录只写一句能扫读的：删了谁 / 删了几个。刚删掉当前会话回到空态时，
     只显示底部浮动撤销条，不往空对话里写系统行以免把居中空态页顶掉。 */
  if (moved > 0) {
    sb_t b;
    sb_init(&b);
    if (moved == 1) {
      const char* nm = first_title[0] != '\0' ? first_title : "?";
      sb_appendf(&b, TR("Deleted \"%s\""), nm);
    } else {
      sb_appendf(&b, TR("Deleted %d sessions"), (int)moved);
    }
    if (stopped > 0) sb_append(&b, TR(" · pi closed for it"));
    if (failed > 0) sb_appendf(&b, TR(" (%d could not be deleted)"), (int)failed);
    if (!deleted_active && a.cwd != NULL) add_system_item(sb_str(&b));
    undo_bar_show(sb_str(&b)); /* 同句话飘在输入框上面（F02）：十秒、可暂停、可撤销 */
    sb_free(&b);
  } else {
    add_system_item(fail_msg[0] != '\0' ? fail_msg
                                          : TR("Could not delete the session file (is pi still writing it?)"));
  }
}

/* ---------- 右键菜单 ---------- */
static char* s_menu_ids[MAX_ROW_ACT]; /* 跟 s_menu_items 对齐的 id（picker 会带到回调里） */
static int32_t s_menu_x = -1;         /* 右键点在哪（菜单就贴着这点弹出来） */
static int32_t s_menu_y = -1;

/* 菜单项是手建的（不走 dlg_select 那套 picker）：菜单要的是满宽扁平的行 +
   1px 分区线 + 右边一栁等宽快捷键提示；picker 那套 chip 带缝带描边，摆在菜单里就像对话框。
   样式按 Linear.app 的 DESIGN.md：菜单=抬高一层的面板（surface-3 + hairline-strong），
   项只在悬停/选中时着色（rounded.xs 4px）。 */
#define MENU_PAD ((int32_t)(6 * app_scale()))    /* 面板内边距 */
/* 字号：项 17（= 本界面正文档，side_session / 按钮也是 17）、提示和标题 14（小一档）。
   Linear 表里那 13/14px 是网页 CSS 像素，本界面的正文是 17-18，照搬过来菜单就比界面小一圈，
   看着像脚注。这两个值只用来**算菜单宽度**；画出来靠 styles/default.xml 里的
   menuitem* / mhead / mkbd，改字号两边要一起改。 */
#define MENU_FS 16      /* 菜单项字号（100% 基准像素）：跟 styles/default.xml 的 menuitem 一致 */
#define MENU_FS_HINT 12 /* 快捷键提示字号（同上 mkbd） */
#define MENU_ITEM_H ((int32_t)(34 * app_scale())) /* 行高（17px 字 + 上下 8） */
#define MENU_SEP_H ((int32_t)(1 * app_scale()))
#define MENU_SEP_GAP ((int32_t)(4 * app_scale())) /* 分区线上下各留这么多 */
#define MENU_HEAD_H ((int32_t)(22 * app_scale()))

static void menu_focus_set(int32_t to);

/* 灰掉的项点一下：说为什么不能点，菜单不关。 */
static ret_t on_menu_dis(void* ctx, event_t* e) {
  pick_ctx_t* c = (pick_ctx_t*)ctx;
  (void)e;
  if (c != NULL && c->text != NULL && c->text[0] != '\0') {
    log_debug("piGui: 点了禁用的菜单项：%s\n", c->text);
    dialog_toast(c->text, 2500);
  }
  return RET_STOP;
}

/* 键盘 ↑↓ 的高亮：AWTK 的 button 不吃焦点态，只能换样式名画。 */
static void menu_focus_set(int32_t to) {
  int32_t i;
  for (i = 0; i < s_menu_n; i++) {
    widget_t* w = s_menu_w[i];
    const char* st;
    if (w == NULL) continue;
    if (s_menu_dis[i])
      st = "menuitem_dis";
    else if (s_menu_danger[i])
      st = (i == to) ? "menuitem_hd" : "menuitem_d";
    else
      st = (i == to) ? "menuitem_hl" : "menuitem";
    widget_use_style(w, st);
    widget_invalidate_force(w, NULL);
  }
  s_menu_focus = to;
  if (to >= 0 && to < s_menu_n && s_menu_w[to] != NULL && s_pick_sv != NULL) {
    widget_t* it = s_menu_w[to];
    scroll_view_t* sv = (scroll_view_t*)s_pick_sv;
    if (it->y < sv->yoffset)
      scroll_view_set_offset(s_pick_sv, 0, it->y);
    else if (it->y + it->h > sv->yoffset + sv->widget.h)
      scroll_view_set_offset(s_pick_sv, 0, it->y + it->h - sv->widget.h);
  }
}

/* 右键菜单一弹，那行的高亮就没了（看着像“右键按下去选中效果就消失”）：
   AWTK 开窗那段（window_manager_default.c）发现指针不在新窗口里，就给原来悬停的控件补发
   EVT_POINTER_LEAVE——菜单弹在光标右下角，光标本身不算在菜单里，于是侧栏那行立刻变回 normal；
   光标不动就不会再有 POINTER_ENTER，高亮要等下一次鼠标移动才回来。
   修法：菜单开、关时各按当前光标位置走一遍“鼠标进窗口”那条路（AWTK 自己的
   input_device_status_on_pointer_enter），LEAVE/ENTER 由它算。自己直接给那行发 ENTER 不行：
   AWTK 那边记的悬停控件还是空的，下次移动就不会把上一行的悬停态清掉，两行一起亮。 */
static void hover_reapply(void) {
  widget_t* wm = window_manager();
  input_device_status_t* ids = NULL;
  xy_t x = 0, y = 0;

  if (wm == NULL || a.win == NULL) return;
  x = window_manager_get_pointer_x(wm);
  y = window_manager_get_pointer_y(wm);
  ids = window_manager_get_input_device_status(wm);
  if (ids == NULL) return;
  log_debug("piGui: 补悬停：按光标 %d,%d 重算一遍\n", (int)x, (int)y);
  /* AWTK 那段 MOVE 自己有个“位置没变就丢掉”的判断（input_device_status.c 里
     if (evt->x != ids->last_x || evt->y != ids->last_y || ...)）——问题就在于光标没动，
     所以先把记录挪开一格，让它把这一下当真（进去以后它会把 last_x/last_y 写回真位置）。 */
  ids->last_x = x + 1;
  ids->last_y = y;
  input_device_status_on_pointer_enter(ids, a.win, x, y);
}

static ret_t on_menu_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  hover_reapply();
  return RET_OK;
}

static ret_t on_menu_key(void* ctx, event_t* e) {
  key_event_t* k = (key_event_t*)e;
  int32_t dir = 0, step = 0;
  (void)ctx;
  if (k == NULL) return RET_OK;
  if (k->key == TK_KEY_ESCAPE) { /* Esc 就是关掉（不影响多选条/撤销条） */
    if (s_pick_dlg != NULL) window_close(s_pick_dlg);
    s_pick_dlg = NULL;
    s_menu_n = 0;
    s_menu_focus = -1;
    return RET_STOP;
  }
  if (k->key == TK_KEY_DOWN || k->key == TK_KEY_UP) {
    if (s_menu_n <= 0) return RET_STOP;
    dir = (k->key == TK_KEY_DOWN) ? 1 : -1;
    for (step = 1; step <= s_menu_n; step++) {
      int32_t j = (s_menu_focus + dir * step + s_menu_n * 4) % s_menu_n;
      if (!s_menu_dis[j]) {
        menu_focus_set(j);
        return RET_STOP;
      }
    }
    return RET_STOP; /* 全禁用：↑↓ 没东西可选 */
  }
  if (k->key == TK_KEY_RETURN || k->key == TK_KEY_SPACE) {
    if (s_menu_focus >= 0 && s_menu_focus < s_menu_n && s_menu_ctx[s_menu_focus] != NULL) {
      /* 和鼠标那条路走同一个回调（它自己会关菜单）。控件一关就全毁了，
         所以先把索引清掉，别让后面的代码碰到野指针。 */
      pick_ctx_t* c = s_menu_ctx[s_menu_focus];
      s_menu_n = 0;
      s_menu_focus = -1;
      log_debug("piGui: 菜单回车执行 id=%s\n", c->ext_id);
      on_pick_item(c, NULL);
      return RET_STOP;
    }
    return RET_OK;
  }
  return RET_OK;
}

/* 建菜单项。w = 面板宽（算好的）；show_kbd = 要不要给右边那栁快捷键提示
   （长语言德/俄/越文案太长时省略，优先保文案完整）。 */
static void menu_rebuild(bool_t show_kbd) {
  int32_t i, y = 0;
  widget_t* sv = s_pick_sv;
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  s_menu_n = 0;
  s_menu_focus = -1;
  for (i = 0; i < s_row_act_n && s_menu_n < MAX_ROW_ACT; i++) {
    row_act_t* a = &(s_row_act[i]);
    if (tk_str_eq(a->id, "-")) {
      widget_t* sep = view_create(sv, SC(8), y + MENU_SEP_GAP, sv->w - SC(16), MENU_SEP_H);
      if (sep != NULL) {
        widget_set_name(sep, "msep");
        widget_use_style(sep, "msep");
      }
      y += MENU_SEP_H + MENU_SEP_GAP * 2;
      continue;
    }
    {
      widget_t* btn = NULL;
      pick_ctx_t* c = NULL;
      bool_t danger = (a->id[0] == 'd'); /* d1 删这个 / dp 全删 / dd 删选中的 */
      const char* label = s_menu_items[i] == NULL ? (char*)"" : s_menu_items[i];
      btn = button_create(sv, 0, y, sv->w, MENU_ITEM_H);
      if (btn == NULL) continue;
      widget_set_name(btn, "pitem"); /* 测试脚本靠这个名字 + text= 认菜单项 */
      widget_use_style(btn, a->dis ? "menuitem_dis" : (danger ? "menuitem_d" : "menuitem"));
      widget_set_text_utf8(btn, label);
      c = pick_ctx_new(PICK_ROW_MENU, a->id, a->dis ? a->path : label);
      widget_on(btn, EVT_CLICK, a->dis ? on_menu_dis : on_pick_item, c);
      if (show_kbd && a->kbd[0] != '\0') {
        widget_t* lb = label_create(btn, btn->w - SC(96), 0, SC(96) - SC(12), btn->h);
        if (lb != NULL) {
          widget_set_name(lb, "mkbd");
          widget_use_style(lb, "mkbd");
          widget_set_text_utf8(lb, a->kbd);
          widget_set_sensitive(lb, FALSE); /* 得让点击落到行本身 */
        }
      }
      s_menu_w[s_menu_n] = btn;
      s_menu_danger[s_menu_n] = danger ? TRUE : FALSE;
      s_menu_dis[s_menu_n] = a->dis ? TRUE : FALSE;
      s_menu_ctx[s_menu_n] = c;
      s_menu_n++;
      y += MENU_ITEM_H;
    }
  }
  scroll_view_set_virtual_h(sv, y + MENU_PAD);
  widget_invalidate_force(sv, NULL);
}

/* 菜单用 dlg_menu（popup）而不是 dlg_select：列表那种带过滤框，菜单不需要，
 * 而且 popup 有 close_when_click_outside —— 点别处就自己关掉，跟原生右键菜单一样。 */
static void menu_show(const char* title, int32_t n) {
  widget_t* dlg = NULL;
  widget_t* head = NULL;
  int32_t i = 0;
  int32_t w = 0;
  marquee_stop();
  int32_t text_w = 0;  /* 只算文案时需要的宽 */
  int32_t all_w = 0;   /* 文案 + 快捷键提示需要的宽 */
  int32_t h = 0;
  int32_t nitem = 0, nsep = 0;
  int32_t per_col = 0, per_hint = 0; /* 当前字号下一格多少像素（算菜单宽用） */
  int32_t pw = 0, ph = 0, x = 0, y = 0;
  bool_t show_kbd = TRUE;
  bool_t has_head = (title != NULL && title[0] != '\0');

  if (n <= 0) return;
  dlg = open_dialog("dlg_menu");
  if (dlg == NULL) return;
  pick_ctxs_free();
  disable_im_recursive(dlg);
  s_pick_dlg = dlg;
  s_pick_kind = PICK_ROW_MENU;
  s_pick_item_ids = s_menu_ids;
  s_pick_sv = widget_lookup(dlg, "options", TRUE);
  if (s_pick_sv != NULL)
    widget_on(s_pick_sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, s_pick_sv);
  s_pick_filter = NULL; /* 菜单没有过滤框 */
  s_pick_ext_id[0] = '\0';
  s_pick_items = s_menu_items;
  s_pick_items_n = n;

  for (i = 0; i < n; i++) {
    if (tk_str_eq(s_row_act[i].id, "-")) nsep++;
    else nitem++;
  }

  /* 宽：最长那行文案 + 两侧内边距（+ 右边那栁提示）。
     utf8_disp_width：CJK 算两格，一格按当前字号折成像素（latin 平均约 0.6 个字高）。 */
  per_col = (int32_t)((float)font_px(MENU_FS) * 0.6f);
  per_hint = (int32_t)((float)font_px(MENU_FS_HINT) * 0.62f);
  for (i = 0; i < n; i++) {
    int32_t tw, kw;
    if (tk_str_eq(s_row_act[i].id, "-")) continue;
    tw = MENU_PAD * 2 + utf8_disp_width(s_menu_items[i] == NULL ? (char*)"" : s_menu_items[i]) * per_col;
    kw = s_row_act[i].kbd[0] == '\0' ? 0 : (SC(14) + utf8_disp_width(s_row_act[i].kbd) * per_hint);
    if (tw > text_w) text_w = tw;
    if (tw + kw > all_w) all_w = tw + kw;
  }
  pw = dlg->parent == NULL ? SC(1200) : dlg->parent->w;
  ph = dlg->parent == NULL ? SC(800) : dlg->parent->h;
  if (all_w > pw - SC(40)) show_kbd = FALSE; /* 长语言先保文案，提示可省（M01 §8） */
  w = show_kbd ? all_w : text_w;
  if (w < SC(210)) w = SC(210);
  if (w > pw - SC(40)) w = pw - SC(40);
  h = MENU_PAD * 2 + (has_head ? MENU_HEAD_H : 0) + nitem * MENU_ITEM_H +
      nsep * (MENU_SEP_H + MENU_SEP_GAP * 2);
  if (h > ph - SC(40)) h = tk_max(SC(160), ph - SC(40));
  dlg->w = w;
  dlg->h = h;
  {
    /* 尺寸得写进 self_layout 参数里，不然 AWTK 下一轮排布会拿 XML 里那个 180 还原回去
       （实测：菜单算出来 155 高，一闪又变回 216，顶上多出一条空白）。 */
    char wb[24], hb[24];
    tk_snprintf(wb, sizeof(wb), "%d", (int)w);
    tk_snprintf(hb, sizeof(hb), "%d", (int)h);
    if (dlg->self_layout != NULL) widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
  }
  /* 贴着鼠标点；要出界了就往另一边翻（左边放不下就右对齐到点，上下同理） */
  x = s_menu_x + SC(6);
  y = s_menu_y + SC(6);
  if (s_menu_x >= 0) {
    if (x + w > pw - SC(6)) x = s_menu_x - w - SC(6);
    if (y + h > ph - SC(6)) y = s_menu_y - h - SC(6);
  }
  if (x < SC(6)) x = SC(6);
  if (y < SC(6)) y = SC(6);
  widget_move(dlg, x, y);

  /* 标题和项区自己摆（open_dialog 按 XML 缩放过了，这儿按有无标题重算） */
  head = widget_lookup(dlg, "lb_title", TRUE);
  if (head != NULL) {
    set_dialog_text(dlg, "lb_title", has_head ? title : "");
    head->visible = has_head ? TRUE : FALSE;
    /* 顶上那行和下面项的文案左对齐（项是 margin_left=12，标题也走 12 不是 6+12）。
       不对其的话标题会比项一“缩”，看上去像另一个控件（那就是对话框味）。 */
    dlg_pin(head, 0, MENU_PAD, w, MENU_HEAD_H - SC(4));
  }
  if (s_pick_sv != NULL)
    dlg_pin(s_pick_sv, 0, MENU_PAD + (has_head ? MENU_HEAD_H : 0), w,
            h - MENU_PAD * 2 - (has_head ? MENU_HEAD_H : 0));

  menu_rebuild(show_kbd);
  widget_on(dlg, EVT_KEY_DOWN, on_menu_key, NULL);
  widget_on(dlg, EVT_DESTROY, on_menu_destroy, NULL);
  widget_invalidate_force(dlg, NULL);
  log_debug("piGui: 右键菜单 %d 项（%d,%d 处 %dx%d，提示=%d）\n", (int)n, (int)x, (int)y, (int)w,
            (int)h, (int)show_kbd);
  /* 刚开窗，AWTK 已经给光标底下那行发了 LEAVE：补回来，菜单开着期间行保持高亮 */
  hover_reapply();
}

/* ComboBox 风格下拉列表：贴着触发按钮（如底部模型/思考按钮）向上或向下弹出，
 * 点外部或按 Esc 立即关闭，支持滚轮与键盘上下选择，不再弹居中大对话框。 */
static void dropdown_show(widget_t* anchor, char** items, int32_t n, pick_kind_t kind,
                          const char* current) {
  widget_t* dlg = NULL;
  widget_t* head = NULL;
  int32_t i = 0;
  int32_t w = 0, h = 0, y = 0;
  int32_t per_col = 0;
  int32_t pw = 0, ph = 0, px = 0, py = 0;
  int32_t max_h = 0;
  int32_t item_y = 0;
  int32_t cur_idx = -1;
  point_t pt = {0, 0};

  if (anchor == NULL || items == NULL || n <= 0) return;
  marquee_stop();
  dlg = open_dialog("dlg_menu");
  if (dlg == NULL) return;
  pick_ctxs_free();
  disable_im_recursive(dlg);
  s_pick_dlg = dlg;
  s_pick_kind = kind;
  s_pick_item_ids = NULL;
  s_pick_sv = widget_lookup(dlg, "options", TRUE);
  if (s_pick_sv != NULL)
    widget_on(s_pick_sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, s_pick_sv);
  s_pick_filter = NULL;
  s_pick_ext_id[0] = '\0';
  s_pick_items = NULL;
  s_pick_items_n = 0;

  per_col = (int32_t)((float)font_px(MENU_FS) * 0.62f);
  w = anchor->w;
  for (i = 0; i < n; i++) {
    int32_t tw = MENU_PAD * 2 + SC(28) +
                 utf8_disp_width(items[i] == NULL ? "" : items[i]) * per_col;
    if (tw > w) w = tw;
  }
  pw = dlg->parent == NULL ? SC(1200) : dlg->parent->w;
  ph = dlg->parent == NULL ? SC(800) : dlg->parent->h;
  if (w < SC(160)) w = SC(160);
  if (w > pw - SC(24)) w = pw - SC(24);

  max_h = tk_min(SC(340), ph - SC(80));
  if (max_h < SC(120)) max_h = SC(120);
  h = MENU_PAD * 2 + n * MENU_ITEM_H;
  if (h > max_h) h = max_h;

  dlg->w = w;
  dlg->h = h;
  {
    char wb[24], hb[24];
    tk_snprintf(wb, sizeof(wb), "%d", (int)w);
    tk_snprintf(hb, sizeof(hb), "%d", (int)h);
    if (dlg->self_layout != NULL) widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
  }

  widget_to_screen(anchor, &pt);
  px = pt.x;
  /* 优先贴着按钮上方弹出（ComboBox 在底部输入栏），上方不够高再翻到下方 */
  py = pt.y - h - SC(4);
  if (py < SC(8)) py = pt.y + anchor->h + SC(4);
  if (px + w > pw - SC(8)) px = pw - w - SC(8);
  if (px < SC(8)) px = SC(8);
  if (py + h > ph - SC(8)) py = ph - h - SC(8);
  if (py < SC(8)) py = SC(8);
  widget_move(dlg, px, py);

  head = widget_lookup(dlg, "lb_title", TRUE);
  if (head != NULL) {
    head->visible = FALSE;
    widget_set_sensitive(head, FALSE);
  }
  if (s_pick_sv != NULL) {
    dlg_pin(s_pick_sv, 0, MENU_PAD, w, h - MENU_PAD * 2);
    chat_destroy_rows(s_pick_sv);
  }

  s_menu_n = 0;
  s_menu_focus = -1;
  for (i = 0; i < n && s_pick_sv != NULL; i++) {
    const char* raw = items[i] == NULL ? "" : items[i];
    bool_t is_cur = (current != NULL && tk_str_eq(raw, current));
    widget_t* btn = button_create(s_pick_sv, 0, item_y, s_pick_sv->w, MENU_ITEM_H);
    pick_ctx_t* c;
    if (btn == NULL) continue;
    widget_set_name(btn, "pitem");
    widget_use_style(btn, is_cur ? "menuitem_hi" : "menuitem");
    widget_set_prop_bool(btn, WIDGET_PROP_ELLIPSES, TRUE);
    {
      char disp[512];
      tk_snprintf(disp, sizeof(disp), "%s%s", is_cur ? "✓ " : "   ", raw);
      widget_set_text_utf8(btn, disp);
    }
    c = pick_ctx_new(kind, "", raw);
    widget_on(btn, EVT_CLICK, on_pick_item, c);
    if (s_menu_n < MAX_ROW_ACT) {
      s_menu_w[s_menu_n] = btn;
      s_menu_danger[s_menu_n] = FALSE;
      s_menu_dis[s_menu_n] = FALSE;
      s_menu_ctx[s_menu_n] = c;
      if (is_cur) cur_idx = s_menu_n;
      s_menu_n++;
    }
    item_y += MENU_ITEM_H;
  }
  if (s_pick_sv != NULL) {
    widget_t* sb = widget_lookup(s_pick_sv, "scroll_bar", FALSE);
    scroll_view_set_virtual_h(s_pick_sv, item_y + MENU_PAD);
    if (sb != NULL) widget_set_visible(sb, item_y > s_pick_sv->h);
    if (cur_idx >= 0) {
      int32_t target_y = cur_idx * MENU_ITEM_H - s_pick_sv->h / 2 + MENU_ITEM_H / 2;
      if (target_y < 0) target_y = 0;
      if (target_y > item_y - s_pick_sv->h) target_y = tk_max(0, item_y - s_pick_sv->h);
      scroll_view_set_offset(s_pick_sv, 0, target_y);
      s_menu_focus = cur_idx;
    }
  }
  widget_on(dlg, EVT_KEY_DOWN, on_menu_key, NULL);
  widget_on(dlg, EVT_DESTROY, on_menu_destroy, NULL);
  widget_invalidate_force(dlg, NULL);
}

/* 「打开项目文件夹」入口：没有远端主机时直接弹本机选文件夹框；
 * 已配置远端主机时先弹一个右键菜单风格的位置菜单（本机 + 各主机）。 */
static void add_folder_start(void) {
  int32_t n = remote_hosts_count();
  int32_t i;
  if (n <= 0) {
    pick_folder_and_open();
    return;
  }
  row_acts_free();
  menu_add("lf", TR("Local folder…"), NULL, NULL);
  menu_sep();
  for (i = 0; i < n; i++) {
    const remote_host_t* h = remote_host_at(i);
    char id[12];
    if (h == NULL || h->name == NULL || h->name[0] == '\0') continue;
    tk_snprintf(id, sizeof(id), "rh%d", (int)i);
    menu_add(id, h->name, h->name, NULL);
  }
  for (i = 0; i < s_row_act_n; i++) s_menu_ids[i] = s_row_act[i].id;
  {
    point_t pt = {SC(20), SC(50)};
    widget_t* btn = a.win == NULL ? NULL : widget_lookup(a.win, "btn_folder", TRUE);
    if (btn != NULL) {
      pt.x = btn->w;
      pt.y = btn->h / 2;
      widget_to_screen(btn, &pt);
    }
    s_menu_x = pt.x;
    s_menu_y = pt.y;
  }
  log_debug("piGui: 打开文件夹：远端主机 %d 台，弹位置菜单\n", (int)n);
  menu_show(TR("Open project folder"), s_row_act_n);
}

static void collect_project_sessions(const char* dir, const char* host_id, char*** out_paths,
                                     int32_t* out_n) {
  project_t* p = NULL;
  int32_t i = 0;
  char** list = NULL;
  if (out_paths != NULL) *out_paths = NULL;
  if (out_n != NULL) *out_n = 0;
  if (dir == NULL) return;
  p = catalog_find_project_host(&(a.catalog), dir, host_id);
  if (p == NULL || p->n <= 0) return;
  list = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)p->n);
  if (list == NULL) return;
  for (i = 0; i < p->n; i++) {
    if (p->items[i] != NULL && p->items[i]->path != NULL) list[i] = xstrdup(p->items[i]->path);
    else list[i] = NULL;
  }
  if (out_paths != NULL) *out_paths = list;
  else {
    for (i = 0; i < p->n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
  }
  if (out_n != NULL) *out_n = p->n;
}

static void list_menu_for(bool_t on_session, session_info_t* s, project_t* p) {
  int32_t i;
  char buf[128];
  for (i = 0; i < MAX_ROW_ACT; i++) {
    TKMEM_FREE(s_menu_items[i]);
    s_menu_items[i] = NULL;
    s_menu_ids[i] = NULL;
  }
  row_acts_free();

  if (s_undo_n > 0 && s_row_act_n < MAX_ROW_ACT - 5) {
    /* “反悔”那一档放最顶上，和下面的动作隔一条线 */
    tk_snprintf(buf, sizeof(buf), TR("Undo last delete (%d)"), (int)s_undo_n);
    menu_add_kbd("un", buf, NULL, NULL, "Ctrl+Z");
    menu_sep();
  }

  if (on_session && s != NULL) {
    session_state_t st = session_state_host(s->path, s->host_id);
    if (s->path != NULL &&
        (s->host_id == NULL || s->host_id[0] == '\0') && !path_exists(s->path)) {
      /* 文件没了：项留着但灰掉，点一下说为什么（全隐藏的话用户只当菜单坏了） */
      const char* why = TR("The session file is gone.");
      menu_add_dis("op", TR("Open"), why, NULL, "Enter", why);
      menu_sep();
      menu_add_dis("d1", TR("Delete (move to trash)"), why, NULL, "Del", why);
      menu_add_dis("s1", TR("Select sessions to delete…"), why, NULL, "Space", why);
      for (i = 0; i < s_row_act_n; i++) s_menu_ids[i] = s_row_act[i].id;
      return;
    }
    /* 顺序和原型一致：打开 → 停止 → 删除 → 多选（状态不对的项直接不出现在菜单里）。
       项右边那小列是快捷键（Enter / Del / Ctrl+Z），和键盘 ↑↓+Enter 是同一条路。 */
    if (s->damaged) {
      const char* why = TR("Session file is damaged (missing header) and cannot be opened.");
      menu_add_dis("op", TR("Open"), why, NULL, "Enter", why);
    } else {
      menu_add_kbd("op", TR("Open"), s->path, NULL, "Enter");
      if (s->host_id == NULL || s->host_id[0] == '\0') {
        menu_add_kbd("rn", TR("Rename…"), s->path, NULL, "F2"); /* 远端会话暂不支持改名，不显示误导入口 */
        menu_add("mr", TR("Multi-agent review…"), s->path, NULL);
      }
    }
    menu_sep();
    if (st != SS_IDLE) {
      menu_add("st", st == SS_BUSY ? TR("Stop pi (will interrupt this run)") : TR("Stop pi"), s->path,
               NULL);
      menu_sep();
    }
    if (!s_sel_mode) {
      menu_add_kbd("d1", TR("Delete (move to trash)"), s->path, NULL, "Del");
      menu_add("s1", TR("Select sessions to delete…"), s->path, NULL);
    } else {
      if (s_sel_n > 0) {
        tk_snprintf(buf, sizeof(buf), TR("Delete selected (%d)"), (int)s_sel_n);
        menu_add_kbd("dd", buf, NULL, NULL, "Del");
      }
      menu_add("fn", TR("Finish selecting"), NULL, NULL);
    }
  } else if (p != NULL) {
    int32_t alive = 0, i2;
    for (i2 = 0; i2 < p->n; i2++) {
      if (p->items[i2] != NULL &&
          session_state_host(p->items[i2]->path, p->host_id) != SS_IDLE)
        alive++;
    }
    if (alive > 0) {
      tk_snprintf(buf, sizeof(buf), TR("Stop this project's pi (%d)"), (int)alive);
      menu_add("stp", buf, p->host_id, p->dir);
      menu_sep();
    }
    if (!s_sel_mode) {
      if (p->n > 0) {
        tk_snprintf(buf, sizeof(buf), TR("Delete all sessions in this project (%d)"), (int)p->n);
        menu_add_kbd("dp", buf, p->host_id, p->dir, "Del");
      }
      menu_add("sp", TR("Select this project's sessions"), p->host_id, p->dir);
    } else {
      menu_add("sp", TR("Add this project's sessions to the selection"), p->host_id, p->dir);
      if (s_sel_n > 0) {
        tk_snprintf(buf, sizeof(buf), TR("Delete selected (%d)"), (int)s_sel_n);
        menu_add_kbd("dd", buf, NULL, NULL, "Del");
      }
      menu_add("fn", TR("Finish selecting"), NULL, NULL);
    }
  } else {
    /* 侧栏空白处：先是“看”（重扫 / 选项目），再是“删”那一档 */
    menu_add_kbd("rf", TR("Refresh list"), NULL, NULL, "R");
    menu_add_kbd("fo", TR("Open project folder…"), NULL, NULL, "Ctrl+O");
    menu_sep();
    if (!s_sel_mode) {
      menu_add("sm", TR("Select sessions to delete…"), NULL, NULL);
    } else {
      if (s_sel_n > 0) {
        tk_snprintf(buf, sizeof(buf), TR("Delete selected (%d)"), (int)s_sel_n);
        menu_add_kbd("dd", buf, NULL, NULL, "Del");
      }
      menu_add("fn", TR("Finish selecting"), NULL, NULL);
    }
  }
  for (i = 0; i < s_row_act_n; i++) s_menu_ids[i] = s_row_act[i].id;
}

static void row_menu_show(const char* title, bool_t on_session, session_info_t* s, project_t* p) {
  list_menu_for(on_session, s, p);
  if (s_row_act_n <= 0) return;
  menu_show(title, s_row_act_n);
}

/* 聊天区右键菜单要记得鼠标点在哪（选区在不在都靠这两个坐标找那条消息） */
static int32_t s_chat_menu_x = 0;
static int32_t s_chat_menu_y = 0;

/* ==================== 会话改名 ==================== */
static char s_rename_path[1024] = "";

static void rename_commit(void) {
  widget_t* dlg = top_dialog("dlg_input");
  widget_t* ed = dlg == NULL ? NULL : widget_lookup(dlg, "ed_value", TRUE);
  char text[512] = {0};
  char* p = text;
  size_t len;
  if (ed != NULL) widget_get_text_utf8(ed, text, sizeof(text));
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  len = strlen(p);
  while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t' || p[len - 1] == '\r' || p[len - 1] == '\n')) {
    p[--len] = '\0';
  }
  if (len > 0 && s_rename_path[0] != '\0') {
    if (sessions_rename_file(s_rename_path, p)) {
      session_info_t* s = NULL;
      worker_t* w = worker_find(s_rename_path);
      if (w != NULL && pi_is_alive(w->pi)) {
        cJSON* cmd = cJSON_CreateObject();
        if (cmd != NULL) {
          cJSON_AddStringToObject(cmd, "type", "set_session_name");
          cJSON_AddStringToObject(cmd, "name", p);
          pi_send(w->pi, cmd, "rename");
        }
      }
      if (catalog_find_session(s_rename_path, &s) && s != NULL) {
        TKMEM_FREE(s->title);
        s->title = xstrdup(p);
      }
      if (a.session_path != NULL && path_same(a.session_path, s_rename_path)) {
        TKMEM_FREE(a.session_name);
        a.session_name = xstrdup(p);
        update_header();
      }
      refresh_sidebar_now();
      state_flash(TR("Session renamed"));
    }
  }
  s_rename_path[0] = '\0';
  if (dlg != NULL) window_close(dlg);
}

static ret_t on_rename_ok(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  rename_commit();
  return RET_OK;
}

static ret_t on_rename_cancel(void* ctx, event_t* e) {
  (void)ctx;
  s_rename_path[0] = '\0';
  return on_close_dialog(NULL, e);
}

static ret_t on_rename_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER) {
    rename_commit();
    return RET_STOP;
  }
  if (ke->key == TK_KEY_ESCAPE) {
    widget_t* dlg = top_dialog("dlg_input");
    s_rename_path[0] = '\0';
    if (dlg != NULL) window_close(dlg);
    return RET_STOP;
  }
  return RET_OK;
}

static void rename_session_open(const char* path) {
  session_info_t* s = NULL;
  widget_t* dlg;
  widget_t* ed;
  widget_t* ok_btn;
  widget_t* cancel_btn;
  if (path == NULL || path[0] == '\0') return;
  if (!catalog_find_session(path, &s) || s == NULL) return;
  tk_snprintf(s_rename_path, sizeof(s_rename_path), "%s", path);
  dlg = open_dialog("dlg_input");
  if (dlg == NULL) {
    s_rename_path[0] = '\0';
    return;
  }
  disable_im_recursive(dlg);
  set_dialog_text(dlg, "lb_title", TR("Rename session"));
  ed = widget_lookup(dlg, "ed_value", TRUE);
  if (ed != NULL) {
    if (s->title != NULL && s->title[0] != '\0') widget_set_text_utf8(ed, s->title);
    widget_set_focused(ed, TRUE);
    /* dlg_input 配了 open_im_when_focused="false"，仅设 focused 只接功能键（退格/回车），
     * 必须主动把输入法目标指到 ed，弹窗一开就能直接打字，不用先点一下输入框。 */
    input_method_request(input_method(), ed);
    widget_on(ed, EVT_KEY_DOWN, on_rename_key, NULL);
  }
  ok_btn = widget_lookup(dlg, "btn_ok", TRUE);
  cancel_btn = widget_lookup(dlg, "btn_cancel", TRUE);
  if (ok_btn != NULL) widget_on(ok_btn, EVT_CLICK, on_rename_ok, NULL);
  if (cancel_btn != NULL) widget_on(cancel_btn, EVT_CLICK, on_rename_cancel, NULL);
}

static void row_menu_act(const char* id) {
  row_act_t* act = row_act_find(id);
  if (act == NULL) return;

  if (tk_str_eq(act->id, "op")) {
    /* 右键菜单里也能打开会话（键盘/没准头的时候用） */
    session_info_t* s = NULL;
    if (act->path != NULL && catalog_find_session(act->path, &s) && s != NULL) open_session(s);
  } else if (tk_str_eq(act->id, "rn")) {
    rename_session_open(act->path);
  } else if (tk_str_eq(act->id, "mr")) {
    session_info_t* sm = NULL;
    if (act->path != NULL && catalog_find_session(act->path, &sm) && sm != NULL) {
      if (!(a.session_path != NULL && path_same(a.session_path, sm->path) &&
            host_same_id(a.session_host, sm->host_id)))
        open_session(sm);
      send_current_text(
          TR("Please run a heterogeneous multi-agent code review: call list_agents(includeRemote=true), "
             "then dispatch_task(mode=\"review\") to 1-3 available reviewers (agentKind != your own), "
             "collect structured findings with wait_turn, and iterate until APPROVE."));
    }
  } else if (tk_str_eq(act->id, "d1")) {
    char* one[1];
    one[0] = act->path;
    delete_or_ask(one, 1);
  } else if (tk_str_eq(act->id, "st")) {
    char* one[1];
    one[0] = act->path;
    if (session_state_auto(act->path) == SS_BUSY)
      ask_stop(one, 1); /* 正在跑 → 要确认（M03） */
    else
      do_stop(one, 1, FALSE); /* 只是开着 → 直接停，没损失 */
  } else if (tk_str_eq(act->id, "stp")) {
    char** list = NULL;
    int32_t n = 0, i = 0, busy = 0;
    collect_project_sessions(act->dir, act->path, &list, &n);
    for (i = 0; i < n; i++) {
      if (session_state_auto(list[i]) == SS_BUSY) busy++;
    }
    if (busy > 0)
      ask_stop(list, n);
    else
      do_stop(list, n, FALSE);
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
  } else if (tk_str_eq(act->id, "s1")) {
    s_sel_mode = TRUE;
    sel_add(act->path);
    sel_refresh();
  } else if (tk_str_eq(act->id, "sm")) {
    s_sel_mode = TRUE;
    sel_refresh();
  } else if (tk_str_eq(act->id, "sp")) {
    char** list = NULL;
    int32_t n = 0, i = 0;
    collect_project_sessions(act->dir, act->path, &list, &n);
    for (i = 0; i < n; i++) sel_add(list[i]);
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
    s_sel_mode = TRUE;
    sel_refresh();
  } else if (tk_str_eq(act->id, "dp")) {
    char** list = NULL;
    int32_t n = 0, i = 0;
    collect_project_sessions(act->dir, act->path, &list, &n);
    if (n > 0) delete_or_ask(list, n);
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
  } else if (tk_str_eq(act->id, "dd")) {
    if (s_sel_n > 0) delete_or_ask(s_sel, s_sel_n);
  } else if (tk_str_eq(act->id, "fn")) {
    s_sel_mode = FALSE;
    sel_clear();
    sel_refresh();
  } else if (tk_str_eq(act->id, "un")) {
    undo_last_delete();
  } else if (tk_str_eq(act->id, "rf")) {
    catalog_rescan();
  } else if (tk_str_eq(act->id, "fo")) {
    add_folder_start();
  } else if (tk_str_eq(act->id, "lf")) {
    pick_folder_and_open();
  } else if (act->id[0] == 'r' && act->id[1] == 'h') {
    remote_folder_open(act->path);
  } else if (tk_str_eq(act->id, "cc")) {
    /* 聊天区右键：复制拖选的那段 */
    if (chat_copy_selection(&a.chat)) state_flash(TR("Copied to clipboard"));
  } else if (tk_str_eq(act->id, "cm")) {
    /* 聊天区右键：复制鼠标点所在那条消息的原文 */
    if (chat_copy_message_at(&a.chat, s_chat_menu_x, s_chat_menu_y)) {
      state_flash(TR("Copied to clipboard"));
    } else {
      log_debug("piGui: 右键复制整条：这点没落在任何消息上\n");
    }
  }
}

/* ==================== 聊天区右键：复制 ====================
 * 这份 AWTK 里 SDL 的右键是 EVT_CONTEXT_MENU（main_loop_sdl.c 里右键抬起时发，
 * 是个 pointer_event_t，带窗口坐标），会往下找到最里面的控件再往上冒，
 * 挂在 sv_chat 上就能收到（行、代码块都不管这个事件）。
 * 选区不会被弄掉：右键不产生 pointer 按下，不会触发“点空白处清选区”。
 */
static ret_t on_chat_context(void* ctx, event_t* e) {
  pointer_event_t* pe = pointer_event_cast(e);
  int32_t i;
  (void)ctx;
  row_acts_free();
  if (chat_has_selection(&a.chat)) menu_add_kbd("cc", TR("Copy selection"), NULL, NULL, "Ctrl+C");
  menu_add("cm", TR("Copy message"), NULL, NULL);
  if (pe != NULL) {
    s_chat_menu_x = (int32_t)pe->x;
    s_chat_menu_y = (int32_t)pe->y;
    s_menu_x = s_chat_menu_x;
    s_menu_y = s_chat_menu_y;
  }
  log_debug("piGui: 聊天区右键菜单 x=%d y=%d 有选区=%d\n", s_chat_menu_x, s_chat_menu_y,
            (int)chat_has_selection(&a.chat));
  /* 键盘 ↑↓ 走菜单靠这张 id 表（侧栏那个菜单在 list_menu_for 里填，这里自己填） */
  for (i = 0; i < s_row_act_n; i++) s_menu_ids[i] = s_row_act[i].id;
  menu_show("", s_row_act_n);
  return RET_STOP;
}

static ret_t on_session_context(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (e != NULL) {
    pointer_event_t* p = (pointer_event_t*)e;
    s_menu_x = p->x;
    s_menu_y = p->y;
  }
  if (s == NULL) return RET_OK;
  log_debug("piGui: 右键会话行 %s\n", s->path == NULL ? "?" : s->path);
  /* 菜单顶上那行用会话标题；没标题就用和侧栅一样的“（无标题会话）”，
     不要拿文件名（那边写的是 (untitled session)，两处不一致会让人以为是两个东西） */
  {
    const char* ht = (s->title != NULL && s->title[0] != '\0') ? s->title : TR("(untitled session)");
    row_menu_show(ht, TRUE, s, NULL);
  }
  return RET_STOP;
}

static ret_t on_project_context(void* ctx, event_t* e) {
  project_t* p = ev_project(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (e != NULL) {
    pointer_event_t* pe = (pointer_event_t*)e;
    s_menu_x = pe->x;
    s_menu_y = pe->y;
  }
  if (p == NULL) return RET_OK;
  log_debug("piGui: 右键项目行 %s（会话 %d 个）\n", p->name == NULL ? "?" : p->name, (int)p->n);
  row_menu_show(p->name == NULL ? TR("Project") : p->name, FALSE, NULL, p);
  return RET_STOP;
}

static ret_t on_side_context(void* ctx, event_t* e) {
  (void)ctx;
  if (e != NULL) {
    pointer_event_t* p = (pointer_event_t*)e;
    s_menu_x = p->x;
    s_menu_y = p->y;
  }
  log_debug("piGui: 右键侧栏空白处\n");
  row_menu_show(TR("Sessions"), FALSE, NULL, NULL);
  return RET_STOP;
}

/* 鼠标正按在侧栏里（正在点会话行/拖滚动条）时不要重建行：list_item 靠根下时的 pressed
   标记发 EVT_CLICK，控件在按下和抬起之间被销毁，这次点击就丢了。 */
static bool_t sidebar_pointer_pressed(void) {
  widget_t* wm = window_manager();
  input_device_status_t* ids = NULL;
  widget_t* t = NULL;
  if (a.win == NULL || a.sv_sessions == NULL || wm == NULL) return FALSE;
  ids = window_manager_get_input_device_status(wm);
  if (ids == NULL || !ids->pressed) return FALSE;
  t = widget_find_target(a.win, window_manager_get_pointer_x(wm), window_manager_get_pointer_y(wm));
  while (t != NULL) {
    if (t == a.sv_sessions) return TRUE;
    t = t->parent;
  }
  return FALSE;
}

static void refresh_sidebar_now(void) {
  int32_t y = 4;
  int32_t i;
  int32_t row_no = 0; /* PIGUI_ROWS=1 时打出来，测试钩子按这个编号点行 */
  int32_t keep_off = 0;
  widget_t* sv = a.sv_sessions;
  widget_t* cur_row = NULL;
  widget_t* fl = widget_lookup(a.win, "filter", TRUE);
  if (sv == NULL) return;
  if (sidebar_pointer_pressed()) {
    a.sidebar_dirty = TRUE; /* 抬手后再重建 */
    return;
  }
  marquee_stop(); /* 销毁行控件前先停跑马灯，避免 s_mq_lb 悬空 */
  if (fl != NULL) {
    char buf[256] = {0};
    widget_get_text_utf8(fl, buf, sizeof(buf));
    TKMEM_FREE(a.filter_text);
    a.filter_text = xstrdup(buf);
  }

  /* 先把读到的滚动位置存下：chat_destroy_rows 把子控件全拆掉后，AWTK 排版时会把
   * virtual_h 重算成“没内容”（=sv->h），yoffset 当场被限到 0（scroll_view.c:119-122）——
   * 就是「长列表里勾一下，列表跳到开头」。重建完再按存下的位置装回去。 */
  {
    keep_off = (int32_t)SCROLL_VIEW(sv)->yoffset;
  }
  chat_destroy_rows(sv);

  /* 本机区域（点击「本机」标签一键折叠/展开全部本机项目与会话） */
  {
    int32_t local_cnt = 0;
    for (i = 0; i < a.catalog.n; i++) {
      project_t* p = a.catalog.v[i];
      if (p->host_id == NULL || p->host_id[0] == '\0') local_cnt++;
    }
    sidebar_add_section_toggle(sv, &y, "sec_local", TR("Local"), "side_section", s_local_collapsed,
                               local_cnt, on_local_section_click);
  }
  if (!s_local_collapsed) {
    for (i = 0; i < a.catalog.n; i++) {
      project_t* p = a.catalog.v[i];
      if (p->host_id != NULL && p->host_id[0] != '\0') continue;
      sidebar_add_project_entries(sv, &y, &row_no, p, &cur_row, FALSE);
    }
  }
  /* 再按远端主机分组：点击「远端主机」可一键折叠/展开所有远端；每台机器也可独立折叠 */
  {
    bool_t any_remote = FALSE;
    int32_t host_cnt = 0;
    int32_t first_group = TRUE;
    for (i = 0; i < a.catalog.n; i++) {
      project_t* p = a.catalog.v[i];
      int32_t k;
      bool_t seen = FALSE;
      if (p->host_id == NULL || p->host_id[0] == '\0') continue;
      for (k = 0; k < i; k++) {
        project_t* prev = a.catalog.v[k];
        if (prev->host_id != NULL && tk_str_eq(prev->host_id, p->host_id)) {
          seen = TRUE;
          break;
        }
      }
      if (!seen) host_cnt++;
    }
    for (i = 0; i < a.catalog.n; i++) {
      project_t* p = a.catalog.v[i];
      int32_t k;
      bool_t seen = FALSE;
      if (p->host_id == NULL || p->host_id[0] == '\0') continue;
      if (!any_remote) {
        widget_t* sep;
        any_remote = TRUE;
        y += SC(6);
        sep = view_create(sv, SC(12), y, tk_max(SC(20), sv->w - SC(24)), 1);
        if (sep != NULL) {
          widget_use_style(sep, "hairline");
          widget_set_sensitive(sep, FALSE);
        }
        y += SC(8);
        sidebar_add_section_toggle(sv, &y, "sec_remote", TR("Remote hosts"), "side_section_remote",
                                   s_remote_all_collapsed, host_cnt, on_remote_section_click);
        y += SC(2);
        if (s_remote_all_collapsed) break;
      }
      for (k = 0; k < i; k++) {
        project_t* prev = a.catalog.v[k];
        if (prev->host_id != NULL && tk_str_eq(prev->host_id, p->host_id)) {
          seen = TRUE;
          break;
        }
      }
      if (seen) continue;
      if (!first_group) y += SC(4);
      first_group = FALSE;
      {
        int32_t gy = y;
        widget_t* panel = sidebar_add_remote_panel(sv, gy);
        sidebar_add_remote_host_header(sv, &y, p->host_id);
        if (!remote_host_is_collapsed(p->host_id)) {
          for (k = 0; k < a.catalog.n; k++) {
            project_t* q = a.catalog.v[k];
            if (q->host_id == NULL || !tk_str_eq(q->host_id, p->host_id)) continue;
            sidebar_add_project_entries(sv, &y, &row_no, q, &cur_row, TRUE);
          }
        }
        sidebar_finish_remote_panel(panel, gy, y - gy);
      }
    }
  }

  update_side_foot();

  scroll_view_set_virtual_h(sv, y + 10);

  /* 重建前读到哪儿，重建后还在那儿（删一条之后不会整列跳回开头） */
  if (keep_off > y + 10 - sv->h) keep_off = tk_max(0, y + 10 - sv->h);
  if (keep_off != (int32_t)SCROLL_VIEW(sv)->yoffset) scroll_view_set_offset(sv, 0, keep_off);

  /* 只有真的是“刚打开/切了会话”才把当前会话行滚进可视区。
     以前每次刷新都滚：多选模式下点一下勾也要刷新，列表就跳到当前会话那行（长列表里
     当前会话基本在顶上）——看上去就是“选中一次刷新一次、还跳到开头”。 */
  if (a.side_focus_row && cur_row != NULL && cur_row->parent == sv) {
    int32_t off = (int32_t)SCROLL_VIEW(sv)->yoffset;
    if (cur_row->y < off) {
      scroll_view_set_offset(sv, 0, cur_row->y - 6);
    } else if (cur_row->y + cur_row->h > off + sv->h) {
      scroll_view_set_offset(sv, 0, cur_row->y + cur_row->h - sv->h);
    }
  }

  a.side_focus_row = FALSE;
  sv_sync_bar(sv, y + 10); /* 行多了要告诉滚动条现在多高，不然滑块位置不对 */
  style_scale_apply_tree(sv); /* 侧栏行是动态建的，字号得按当前比例盖一遍 */
  widget_invalidate_force(sv, NULL);
  a.sidebar_dirty = FALSE;
}

static void catalog_rescan(void) {
  typedef struct _kept_proj_t {
    char* dir;
    char* host;
    bool_t added;
    bool_t collapsed;
  } kept_proj_t;
  int32_t i;
  kept_proj_t* kept = NULL;
  int32_t n_kept = 0;

  /* 保留用户手动添加的项目 + 所有项目的折叠状态（本机/远端）：
     - 刚选的新远程文件夹还没有会话，远端缓存里暂时没有它，不保留就会掉出侧栏；
     - 重扫时把 collapsed 也带上：否则点了折叠还没等下一次刷新（远端会话未落盘时的补扫等）
       状态就被重置成展开，表现为“其他文件夹折叠不了”。已删除的远端主机不再保留。 */
  for (i = 0; i < a.catalog.n; i++) {
    project_t* p = a.catalog.v[i];
    bool_t remote = (p->host_id != NULL && p->host_id[0] != '\0') ? TRUE : FALSE;
    if ((p->added || p->collapsed) && (!remote || remote_host_find(p->host_id) != NULL)) n_kept++;
  }
  if (n_kept > 0) {
    kept = (kept_proj_t*)TKMEM_ZALLOCN(kept_proj_t, n_kept);
    for (i = 0, n_kept = 0; i < a.catalog.n; i++) {
      project_t* p = a.catalog.v[i];
      bool_t remote = (p->host_id != NULL && p->host_id[0] != '\0') ? TRUE : FALSE;
      if ((p->added || p->collapsed) && (!remote || remote_host_find(p->host_id) != NULL)) {
        kept[n_kept].dir = xstrdup(p->dir);
        kept[n_kept].host = remote ? xstrdup(p->host_id) : NULL;
        kept[n_kept].added = p->added;
        kept[n_kept].collapsed = p->collapsed;
        n_kept++;
      }
    }
  }

  /* 不在 scan 这里销毁行：refresh_sidebar_now 会销毁重建；若此刻鼠标正按在行上，
     它会延后一拍，旧行靠 spath 属性还能查新 catalog，不能先把行拆掉 */
  catalog_free(&(a.catalog));
  catalog_init(&(a.catalog));
  catalog_scan(&(a.catalog));
  catalog_merge_remote_cache(&(a.catalog));
  for (i = 0; i < n_kept; i++) {
    project_t* p = catalog_find_project_host(&(a.catalog), kept[i].dir, kept[i].host);
    if (p == NULL && kept[i].added)
      p = catalog_add_project_host(&(a.catalog), kept[i].dir, kept[i].host);
    if (p != NULL) {
      if (kept[i].added) p->added = TRUE;
      if (kept[i].collapsed) p->collapsed = TRUE;
    }
    TKMEM_FREE(kept[i].dir);
    TKMEM_FREE(kept[i].host);
  }
  TKMEM_FREE(kept);
  refresh_sidebar_now();
}

