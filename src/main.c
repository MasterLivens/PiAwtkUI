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
  /* 必须在建窗口前：让进程声明 DPI 感知，Windows 才不会把窗口拉伸虚掉，
   * 而且跨不同 DPI 显示器时能拿到真实 DPI（GetDpiForWindow）。 */
  os_set_dpi_aware();
  app_logf("步骤：piGui 启动，已声明 DPI 感知");
  {
    /* 先确认加载的是哪一份 AWTK：GPU 版（awtk.dll）和软件渲染版（awtk_soft.dll）
       是两个 dll，拿混了症状很隐蔽——软件渲染版其实偷偷在用 GPU 渲染器，
       在没有 OpenGL 的机器上照崩不误（真实踩过：导入库里记的 dll 名没跟着改）。 */
    char mod[512];
    mod[0] = '\0';
#ifdef PIGUI_SOFT_RENDER
    if (os_module_file("awtk_soft.dll", mod, sizeof(mod))) {
      app_logf("步骤：实际加载的 AWTK = %s", mod);
    } else if (os_module_file("awtk.dll", mod, sizeof(mod))) {
      app_logf("步骤：!!! 加载的是 GPU 那份（%s），不是 awtk_soft.dll —— 两份拿混了。", mod);
      app_logf("步骤：!!! 这样在没有 OpenGL 的机器上必崩（崩在 nanovg_plus 的 GL 函数指针上），所以这里退出。");
      app_log_flush();
      if (!env_get_bool("PIGUI_FORCE_GL")) {
        os_message_box(
            "piGui（软件渲染版）加载成了 GPU 那份 awtk.dll，不是 awtk_soft.dll。\n\n"
            "说明包里的文件不对/缺文件：awtk_soft.dll 必须和 pigui-soft.exe 放在同一个目录。\n"
            "（日志：%s）",
            app_log_path());
        return 1;
      }
    } else {
      app_logf("步骤：!!! 已加载模块里没有 awtk_soft.dll，也没有 awtk.dll");
    }
#else
    if (os_module_file("awtk.dll", mod, sizeof(mod))) {
      app_logf("步骤：实际加载的 AWTK = %s", mod);
    } else if (os_module_file("awtk_soft.dll", mod, sizeof(mod))) {
      app_logf("步骤：!!! 这个 exe 是 GPU 版，但加载的是软件渲染那份（%s）——两份拿混了，行为不可靠。", mod);
    } else {
      app_logf("步骤：!!! 已加载模块里没有 awtk.dll，也没有 awtk_soft.dll");
    }
#endif
  }
#ifdef PIGUI_SOFT_RENDER
  app_logf("步骤：这一版走软件渲染（awtk_soft.dll，CPU 光栅化），不用 OpenGL");
#else
  {
    /* 先探 OpenGL：没显卡驱动 / 远程桌面 / “基本显示适配器”时，Windows 只给 OpenGL 1.1，
       而 AWTK 这条 GPU 路（nanovg_plus/GL3）那些函数指针是 0 —— 直接跑就是“调空指针”崩，
       界面上什么都看不见。所以这里先探一下：不行就换同目录的软件渲染版 pigui-soft.exe。 */
    int32_t gmaj = 0, gmin = 0;
    char rend[256];
    rend[0] = '\0';
    if (os_gl_probe(&gmaj, &gmin, rend, sizeof(rend))) {
      app_logf("步骤：这台机器的 OpenGL = %d.%d（%s）", gmaj, gmin, rend);
    } else {
      app_logf("步骤：这台机器连 OpenGL 上下文都建不起来（没显卡驱动 / 远程桌面？）");
    }
    if (!env_get_bool("PIGUI_FORCE_GL")) {
      int32_t need_maj = 2, need_min = 0;
      const char* smin = getenv("PIGUI_GL_MIN"); /* 调试用：PIGUI_GL_MIN=9.9 可强制走报错分支 */
      if (smin != NULL) sscanf(smin, "%d.%d", &need_maj, &need_min);
      if (gmaj < need_maj || (gmaj == need_maj && gmin < need_min) || env_get_bool("PIGUI_SOFT")) {
        char msg[900];
        if (!env_get_bool("PIGUI_NO_SOFT") && os_relaunch_sibling("pigui-soft.exe", 3000)) {
          app_logf("步骤：已换软件渲染版（pigui-soft.exe）跑起来了，这个 GPU 版就此退出");
          app_log_flush();
          return 0;
        }
        if (env_get_bool("PIGUI_SOFT")) {
          app_logf("步骤：PIGUI_SOFT=1 想换软件渲染版，但没换成（同目录没有 pigui-soft.exe？或它起不来）");
        }
        app_logf("步骤：OpenGL 只有 %d.%d，不够（界面靠 GPU 渲染）——现在就退出，免得一进去就崩",
                 gmaj, gmin);
        snprintf(msg, sizeof(msg),
                 "piGui 的界面需要 OpenGL（AWTK 用 GPU 渲染）。\n"
                 "这台机器上探到的 OpenGL：%s\n\n"
                 "常见原因：没装显卡驱动、远程桌面、只有“基本显示适配器”、或者在虚拟机里。\n"
                 "装好显卡驱动再开就行。过程写在日志里：%s\n\n"
                 "（本来会自动换成同目录的软件渲染版 pigui-soft.exe，但它没能起来：\n"
                 "  检查一下 pigui-soft.exe 和 awtk_soft.dll 是不是和 pigui.exe 放在了一起。）\n\n"
                 "（确实要硬试一次 GPU：设环境变量 PIGUI_FORCE_GL=1）",
                 rend[0] != '\0' ? rend : "没有（连 OpenGL 上下文都建不起来）", app_log_path());
        app_log_flush();
        os_message_box(msg, "piGui：这台机器跑不了（没有可用的 OpenGL）");
        app_logf("步骤：已退出（没启动界面）");
        app_log_flush();
        return 1;
      }
    }
  }
#endif
  app_logf("步骤：开始初始化 AWTK");
  tk_init(1280, 860, APP_DESKTOP, "piGui", NULL);
  app_logf("步骤：AWTK 初始化完成（显卡/字体后面几行是 AWTK 自己打的）");
  tk_ext_widgets_init();
  setup_res_root();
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
