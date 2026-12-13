/**
 * \file main.c
 * \brief piGui 入口：初始化 AWTK、定位资源目录、打开主窗口。
 */
#include "awtk.h"
#ifdef AWTK_WITH_BACKEND_PLUGINS
#include "base/awtk_backend.h"
#endif
#include "app.h"
#include "i18n.h"
#include "util.h"
#include "ext_widgets/ext_widgets.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
/* 机器环境也记一份：显卡驱动/CPU/系统版本不一样时，崩溃原因往往就在这里 */
static void log_os_info(void) {
  HMODULE nt = GetModuleHandleA("ntdll.dll");
  typedef LONG(WINAPI* fn_rtl)(OSVERSIONINFOEXW*);
  fn_rtl p = nt == NULL ? NULL : (fn_rtl)GetProcAddress(nt, "RtlGetVersion");
  OSVERSIONINFOEXW v;
  SYSTEM_INFO si;
  memset(&v, 0, sizeof(v));
  v.dwOSVersionInfoSize = sizeof(v);
  if (p != NULL && p(&v) == 0) {
    app_logf("步骤：系统 Windows %lu.%lu 构建 %lu（64 位程序）", (unsigned long)v.dwMajorVersion,
             (unsigned long)v.dwMinorVersion, (unsigned long)v.dwBuildNumber);
  } else {
    app_logf("步骤：系统版本读不出来");
  }
  memset(&si, 0, sizeof(si));
  GetSystemInfo(&si);
  app_logf("步骤：CPU %d 个逻辑处理器", (int)si.dwNumberOfProcessors);
}
#endif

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
  if (n == 0) {
    app_logf("步骤：没找到资源目录（exe 旁边应该有 res\\assets）——界面会打不开");
    log_warn("piGui: 未找到资源目录，请从项目根目录启动");
  }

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
  /* 日志文件先开，再把 AWTK 的日志和崩溃现场钩上：双击就打不开、闪退那种也有记录可查 */
  app_log_open(argv == NULL ? NULL : argv[0]);
  app_log_install();
  /* 界面不需要控制台窗口（日志在 pigui.log）；PIGUI_CONSOLE=1 才留着 */
  if (getenv("PIGUI_CONSOLE") == NULL) os_hide_console();
  /* 必须在建窗口前：让进程声明 DPI 感知，Windows 才不会把窗口拉伸虚掉，
   * 而且跨不同 DPI 显示器时能拿到真实 DPI（GetDpiForWindow）。 */
  os_set_dpi_aware();
  app_logf("步骤：piGui 启动，已声明 DPI 感知");
#ifdef AWTK_WITH_BACKEND_PLUGINS
  {
    /* 渲染后端是 dll：awtk_be_gl3.dll（GPU/OpenGL）和 awtk_be_soft.dll（CPU 光栅化）。
       在建 AWTK 之前先挑一次：GL 后端自己探 OpenGL，探不过就换 CPU 那份 ——
       以前靠"探不到就换另一个 exe"，现在一个 exe 就够。
       挑不到就说人话退出，别让 AWTK 在建窗口的时候崩在里面。 */
    char mod[512];
    char rend[256];
    const char* want = NULL;
    const awtk_backend_t* be = NULL;
    int32_t gmaj = 0;
    int32_t gmin = 0;

    mod[0] = '\0';
    rend[0] = '\0';
    /* 实际加载的是哪份 awtk.dll：换机器/打包时最容易拿混的就是这个 */
    if (os_module_file("awtk.dll", mod, sizeof(mod))) {
      app_logf("步骤：实际加载的 AWTK = %s", mod);
    } else {
      app_logf("步骤：!!! 已加载模块里没有 awtk.dll（包里没有/文件名不对？）");
    }
    if (os_gl_probe(&gmaj, &gmin, rend, sizeof(rend))) {
      app_logf("步骤：这台机器的 OpenGL = %d.%d（%s）", gmaj, gmin, rend);
    } else {
      app_logf("步骤：这台机器连 OpenGL 上下文都建不起来（没显卡驱动 / 远程桌面 / 虚拟机）");
    }
    if (env_get_bool("PIGUI_SOFT")) {
      want = "soft"; /* 老开关留着：等价于 AWTK_BACKEND=soft */
    } else {
      want = getenv("AWTK_BACKEND");
    }
    if (want != NULL && want[0] != '\0') {
      app_logf("步骤：按指定挑渲染后端：%s", want);
    }
    if (awtk_backend_load(want) != RET_OK) {
      char msg[900];
      app_logf("步骤：没有可用的渲染后端：%s", awtk_backend_error());
      snprintf(msg, sizeof(msg),
               "piGui 起不来：这台机器上没有可用的渲染后端。\n\n"
               "原因：%s\n\n"
               "检查 awtk.dll 旁边有没有这两个文件（缺一个就可能跑不了）：\n"
               "  awtk_be_gl3.dll（GPU）\n"
               "  awtk_be_soft.dll（CPU 渲染，没显卡驱动的机器靠它）\n\n"
               "过程写在日志里：%s\n\n"
               "（想强制用某一个：设环境变量 AWTK_BACKEND=soft 或 AWTK_BACKEND=gl3）",
               awtk_backend_error(), app_log_path());
      app_log_flush();
      os_message_box(msg, "piGui：没有可用的渲染后端");
      app_logf("步骤：已退出（没启动界面）");
      app_log_flush();
      return 1;
    }
    be = awtk_backend_current();
    app_logf("步骤：渲染后端 = %s（%s）%s", be->name == NULL ? "?" : be->name,
             tk_str_eq(be->name, "soft") ? "CPU 光栅化，不用 OpenGL" : "GPU/OpenGL",
             be->awtk_version == NULL ? "" : be->awtk_version);
  }
#endif /* AWTK_WITH_BACKEND_PLUGINS */
  app_logf("步骤：开始初始化 AWTK");
  tk_init(1280, 860, APP_DESKTOP, "piGui", NULL);
  /* 字号按“真像素”解释。AWTK 字模加载器把 font_size 当 ascent+descent 的像素高（stb 那套约定），
     雅黑这种字体 (asc-desc)/upem ≈ 1.32，拿 18 当字号的话中文只有 13-14 像素，
     而且不同字体各自错开（consola 是 1.0，雅黑 0.76，同字号不同大）。
     开 standard_font_size 后 canvas_set_font 会按字体自己的度量折算一次，
     主题里的 18 就是 18 像素字身 EM，中英/等宽混排也对得上。
     PIGUI_STD_FONT_SIZE=0 可以关掉（退回加载器那套口径，对照/排查用）。 */
  {
    char* e = env_get("PIGUI_STD_FONT_SIZE");
    bool_t std = TRUE;
    if (e != NULL) {
      std = (atoi(e) != 0) ? TRUE : FALSE;
      TKMEM_FREE(e);
    }
    font_manager_set_standard_font_size(font_manager(), std);
    log_info("piGui: 字号按%s解释（standard_font_size=%d）\n", std ? "真像素（字身 EM）" : "加载器口径（ascent+descent）", (int32_t)std);
  }
  app_logf("步骤：AWTK 初始化完成（显卡/字体后面几行是 AWTK 自己打的）");
  tk_ext_widgets_init();
  setup_res_root();
  /* 界面语言要在开窗之前定下来（所有文案都是按当前语言取的）：
     PIGUI_LANG > %LOCALAPPDATA%\piGui\lang.txt > 系统界面语言 */
  i18n_init(app_res_root());
#ifdef _WIN32
  {
    char** av = argv_utf8(&argc);
    if (av != NULL) argv = av;
  }
  dump_argv_utf8(argc, argv);
  if (argv != NULL) {
    int i;
    char buf[512];
    size_t used = 0;
    buf[0] = '\0';
    for (i = 1; i < argc && i < 8; i++) {
      int n = snprintf(buf + used, sizeof(buf) - used, "%s%s", argv[i],
                       i + 1 < argc ? " " : "");
      if (n < 0 || used + (size_t)n >= sizeof(buf) - 1) break;
      used += (size_t)n;
    }
    app_logf("步骤：命令行参数 = %s", buf[0] == '\0' ? "(没给)" : buf);
  }
#endif

  app_logf("步骤：准备打开主窗口");
  if (app_open(argc, argv) != RET_OK) {
    app_logf("步骤：主窗口没打开成功，退出");
    app_log_flush();
    tk_exit();
        return 2;
  }
  app_logf("步骤：主窗口已打开，进入主循环");
  app_log_flush();
  win = window_manager();
  (void)win;

  main_loop_run(main_loop());

  app_logf("步骤：主循环结束（关窗口）");
  app_log_flush();
  app_close();
  tk_exit();
  return 0;
}
