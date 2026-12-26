/* 未安装 pi 一键安装横条与无模型引导 */
/* ==================== 未安装 pi：一键安装横条与实时进度日志 ==================== */

static item_t* find_item_by_uid(int64_t uid) {
  int32_t i;
  if (uid <= 0) return NULL;
  for (i = a.tr.n - 1; i >= 0; i--) {
    if (a.tr.v[i] != NULL && a.tr.v[i]->uid == uid) return a.tr.v[i];
  }
  return NULL;
}

static ret_t on_install_pi_click(void* ctx, event_t* e) {
  char* err = NULL;
  bool_t need_node = !installer_has_node();
  installer_plan_t plan;
  (void)ctx;
  (void)e;
  if (s_pi_inst != NULL) return RET_OK;
  installer_plan_init(&plan);
  if (need_node) {
    s_pi_inst = installer_node_start(&plan, &err);
    s_install_mode = 1;
    tk_snprintf(s_node_install_dir, sizeof(s_node_install_dir), "%s", plan.dir);
  } else {
    s_pi_inst = installer_pi_start(&err);
    s_install_mode = 2;
  }
  if (s_pi_inst == NULL) {
    const char* msg = (err != NULL && err[0] != '\0') ? err : TR("Failed to start the installer process.");
    s_install_mode = 0;
    add_system_item(msg);
    state_flash(msg);
    TKMEM_FREE(err);
    installer_plan_clear(&plan);
    return RET_OK;
  }
  if (need_node && plan.dir[0] != '\0') {
    char note[512];
    if (plan.drive_low) {
      tk_snprintf(note, sizeof(note),
                  TR("C: drive has less than 4 GB free (%.1f GB available). Because Node.js and npm cache require substantial space, installing to %s instead."),
                  plan.drive_free_gb, plan.dir);
    } else {
      tk_snprintf(note, sizeof(note), TR("Installing Node.js to %s (C: drive has %.1f GB free)."),
                  plan.dir, plan.drive_free_gb);
    }
    add_system_item(note);
  }
  {
    /* 在聊天区建一条默认展开的工具行，实时流式输出安装过程（支持滚屏与选字复制） */
    item_t* it = tr_append(&(a.tr), IT_TOOL, need_node ? "node-install" : "pi-install");
    if (it != NULL) {
      if (need_node) {
        it->tool = xstrdup((plan.tool != NULL && plan.tool[0] != '\0') ? plan.tool : "node");
        if (plan.meta != NULL) sb_append(&(it->meta), plan.meta);
        if (plan.dir[0] != '\0') {
          if (plan.drive_low) {
            sb_appendf(&(it->result),
                       TR("C: drive has less than 4 GB free (%.1f GB available). Because Node.js and npm cache require substantial space, installing to %s instead."),
                       plan.drive_free_gb, plan.dir);
          } else {
            sb_appendf(&(it->result), TR("Installing Node.js to %s (C: drive has %.1f GB free)."),
                       plan.dir, plan.drive_free_gb);
          }
          sb_append(&(it->result), "\n\n");
        }
      } else {
        char* custom = platform_get_env("PIGUI_PI_INSTALL_CMD");
        it->tool = xstrdup("npm");
        sb_append(&(it->meta), (custom != NULL && custom[0] != '\0')
                                   ? custom
                                   : "install -g @earendil-works/pi-coding-agent");
        TKMEM_FREE(custom);
      }
      it->status = ST_RUNNING;
      it->expanded = TRUE;
      it->start_ms = now_ms();
      it->dirty = TRUE;
      s_install_uid = it->uid;
      a.chat.follow = TRUE;
      a.chat_dirty = TRUE;
    }
  }
  installer_plan_clear(&plan);
  if (s_lbInstall != NULL) {
    set_text_safe(s_lbInstall, need_node ? TR("Installing Node.js… (see progress log above)")
                                         : TR("Installing pi… (see progress log above)"));
  }
  if (s_btnInstall != NULL) {
    set_text_safe(s_btnInstall, TR("Installing…"));
    widget_set_enable(s_btnInstall, FALSE);
  }
  relayout_window();
  set_state(need_node ? TR("· installing Node.js…") : TR("· installing pi…"));
  return RET_OK;
}

static void install_bar_ensure(void) {
  widget_t* content = a.win == NULL ? NULL : widget_lookup(a.win, "content", TRUE);
  if (s_wInstallBar != NULL || content == NULL) return;
  s_wInstallBar = view_create(content, SC(12), SC(12), SC(420), SC(44));
  if (s_wInstallBar == NULL) return;
  widget_set_name(s_wInstallBar, "install_bar");
  widget_use_style(s_wInstallBar, "undo");
  s_lbInstall = label_create(s_wInstallBar, SC(12), 0, SC(240), SC(44));
  if (s_lbInstall != NULL) {
    widget_use_style(s_lbInstall, "side_action");
    widget_set_prop_bool(s_lbInstall, WIDGET_PROP_ELLIPSES, TRUE);
  }
  s_btnInstall = button_create(s_wInstallBar, 0, SC(5), SC(104), SC(34));
  if (s_btnInstall != NULL) {
    widget_set_name(s_btnInstall, "btn_install_pi");
    widget_use_style(s_btnInstall, "send");
    set_text_safe(s_btnInstall, TR("Install pi"));
    widget_on(s_btnInstall, EVT_CLICK, on_install_pi_click, NULL);
  }
  style_scale_apply_tree(s_wInstallBar);
  widget_set_visible(s_wInstallBar, FALSE);
  widget_set_sensitive(s_wInstallBar, FALSE);
}

static void install_bar_show(const char* dir) {
  install_bar_ensure();
  if (s_wInstallBar == NULL) return;
  if (dir != NULL && dir[0] != '\0') tk_snprintf(s_install_dir, sizeof(s_install_dir), "%s", dir);
  if (s_pi_inst == NULL) {
    bool_t need_node = !installer_has_node();
    if (s_lbInstall != NULL) {
      set_text_safe(s_lbInstall,
                    need_node
                        ? TR("Node.js is not installed (required by pi). Click Install Node.js first.")
                        : TR("pi is not installed. Click Install to install it via npm."));
    }
    if (s_btnInstall != NULL) {
      set_text_safe(s_btnInstall, need_node ? TR("Install Node.js") : TR("Install pi"));
      widget_set_enable(s_btnInstall, TRUE);
    }
  }
  widget_set_visible(s_wInstallBar, TRUE);
  widget_set_sensitive(s_wInstallBar, TRUE);
  relayout_window();
  widget_invalidate_force(s_wInstallBar, NULL);
}

static void install_bar_hide(void) {
  if (s_wInstallBar != NULL) {
    widget_set_visible(s_wInstallBar, FALSE);
    widget_set_sensitive(s_wInstallBar, FALSE);
  }
}

static void install_poll_step(void) {
  sb_t chunk;
  bool_t done = FALSE;
  int32_t code = 0;
  if (s_pi_inst == NULL) return;
  sb_init(&chunk);
  if (installer_poll(s_pi_inst, &chunk, &done, &code)) {
    item_t* it = find_item_by_uid(s_install_uid);
    if (chunk.len > 0 && it != NULL) {
      sb_append_n(&(it->result), sb_str(&chunk), chunk.len);
      it->dirty = TRUE;
      a.chat_dirty = TRUE;
    }
    if (done) {
      int32_t finished_mode = s_install_mode;
      installer_close(s_pi_inst);
      s_pi_inst = NULL;
      s_install_mode = 0;
      if (code != 0 && finished_mode == 2) {
        /* npm 安装 pi 失败时，自动切换为 pi 官方安装脚本兜底 */
        char* fb_err = NULL;
        installer_task_t* fb = installer_pi_script_start(&fb_err);
        if (fb != NULL) {
          s_pi_inst = fb;
          s_install_mode = 3;
          if (it != NULL) {
            sb_appendf(&(it->result), "\n[exit code %d]\n%s\n\n", (int)code,
                       TR("npm install failed. Falling back to the official pi installer (https://pi.dev/install.ps1)…"));
            it->status = ST_RUNNING;
            it->dirty = TRUE;
            a.chat_dirty = TRUE;
          }
          add_system_item(TR("npm install failed. Falling back to the official pi installer (https://pi.dev/install.ps1)…"));
          if (s_lbInstall != NULL) {
            set_text_safe(s_lbInstall, TR("npm failed — trying official pi installer…"));
          }
          set_state(TR("· installing pi…"));
          relayout_window();
          sb_free(&chunk);
          return;
        }
        if (fb_err != NULL) {
          if (it != NULL) sb_appendf(&(it->result), "\n%s\n", fb_err);
          TKMEM_FREE(fb_err);
        }
      }
      if (it != NULL) {
        it->end_ms = now_ms();
        it->status = (code == 0) ? ST_DONE : ST_ERROR;
        if (code != 0) sb_appendf(&(it->result), "\n[exit code %d]\n", (int)code);
        it->dirty = TRUE;
        a.chat_dirty = TRUE;
      }
      if (code == 0) {
        char done_msg[512];
        if (finished_mode == 1) {
          if (s_node_install_dir[0] != '\0') {
            tk_snprintf(done_msg, sizeof(done_msg),
                        TR("Node.js installed to %s! Now click Install pi."), s_node_install_dir);
          } else {
            tk_snprintf(done_msg, sizeof(done_msg), "%s",
                        TR("Node.js installed! Now click Install pi."));
          }
        } else {
          tk_snprintf(done_msg, sizeof(done_msg), "%s", TR("pi installed successfully!"));
        }
        if (it != NULL) {
          sb_appendf(&(it->result), "\n✓ %s\n", done_msg);
          it->dirty = TRUE;
          a.chat_dirty = TRUE;
        }
        if (finished_mode == 1) {
          /* Node.js 刚装完：立刻切到「安装 pi」步骤 */
          set_state(TR("· ready"));
          state_flash(done_msg);
          add_system_item(done_msg);
          install_bar_show(s_install_dir);
        } else {
          install_bar_hide();
          if (s_install_dir[0] != '\0') {
            add_system_item(TR("pi installed successfully! Starting pi…"));
            state_flash(TR("pi installed! Starting…"));
            start_process(s_install_dir);
          } else if (a.cwd != NULL) {
            add_system_item(TR("pi installed successfully! Starting pi…"));
            state_flash(TR("pi installed! Starting…"));
            start_process(a.cwd);
          } else {
            set_state(TR("· ready"));
            state_flash(TR("pi installed successfully!"));
            add_system_item(TR("pi installed successfully! Click the folder button (top-left) to open a project and start chatting."));
          }
        }
      } else {
        set_state(TR("· install failed"));
        if (s_lbInstall != NULL) {
          set_text_safe(s_lbInstall, TR("Installation failed. Check the log above and retry."));
        }
        if (s_btnInstall != NULL) {
          set_text_safe(s_btnInstall, TR("Retry install"));
          widget_set_enable(s_btnInstall, TRUE);
        }
        relayout_window();
      }
    }
  }
  sb_free(&chunk);
}

/* ==================== 未检测到模型配置：引导使用 Strata 或打开 pi 配置控制台 ==================== */

static ret_t on_no_model_strata_yes(void* ctx, event_t* e) {
  (void)ctx;
  platform_open_url("https://stratallm.org");
  add_system_item(TR("Opened Strata official website: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)"));
  state_flash(TR("Opened https://stratallm.org"));
  return on_close_dialog(NULL, e);
}

static ret_t on_no_model_strata_no(void* ctx, event_t* e) {
  char* err = NULL;
  (void)ctx;
  if (installer_open_config_console(a.cwd, &err)) {
    add_system_item(TR("Opened pi configuration console. After configuring your model / API key (e.g. /login), click Refresh or reopen your project."));
    state_flash(TR("Opened pi configuration console"));
  } else {
    const char* msg = (err != NULL && err[0] != '\0') ? err : TR("Failed to open the pi configuration console.");
    add_system_item(msg);
    state_flash(msg);
  }
  TKMEM_FREE(err);
  return on_close_dialog(NULL, e);
}

static void prompt_no_models_dialog(void) {
  widget_t* dlg;
  widget_t* b_ok;
  widget_t* b_cancel;
  if (s_no_model_prompted) return;
  s_no_model_prompted = TRUE;
  add_system_item(TR("No AI models configured in pi. Local inference engine Strata: https://stratallm.org"));
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return;
  set_dialog_text(dlg, "lb_title", TR("No AI models configured"));
  set_dialog_text(dlg, "lb_msg",
                  TR("No model configuration was found in pi.\nWould you like to use the local inference engine Strata?\nOfficial website: https://stratallm.org\n\nChoose \"Use Strata\" to open Strata's website, or \"Configure pi\" to launch the pi console for model setup."));
  widget_set_text_utf8(dlg, TR("No AI models configured"));
  b_ok = widget_lookup(dlg, "btn_ok", TRUE);
  b_cancel = widget_lookup(dlg, "btn_cancel", TRUE);
  if (b_ok != NULL) {
    widget_set_text_utf8(b_ok, TR("Use Strata"));
    widget_on(b_ok, EVT_CLICK, on_no_model_strata_yes, NULL);
  }
  if (b_cancel != NULL) {
    widget_set_text_utf8(b_cancel, TR("Configure pi"));
    widget_on(b_cancel, EVT_CLICK, on_no_model_strata_no, NULL);
  }
  dlg_fit(dlg);
}

static ret_t undo_tick(const timer_info_t* timer) {
  if (s_wUndo != NULL && s_wUndo->visible && !s_undo_paused) {
    s_undo_left -= (int32_t)timer->duration;
    if (s_undo_left <= 0) {
      /* 过期只收起这条：撤销栈不过期，右键菜单里还有「撤销刚才的删除」，
         回收路径也已经写到会话记录里了 */
      undo_bar_hide();
      log_debug("piGui: 撤销条过期（回收文件还在，菜单里还能撤）\n");
    }
  }
  return RET_REPEAT;
}

static ret_t on_undo_hover_in(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_undo_paused = TRUE;
  return RET_OK;
}

static ret_t on_undo_hover_out(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_undo_paused = FALSE;
  return RET_OK;
}

/* 把最近一批删的会话从回收目录放回原位（不覆盖同名）。菜单和撤销条都用这个。 */
static int32_t undo_last_delete(void) {
  int32_t i = 0, back = 0, fail = 0;
  bool_t remote_touched = FALSE;
  char dst[1024];
  for (i = 0; i < s_undo_n; i++) {
    dst[0] = '\0';
    if (s_undo[i].to == NULL || s_undo[i].from == NULL) continue;
    if (s_undo[i].host != NULL && s_undo[i].host[0] != '\0') {
      const remote_host_t* rh = remote_host_find(s_undo[i].host);
      char* restored = NULL;
      char* err = NULL;
      if (rh != NULL &&
          remote_undelete_session(rh, s_undo[i].to, s_undo[i].from, &restored, &err)) {
        back++;
        remote_touched = TRUE;
      } else {
        fail++;
        log_warn("piGui: 还原远程会话失败 %s: %s\n", s_undo[i].from == NULL ? "?" : s_undo[i].from,
                 err == NULL ? "?" : err);
      }
      TKMEM_FREE(restored);
      TKMEM_FREE(err);
    } else if (sessions_undelete(s_undo[i].to, s_undo[i].from, dst, sizeof(dst))) {
      back++;
    } else {
      fail++;
    }
  }
  undo_clear();
  undo_bar_hide();
  if (remote_touched) remote_catalog_refresh_async();
  catalog_rescan(); /* 保留手动添加项目/文件夹折叠状态；内部会 refresh_sidebar_now */
  sel_refresh();    /* 同步多选条：剪掉已不存在的选中、刷计数/按钮状态 */
  update_side_foot();
  log_debug("piGui: 撤销删除 回=%d 败=%d\n", (int)back, (int)fail);
  if (back > 0) add_system_item_f(TR("Restored %d session(s)."), (int)back);
  else if (fail > 0) add_system_item(TR("Could not restore the session file."));
  return back;
}

static ret_t on_btn_undo(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  log_debug("piGui: 按了撤销条的「撤销」\n");
  undo_last_delete();
  return RET_STOP;
}

