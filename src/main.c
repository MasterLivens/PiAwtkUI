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

#ifdef PIGUI_UIAUTOMATION
#include "automation_agent/automation_agent.h"
/* tk_socket_init / tk_socket_deinit 确确实实从 libawtk 里导出来，但它们的声明在
   types_def.h 的 WITH_SOCKET 块里（我们这边没定义 LINUX，所以那个块不开），
   就在开发专用的这一段里自己声明一下，不去改公共编译开关。 */
ret_t tk_socket_init(void);
ret_t tk_socket_deinit(void);
/* 想让代理监听哪个端口（tools/uiauto/socket_compat.h 里的宏会把它接给 httpd_create，
   因为 awtk-ui-automation 自已在 httpd_create(8000, 1) 里把端口写死了）。 */
int pigui_uiauto_port = 0;
/* 开发用：把 AWTK 官方的 UI 自动化代理（appium 协议）跑起来，用真鼠标点控件。
   只在 -DPIGUI_UIAUTOMATION=ON 的开发构建里有，正式包不链这个东西。
   端口：PIGUI_UIAUTO_PORT（默认 8000）。用法见 tools/uiauto_test.py。 */
static void uiauto_start(void) {
  char* e = env_get("PIGUI_UIAUTO_PORT");
  int port = e == NULL ? 8000 : atoi(e);
  if (e != NULL) TKMEM_FREE(e);
  tk_socket_init();
  pigui_uiauto_port = port;
  if (automation_agent_start(port) != RET_OK) {
    app_logf("步骤：UI 自动化代理起不来（端口 %d）", port);
  } else {
    app_logf("步骤：UI 自动化代理已在端口 %d 起来（appium 协议 /wd/hub）", port);
  }
}
#endif /*PIGUI_UIAUTOMATION*/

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
  {
    /* 在建 AWTK 之前先探一次这台机器的 OpenGL（两个平台都探，日志里同一行）：
       Windows 靠它挑渲染后端 dll（awtk_be_gl3.dll / awtk_be_soft.dll）；
       Linux 这份 AWTK 把 GPU 渲染器直接编在 libawtk.so 里，探不过就说人话退出，
       别让 AWTK 在建窗口时碰一个空的 GL3 函数指针（那个崩法看不出原因）。
       都是现场取函数地址（WGL / GLX），不靠 SDL/AWTK。 */
    char mod[512];
    char rend[256];
    bool_t have_gl = FALSE;
    int32_t gmaj = 0;
    int32_t gmin = 0;
#ifdef _WIN32
    const char* awtk_lib = "awtk.dll";
#elif defined(__APPLE__)
    const char* awtk_lib = "libawtk.dylib";
#else
    const char* awtk_lib = "libawtk.so";
#endif

    mod[0] = '\0';
    rend[0] = '\0';
    /* 实际加载的是哪份 AWTK：换机器/打包时最容易拿混的就是这个 */
    if (os_module_file(awtk_lib, mod, sizeof(mod))) {
      app_logf("步骤：实际加载的 AWTK = %s", mod);
    } else {
      app_logf("步骤：!!! 已加载模块里没有 %s（包里没有/文件名不对？）", awtk_lib);
    }
    have_gl = os_gl_probe(&gmaj, &gmin, rend, sizeof(rend));
    if (have_gl) {
      app_logf("步骤：这台机器的 OpenGL = %d.%d（%s）", gmaj, gmin, rend);
    } else {
      app_logf("步骤：这台机器连 OpenGL 上下文都建不起来（没显卡驱动 / 远程桌面 / 虚拟机）");
    }
#ifdef AWTK_WITH_BACKEND_PLUGINS
    {
      /* 渲染后端是 dll：awtk_be_gl3.dll（GPU/OpenGL）和 awtk_be_soft.dll（CPU 光栅化）。
         在建 AWTK 之前先挑一次：GL 后端自己探 OpenGL，探不过就换 CPU 那份 ——
         以前靠"探不到就换另一个 exe"，现在一个 exe 就够。 */
      const char* want = NULL;
      const awtk_backend_t* be = NULL;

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
#else
    {
      /* 没有渲染后端 dll（Linux 的 AWTK 把渲染器编在 libawtk.so 里，只编了 GPU 这一条）：
         探不过就把原因和解法说清楚后退出。门槛跟 AWTK GL 后端自己的探一样（3.2 Core，
         AWTK_GL_MIN=x.y 可改）。 */
      int32_t need_maj = 3;
      int32_t need_min = 2;
      const char* min_env = getenv("AWTK_GL_MIN");
      const char* want_be = env_get_bool("PIGUI_SOFT") ? "soft" : getenv("AWTK_BACKEND");
      bool_t gl_enough = have_gl;

      /* 这份 AWTK 的后端插件挑挑器（src/base/awtk_backend.c）只有 Windows 分支：
         非 Windows 下 awtk_backend_load() 直接返 NOT_FOUND，所以 Linux 上
         AWTK_BACKEND=soft / PIGUI_SOFT 没有 CPU 渲染那份可以换，说清楚别默默 GPU。 */
      if (want_be != NULL && want_be[0] != '\0' && strcmp(want_be, "soft") == 0) {
        app_logf("步骤：!!! 指定了软件渲染（%s），但这份 AWTK 把 GPU 渲染器编在 %s 里，"
                 "没编 CPU 渲染器（awtk_be_soft 那份插件只有 Windows 做了）",
                 env_get_bool("PIGUI_SOFT") ? "PIGUI_SOFT" : "AWTK_BACKEND=soft", awtk_lib);
        os_message_box(
            "这台机器的 piGui 里没编软件渲染：\n\n"
            "Linux/macOS 这份 AWTK 只编了 GPU（nanovg_plus/OpenGL）渲染器，"
            "awtk_be_soft 那个插件只做了 Windows。\n"
            "没 GPU/没驱动的机器上装 mesa 的 CPU 实现（libgl1-mesa-dri，llvmpipe 能给 OpenGL 4.x），\n"
            "或者编一份软件渲染的 AWTK：-DAWTK_NANOVG_BACKEND=AGGE。\n\n详见日志。",
            "piGui：没有软件渲染可用");
        app_logf("步骤：已退出（没启动界面）");
        app_log_flush();
        return 1;
      }

      if (min_env != NULL && min_env[0] != '\0') sscanf(min_env, "%d.%d", &need_maj, &need_min);
      if (gl_enough && (gmaj < need_maj || (gmaj == need_maj && gmin < need_min))) {
        gl_enough = FALSE;
        app_logf("步骤：OpenGL %d.%d 不够（这份 AWTK 要 %d.%d）", gmaj, gmin, need_maj, need_min);
      }
      if (!gl_enough) {
        char msg[900];
        snprintf(msg, sizeof(msg),
                 "piGui 起不来：这台机器的 OpenGL 不够，界面渲染不出来。\n\n"
                 "这份 AWTK（%s）只编了 GPU 渲染器，要 OpenGL %d.%d 或更新；\n"
                 "这台机器：%s\n\n"
                 "可以试：\n"
                 "  1) 装/换显卡驱动（虚拟机、远程桌面里装 mesa：libgl1 + libgl1-mesa-dri）\n"
                 "  2) 没 GPU 的机器用 mesa 的 CPU 实现（llvmpipe），它能给 OpenGL 4.x\n"
                 "  3) 或者编一份软件渲染的 AWTK：cmake -DAWTK_NANOVG_BACKEND=AGGE\n"
                 "     （Windows 不用编两份：awtk_be_gl3.dll / awtk_be_soft.dll 运行时挑；\n"
                 "      Linux 这边没得挑 —— AWTK 的 awtk_backend_load() 只做了 Windows 分支）\n\n"
                 "过程写在日志里：%s\n\n"
                 "（本机 OK 只是版本判太严：设 AWTK_GL_MIN=x.y 改门槛）",
                 awtk_lib, need_maj, need_min,
                 have_gl ? rend : "连 OpenGL 上下文都建不起来（没 DISPLAY / 没 GLX / 没 GL 驱动）",
                 app_log_path());
        app_log_flush();
        os_message_box(msg, "piGui：这台机器用不了 OpenGL");
        app_logf("步骤：已退出（没启动界面）");
        app_log_flush();
        return 1;
      }
      app_logf("步骤：渲染后端 = GPU（渲染器编在 %s 里，OpenGL %d.%d，门槛 %d.%d）", awtk_lib, gmaj,
               gmin, need_maj, need_min);
    }
#endif /* AWTK_WITH_BACKEND_PLUGINS */
  }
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
#ifdef PIGUI_UIAUTOMATION
  uiauto_start();
#endif
  win = window_manager();
  (void)win;

  main_loop_run(main_loop());

  app_logf("步骤：主循环结束（关窗口）");
  app_log_flush();
#ifdef PIGUI_UIAUTOMATION
  automation_agent_stop();
  tk_socket_deinit();
#endif
  app_close();
  tk_exit();
  return 0;
}
