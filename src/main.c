/**
 * \file main.c
 * \brief piGui 入口：初始化 AWTK、定位资源目录、打开主窗口。
 */
#include "awtk.h"
#include "app.h"
#include "util.h"
#include "ext_widgets/ext_widgets.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif
#include <stdlib.h>

static char* exe_dir(void) {
  char path[MAX_PATH + 1] = {0};
  if (path_exe(path) != RET_OK) return NULL;
  return path_parent(path);
}

/* 依次尝试常见位置，找到含 assets 的目录作为资源根。 */
static void setup_res_root(void) {
  char cwd[MAX_PATH + 1] = {0};
  char* dir = exe_dir();
  const char* candidates[8];
  char* cands[8];
  int32_t i;
  int32_t n = 0;
  char* root_cwd = NULL;
  char* root_res = NULL;
  char* root_exe = NULL;
  char* root_exe_res = NULL;
  char* root_exe_up = NULL;
  char* root_exe_up_res = NULL;

  if (path_cwd(cwd) == RET_OK) {
    root_cwd = xstrdup(cwd);
    root_res = path_join(cwd, "res");
  }
  if (dir != NULL) {
    root_exe = xstrdup(dir);
    root_exe_res = path_join(dir, "res");
    {
      char* up = path_parent(dir);
      root_exe_up = up;
      root_exe_up_res = path_join(up, "res");
    }
  }

  cands[0] = root_res;
  cands[1] = root_exe_res;
  cands[2] = root_exe_up_res;
  cands[3] = root_exe_up;
  cands[4] = root_exe;
  cands[5] = root_cwd;
  for (i = 0; i < 8; i++) candidates[i] = NULL;
  for (i = 0; i < 6; i++) {
    if (cands[i] == NULL) continue;
    if (path_is_dir(cands[i])) {
      char* probe = path_join(cands[i], "assets");
      if (path_is_dir(probe)) {
        TKMEM_FREE(probe);
        assets_manager_set_res_root(assets_manager(), cands[i]);
        app_set_res_root(cands[i]);
        log_debug("piGui: res root = %s\n", cands[i]);
        n = 1;
        break;
      }
      TKMEM_FREE(probe);
    }
  }
  if (n == 0) log_warn("piGui: 未找到资源目录，请从项目根目录启动");

  TKMEM_FREE(root_cwd);
  TKMEM_FREE(root_res);
  TKMEM_FREE(root_exe);
  TKMEM_FREE(root_exe_res);
  TKMEM_FREE(root_exe_up);
  TKMEM_FREE(root_exe_up_res);
  TKMEM_FREE(dir);
}

#ifdef _WIN32
static void dump_argv_utf8(int argc, char* argv[]) {
  int i;
  for (i = 0; i < argc; i++) log_debug("argv[%d]=%s\n", i, argv[i]);
}

/* MinGW 的 argv 是按本地代码页转的，中文参数会变成乱码；
 * 这里直接用 UTF-16 命令行自己转成 UTF-8。 */
static char** argv_utf8(int* argc) {
  int n = 0;
  wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &n);
  char** out = NULL;
  int i;

  if (wargv == NULL || n <= 0) return NULL;
  out = (char**)malloc(sizeof(char*) * (size_t)(n + 1));
  if (out == NULL) {
    LocalFree(wargv);
    return NULL;
  }
  for (i = 0; i < n; i++) out[i] = win_utf16_to_utf8(wargv[i]);
  out[n] = NULL;
  LocalFree(wargv);
  *argc = n;
  return out;
}
#endif

int main(int argc, char* argv[]) {
  widget_t* win = NULL;

  setvbuf(stdout, NULL, _IONBF, 0);
  setvbuf(stderr, NULL, _IONBF, 0);
  /* 默认只输出 info 及以上级别日志；设 PIGUI_DEBUG=1 可打开 debug 日志。 */
  if (getenv("PIGUI_DEBUG") == NULL) log_set_log_level(LOG_LEVEL_INFO);
  /* 必须在建窗口前：让进程声明 DPI 感知，Windows 才不会把窗口拉伸虚掉，
   * 而且跨不同 DPI 显示器时能拿到真实 DPI（GetDpiForWindow）。 */
  os_set_dpi_aware();
  tk_init(1280, 860, APP_DESKTOP, "piGui", NULL);
  tk_ext_widgets_init();
  setup_res_root();
#ifdef _WIN32
  {
    char** av = argv_utf8(&argc);
    if (av != NULL) argv = av;
  }
  dump_argv_utf8(argc, argv);
#endif

  if (app_open(argc, argv) != RET_OK) {
    tk_exit();
        return 2;
  }
  win = window_manager();
  (void)win;

  main_loop_run(main_loop());

  app_close();
  tk_exit();
  return 0;
}
