/**
 * \file installer.c
 * \brief Node.js / pi 的检测、安装计划与安装进程管理。
 *
 * 平台差异（winget/brew/powershell/curl、盘符和安装目录）在 awtk 的 platform_* 里，
 * 这里只负责拼装安装任务、采集输出和错误提示。
 */
#include "installer.h"
#include "pi_launch.h"
#include "app_log.h"
#include "i18n.h"
#include "util.h"

#include "tkc/log.h"
#include "tkc/mutex.h"
#include "tkc/process.h"
#include "tkc/thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void installer_plan_init(installer_plan_t* plan) {
  if (plan == NULL) return;
  memset(plan, 0, sizeof(*plan));
}

void installer_plan_clear(installer_plan_t* plan) {
  if (plan == NULL) return;
  TKMEM_FREE(plan->tool);
  TKMEM_FREE(plan->meta);
  installer_plan_init(plan);
}

bool_t installer_has_node(void) {
  if (platform_env_get_bool("PIGUI_SIMULATE_NO_NODE")) return FALSE;
  {
    char* n = pi_find_node_bin();
    char* m = platform_find_in_path("npm");
    bool_t ok = (n != NULL && m != NULL);
    TKMEM_FREE(n);
    TKMEM_FREE(m);
    return ok;
  }
}

bool_t installer_pi_installed(void) {
  if (platform_env_get_bool("PIGUI_SIMULATE_NO_PI")) return FALSE;
  {
    char* desc = NULL;
    char** argv = pi_build_argv(NULL, TRUE, &desc);
    bool_t ok = (argv != NULL);
    pi_free_argv(argv);
    TKMEM_FREE(desc);
    return ok;
  }
}

/* 过滤 npm 输出里的 ANSI 颜色/光标转义序列，让界面里的安装日志干净可读 */
static void install_append_clean(sb_t* dst, const char* src, size_t n) {
  size_t i = 0;
  while (i < n) {
    unsigned char c = (unsigned char)src[i];
    if (c == 0x1B && i + 1 < n && src[i + 1] == '[') {
      i += 2;
      while (i < n && !((src[i] >= 'A' && src[i] <= 'Z') || (src[i] >= 'a' && src[i] <= 'z'))) i++;
      if (i < n) i++;
      continue;
    }
    if (c == '\r') {
      if (i + 1 < n && src[i + 1] == '\n') {
        i++;
        continue;
      }
      sb_append_n(dst, "\n", 1);
      i++;
      continue;
    }
    if (c == '\n' || c == '\t' || c >= 0x20) {
      sb_append_n(dst, (const char*)&src[i], 1);
    }
    i++;
  }
}

struct _installer_task_t {
  sb_t buf;
  bool_t done;
  int32_t exit_code;
  tk_mutex_t* mu;
  tk_thread_t* th;
  tk_process_t* proc;
};

static void* install_reader_thread(void* arg) {
  installer_task_t* inst = (installer_task_t*)arg;
  char chunk[2048];
  int32_t got = 0;
  int32_t ec = 1;
  while ((got = tk_process_read(inst->proc, chunk, (int32_t)sizeof(chunk))) > 0) {
    tk_mutex_lock(inst->mu);
    install_append_clean(&inst->buf, chunk, (size_t)got);
    tk_mutex_unlock(inst->mu);
  }
  if (tk_process_wait_exit(inst->proc, 10000)) {
    if (tk_process_get_exit_code(inst->proc, &ec)) {
      ec = ec == 0 ? 0 : 1;
    } else {
      ec = 1;
    }
  } else {
    ec = 1;
  }
  tk_mutex_lock(inst->mu);
  inst->exit_code = ec;
  inst->done = TRUE;
  tk_mutex_unlock(inst->mu);
  return NULL;
}

static installer_task_t* install_wrap_process(tk_process_t* proc, char** err_msg) {
  installer_task_t* inst;
  if (proc == NULL) {
    if (err_msg != NULL && *err_msg == NULL) *err_msg = xstrdup(TR("Failed to start the installer process."));
    return NULL;
  }
  inst = TKMEM_ZALLOC(installer_task_t);
  if (inst == NULL) {
    tk_process_destroy(proc);
    return NULL;
  }
  inst->mu = tk_mutex_create();
  if (inst->mu == NULL) {
    tk_process_destroy(proc);
    TKMEM_FREE(inst);
    return NULL;
  }
  sb_init(&inst->buf);
  inst->proc = proc;
  inst->th = tk_thread_create(install_reader_thread, inst);
  if (inst->th == NULL || tk_thread_start(inst->th) != RET_OK) {
    if (inst->th != NULL) tk_thread_destroy(inst->th);
    tk_process_terminate(inst->proc);
    tk_process_destroy(inst->proc);
    tk_mutex_destroy(inst->mu);
    sb_free(&inst->buf);
    TKMEM_FREE(inst);
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to start the installer process."));
    return NULL;
  }
  return inst;
}

/* 通过系统 shell 启动安装命令（stdout+stderr 合并），可选把目录加到 PATH 前面 */
static installer_task_t* install_spawn_shell(const char* cmdline, const char* path_prefix,
                                         char** err_msg) {
  tk_process_t* proc = NULL;
  char** env = NULL;
  char* full = NULL;
  ret_t ret;
  if (err_msg != NULL) *err_msg = NULL;
  if (cmdline == NULL) return NULL;
  proc = tk_process_create();
  if (proc == NULL) return NULL;
  env = platform_create_child_env(path_prefix);
  full = xstrdupf("%s 2>&1", cmdline);
  if (full == NULL) {
    platform_free_env(env);
    tk_process_destroy(proc);
    return NULL;
  }
  ret = tk_process_start_shell(proc, NULL, full, env, NULL, err_msg);
  TKMEM_FREE(full);
  platform_free_env(env);
  if (ret != RET_OK) {
    tk_process_destroy(proc);
    return NULL;
  }
  return install_wrap_process(proc, err_msg);
}

/* 直接 exec 启动（不经 shell） */
static installer_task_t* install_spawn_argv(char* const* argv, const char* path_prefix,
                                        char** err_msg) {
  tk_process_t* proc = NULL;
  char** env = NULL;
  ret_t ret;
  if (err_msg != NULL) *err_msg = NULL;
  proc = tk_process_create();
  if (proc == NULL) return NULL;
  env = platform_create_child_env(path_prefix);
  ret = tk_process_start(proc, NULL, argv, env, NULL, err_msg);
  platform_free_env(env);
  if (ret != RET_OK) {
    tk_process_destroy(proc);
    return NULL;
  }
  return install_wrap_process(proc, err_msg);
}

static bool_t installer_node_plan(installer_plan_t* plan, char** out_cmd, char** err_msg) {
  char* custom = platform_get_env("PIGUI_NODE_INSTALL_CMD");
  char* tool = NULL;
  char* meta = NULL;
  char* cmd = NULL;
  char dir[256] = "";
  bool_t drive_low = FALSE;
  double drive_free_gb = 0.0;
  platform_install_result_t res;

  if (out_cmd != NULL) *out_cmd = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (plan != NULL) {
    installer_plan_init(plan);
  }
  if (custom != NULL && custom[0] != '\0') {
    cmd = tk_strdup(custom);
    tool = tk_strdup("custom");
    meta = tk_strdup(custom);
    TKMEM_FREE(custom);
    custom = NULL;
  } else {
    TKMEM_FREE(custom);
    res = platform_nodejs_install_plan(dir, sizeof(dir), &drive_low, &drive_free_gb, &tool, &meta,
                                       &cmd);
    if (res != PLATFORM_INSTALL_OK || cmd == NULL) {
      TKMEM_FREE(tool);
      TKMEM_FREE(meta);
      TKMEM_FREE(cmd);
      if (err_msg != NULL) {
        if (res == PLATFORM_INSTALL_NO_WINGET) {
          *err_msg = tk_strdup(TR("winget not found. Opened https://nodejs.org/ in your browser — install Node.js LTS, then restart piGui."));
        } else if (res == PLATFORM_INSTALL_NO_BREW) {
          *err_msg = tk_strdup(TR("Homebrew not found. Opened https://nodejs.org/ — install Node.js LTS, then restart piGui."));
        } else {
          *err_msg = tk_strdup(TR("Node.js / npm not found. Install Node.js (https://nodejs.org) first, then try again."));
        }
      }
      return FALSE;
    }
  }
  if (plan != NULL) {
    tk_snprintf(plan->dir, sizeof(plan->dir), "%s", dir);
    plan->drive_low = drive_low;
    plan->drive_free_gb = drive_free_gb;
    plan->tool = tool;
    plan->meta = meta;
  } else {
    TKMEM_FREE(tool);
    TKMEM_FREE(meta);
  }
  if (out_cmd != NULL) {
    *out_cmd = cmd;
  } else {
    TKMEM_FREE(cmd);
  }
  return TRUE;
}

installer_task_t* installer_node_start(installer_plan_t* plan, char** err_msg) {
  char* cmdline = NULL;
  installer_task_t* inst = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (!installer_node_plan(plan, &cmdline, err_msg)) return NULL;
  if (plan != NULL && plan->drive_low && plan->dir[0] != '\0') {
    pi_save_custom_node_dir(plan->dir);
    app_logf("步骤：C 盘剩余空间 %.1f GB (< 4 GB)，自动将 Node.js 安装到 %s",
             plan->drive_free_gb, plan->dir);
  } else if (plan != NULL && plan->dir[0] != '\0') {
    app_logf("步骤：C 盘剩余空间 %.1f GB，将 Node.js 安装到默认目录", plan->drive_free_gb);
  }
  inst = install_spawn_shell(cmdline, NULL, err_msg);
  TKMEM_FREE(cmdline);
  return inst;
}

installer_task_t* installer_pi_start(char** err_msg) {
  char* custom = platform_get_env("PIGUI_PI_INSTALL_CMD");
  char* npm = NULL;
  installer_task_t* inst = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (custom != NULL && custom[0] != '\0') {
    inst = install_spawn_shell(custom, NULL, err_msg);
    TKMEM_FREE(custom);
    return inst;
  }
  TKMEM_FREE(custom);
  npm = platform_find_in_path("npm");
  if (npm == NULL) {
    if (err_msg != NULL) {
      *err_msg = tk_strdup(TR("Node.js / npm not found. Install Node.js (https://nodejs.org) first, then try again."));
    }
    return NULL;
  }
  {
    char* npm_dir = path_parent(npm);
    char* argv[] = {npm, (char*)"install", (char*)"-g", (char*)"@earendil-works/pi-coding-agent",
                    NULL};
    inst = install_spawn_argv(argv, npm_dir, err_msg);
    TKMEM_FREE(npm_dir);
  }
  TKMEM_FREE(npm);
  return inst;
}

installer_task_t* installer_pi_script_start(char** err_msg) {
  char* cmdline = platform_build_pi_install_command();
  installer_task_t* inst = NULL;
  if (cmdline == NULL) {
    if (err_msg != NULL) *err_msg = tk_strdup(TR("Failed to start the installer process."));
    return NULL;
  }
  inst = install_spawn_shell(cmdline, NULL, err_msg);
  TKMEM_FREE(cmdline);
  return inst;
}

bool_t installer_open_config_console(const char* cwd, char** err_msg) {
  char* describe = NULL;
  char** argv = NULL;
  char** env = NULL;
  char* node = NULL;
  char* node_dir = NULL;
  bool_t ok = FALSE;
  if (err_msg != NULL) *err_msg = NULL;
  argv = pi_build_argv(NULL, FALSE, &describe);
  if (argv == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to open the pi configuration console."));
    return FALSE;
  }
  node = pi_find_node_bin();
  node_dir = node != NULL ? path_parent(node) : NULL;
  env = platform_create_child_env(node_dir);
  ok = platform_open_terminal(cwd, argv, env);
  platform_free_env(env);
  TKMEM_FREE(node_dir);
  TKMEM_FREE(node);
  pi_free_argv(argv);
  TKMEM_FREE(describe);
  if (!ok) {
    log_warn("piGui: 打开 pi 配置控制台失败\n");
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to open the pi configuration console."));
  }
  return ok;
}

bool_t installer_poll(installer_task_t* inst, sb_t* out_text, bool_t* out_done, int32_t* out_code) {
  bool_t got = FALSE;
  if (inst == NULL) return FALSE;
  tk_mutex_lock(inst->mu);
  if (inst->buf.len > 0) {
    if (out_text != NULL) sb_append_n(out_text, sb_str(&inst->buf), inst->buf.len);
    sb_clear(&inst->buf);
    got = TRUE;
  }
  if (out_done != NULL) *out_done = inst->done;
  if (out_code != NULL) *out_code = inst->exit_code;
  if (inst->done) got = TRUE;
  tk_mutex_unlock(inst->mu);
  return got;
}

void installer_close(installer_task_t* inst) {
  if (inst == NULL) return;
  if (inst->proc != NULL && !inst->done) {
    tk_process_terminate(inst->proc);
  }
  if (inst->th != NULL) {
    tk_thread_join(inst->th);
    tk_thread_destroy(inst->th);
    inst->th = NULL;
  }
  if (inst->proc != NULL) {
    tk_process_destroy(inst->proc);
    inst->proc = NULL;
  }
  if (inst->mu != NULL) tk_mutex_destroy(inst->mu);
  sb_free(&inst->buf);
  TKMEM_FREE(inst);
}

