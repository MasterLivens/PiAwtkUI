/**
 * \file pi.c
 * \brief pi RPC 子进程管理（Windows 实现）。
 */
#include "pi.h"
#include "i18n.h"
#include "util.h"
#include "tkc/log.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else /*_WIN32*/
#include <dirent.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#endif /*_WIN32*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 跨平台的“锁”：Windows 用 CRITICAL_SECTION（可重入），其它平台用 pthread_mutex
 * （普通锁，本文件里同一线程不会嵌套拿同一把）。 */
#ifdef _WIN32
typedef CRITICAL_SECTION pi_lock_t;
#define pi_lock_init(l) InitializeCriticalSection(l)
#define pi_lock_enter(l) EnterCriticalSection(l)
#define pi_lock_leave(l) LeaveCriticalSection(l)
#define pi_lock_free(l) DeleteCriticalSection(l)
#else /*_WIN32*/
typedef pthread_mutex_t pi_lock_t;
#define pi_lock_init(l) pthread_mutex_init((l), NULL)
#define pi_lock_enter(l) pthread_mutex_lock(l)
#define pi_lock_leave(l) pthread_mutex_unlock(l)
#define pi_lock_free(l) pthread_mutex_destroy(l)
#endif /*_WIN32*/

#define READ_CHUNK 16384
#define MAX_QUEUED 50000
/* 单行上限：无上限时一条坏输出能把内存吃光。但 RPC 的 get_messages 响应是一整行 JSON，
   长会话里把全部历史（含图片 base64）一次发回来很容易超过 8MB —— 之前 8MB 上限会把
   整条历史响应直接丢掉，点开会话就是空屏。放宽到 128MB。 */
#define PI_MAX_LINE (128 * 1024 * 1024)

typedef struct _line_node {
  struct _line_node* next;
  char* text;
} line_node_t;

struct _pi_t {
#ifdef _WIN32
  HANDLE h_proc;
  HANDLE h_stdin_read;
  HANDLE h_stdin_write;
  HANDLE h_stdout_read;
  HANDLE h_thread;
  HANDLE h_job; /* 把 pi 连孙子进程一起管：句柄一关整棵进程树都被杀，管道必断 */
  PROCESS_INFORMATION proc_info;
#else /*_WIN32*/
  pid_t pid;
  int fd_stdin_write;  /* 写给 pi 的 stdin（-1 = 没进程） */
  int fd_stdout_read;  /* 读 pi 的 stdout（-1 = 没进程） */
  pthread_t thread;
  bool_t thread_started;
#endif /*_WIN32*/
  pi_lock_t cs_write;
  pi_lock_t cs_queue;
  line_node_t* q_head;
  line_node_t* q_tail;
  int32_t q_count;
#ifdef _WIN32
  volatile LONG alive; /* 必须 4 字节：InterlockedExchange 写 4 字节，bool_t(1 字节) 会被强转覆盖掉隔壁的 exit_reported */
#else
  volatile int32_t alive;
#endif
  volatile bool_t exit_reported;
  int32_t exit_code;
  int64_t started_ms;
  int32_t req_seq;
  int32_t record_count;
  char* cwd;
  char* last_error;
  pi_record_cb_t cb;
  void* cb_ctx;
};

#ifdef _WIN32
static bool_t pi_alive_get(pi_t* pi) {
  return InterlockedCompareExchange(&(pi->alive), 0, 0) != 0;
}
static void pi_alive_set(pi_t* pi, bool_t v) {
  InterlockedExchange(&(pi->alive), v ? 1 : 0);
}
#else
static bool_t pi_alive_get(pi_t* pi) {
  return pi->alive != 0;
}
static void pi_alive_set(pi_t* pi, bool_t v) {
  pi->alive = v ? 1 : 0;
}
#endif

#ifdef _WIN32
#define utf8_to_utf16(s) ((wchar_t*)win_utf8_to_utf16(s))

static char* find_in_path(const char* name) {
  return win_find_in_path(name);
}

static bool_t file_exists_utf8(const char* path) {
  return win_file_exists(path);
}

static char* find_cmd_exe(void);
static char* find_node_bin(const char* name);

/* 在 Windows 上找可执行的 pi（优先 pi.cmd / pi.exe，再兜底 %APPDATA%\npm\pi.cmd；
 * 不能直接找无扩展名的 "pi"，因为 npm 会在同目录生成 POSIX shell 脚本 "pi"，cmd.exe 无法执行它）。 */
static char* find_pi_win_bin(void) {
  char* p = find_in_path("pi.cmd");
  if (p == NULL) p = find_in_path("pi.exe");
  if (p == NULL) {
    char* appdata = env_get("APPDATA");
    if (appdata != NULL && appdata[0] != '\0') {
      char* cand = path_join(appdata, "npm\\pi.cmd");
      if (cand != NULL && file_exists_utf8(cand)) {
        p = cand;
      } else {
        TKMEM_FREE(cand);
      }
    }
    TKMEM_FREE(appdata);
  }
  return p;
}

/* 把拼进 cmd.exe 命令行的参数里的元字符替掉，封死命令注入。
 * 合法的会话路径里不会出现这些；真碰上了宁可替成 _ 也不能送进 cmd。
 * （cmd 在引号内仍会展开 %var%、断开 & | ^ < > 等，% 没有可靠转义形式。） */
static char* sanitize_for_cmd(const char* s) {
  char* out;
  size_t i, j = 0;
  bool_t bad = FALSE;
  if (s == NULL) return NULL;
  out = (char*)TKMEM_ALLOC(strlen(s) + 1);
  if (out == NULL) return NULL;
  for (i = 0; s[i] != '\0'; i++) {
    char c = s[i];
    /* 不禁 "（extra_args 自带的参数包裹引号要用）；但元字符一禁，
     * 就算路径里塞了 " 也拼不出 & | ^ 这类操作符，注不进来。 */
    if (c == '%' || c == '&' || c == '|' || c == '^' || c == '<' || c == '>' ||
        c == '(' || c == ')' || c == '!' || c == '\n' || c == '\r' || (unsigned char)c < 0x20) {
      out[j++] = '_';
      bad = TRUE;
    } else {
      out[j++] = c;
    }
  }
  out[j] = '\0';
  if (bad) log_warn("piGui: 参数里有 cmd 元字符，已替成 _（防注入）：%s\n", s);
  return out;
}

/* 解析 pi 启动方式：优先 node + pi-launcher.js（只有一个子进程，管道干净），
 * 其次 cmd.exe /c pi.cmd，最后交给用户配置的命令。 */
static char* build_command_line(const char* extra_args, char** exe_path, char** describe) {
  char* profile = user_profile_dir();
  char* launcher = NULL;
  char* node = NULL;

  *exe_path = NULL;
  *describe = NULL;

  /* 1. 用户显式配置：PIGUI_PI_CMD（整条命令，参数会追加在后面） */
  {
    char* custom = env_get("PIGUI_PI_CMD");
    if (custom != NULL && *custom != '\0') {
      *describe = xstrdup(custom);
      {
        char* line = xstrdupf("%s%s%s", custom, extra_args == NULL ? "" : " ",
                              extra_args == NULL ? "" : extra_args);
        TKMEM_FREE(custom);
        TKMEM_FREE(profile);
        return line;
      }
    }
    TKMEM_FREE(custom);
  }

  /* 2. 托管安装：~/.pi/agent/bin/pi-launcher.js */
  if (profile != NULL) {
    char* cand = path_join(profile, ".pi/agent/bin/pi-launcher.js");
    if (file_exists_utf8(cand)) launcher = cand;
    else TKMEM_FREE(cand);
  }
  if (launcher == NULL) {
    char* picmd = find_in_path("pi.cmd");
    if (picmd == NULL) picmd = find_in_path("pi");
    if (picmd != NULL) {
      char* dir = path_parent(picmd);
      char* cand = path_join(dir, "pi-launcher.js");
      if (file_exists_utf8(cand)) launcher = cand;
      else TKMEM_FREE(cand);
      TKMEM_FREE(dir);
      TKMEM_FREE(picmd);
    } else {
      TKMEM_FREE(picmd);
    }
  }

  if (launcher != NULL) {
    node = find_node_bin("node.exe");
    if (node == NULL) node = find_in_path("node");
    if (node != NULL) {
      *exe_path = node;
      *describe = xstrdupf("node %s", launcher);
      {
        /* 直连 node，不经 cmd.exe：不能洗参数，否则 C:\Program Files (x86) 这类合法路径会被洗坏。 */
        char* cmdline = xstrdupf("\"%s\" \"%s\" --mode rpc%s%s", node, launcher,
                                 extra_args == NULL ? "" : " ",
                                 extra_args == NULL ? "" : extra_args);
        TKMEM_FREE(launcher);
        TKMEM_FREE(profile);
        return cmdline;
      }
    }
    /* 托管安装的启动脚本在，但机器上没有 node：这个原因要说清楚，不然界面里只看到“启动失败” */
    log_warn("piGui: 找到 %s，但 PATH 里找不到 node（装 Node.js，或把 node 所在目录加进 PATH）\n",
             launcher);
    app_logf("步骤：找 pi：有启动脚本 %s，但没找到 node", launcher);
    TKMEM_FREE(node);
    TKMEM_FREE(launcher);
  }

  /* 3. 通过 cmd.exe 调用 pi.cmd（或 pi.exe）：优先 PATH 里的 pi.cmd / pi.exe，
   *    再兜底查 %APPDATA%\npm\pi.cmd（刚装完 pi 但当前进程 PATH 还没刷新时也能立刻找到）。 */
  {
    char* pi_cmd = find_pi_win_bin();
    if (pi_cmd == NULL) {
      log_warn("piGui: 没找到 pi：~\\.pi\\agent\\bin\\pi-launcher.js 不在，PATH 里也没有 pi.cmd / pi.exe。"
               "先装 pi（或设置 PIGUI_PI_CMD 指定启动命令）\n");
      app_logf("步骤：找 pi：PATH 里没有 pi.cmd/pi.exe，~\\.pi\\agent\\bin 里也没有启动脚本 —— 这台机器没装 pi");
      TKMEM_FREE(profile);
      return NULL;
    }
    {
      char* cmd_exe = find_cmd_exe();
      char* cmdline;
      char* inner;
      char* safe_extra = sanitize_for_cmd(extra_args); /* 只有这条路径过 cmd.exe，只在这洗 */
      char* node_exe = find_node_bin("node.exe");
      char* node_dir = node_exe != NULL ? path_parent(node_exe) : NULL;
      *describe = xstrdupf("cmd /c %s", pi_cmd);
      /* /s /c "…"：外层只套一对引号，/s 保证 cmd 恰好剥掉这一对；
       * 若 Node.js 刚安装到自定义目录，顺手把 node 目录拼到 PATH 前面，确保 pi.cmd 找得到 node。 */
      if (node_dir != NULL && node_dir[0] != '\0') {
        inner = xstrdupf("set \"PATH=%s;%%PATH%%\" && \"%s\" --mode rpc%s%s", node_dir, pi_cmd,
                         safe_extra == NULL ? "" : " ", safe_extra == NULL ? "" : safe_extra);
      } else {
        inner = xstrdupf("\"%s\" --mode rpc%s%s", pi_cmd, safe_extra == NULL ? "" : " ",
                         safe_extra == NULL ? "" : safe_extra);
      }
      cmdline = xstrdupf("\"%s\" /s /c \"%s\"", cmd_exe, inner);
      TKMEM_FREE(inner);
      TKMEM_FREE(node_dir);
      TKMEM_FREE(node_exe);
      *exe_path = cmd_exe;
      TKMEM_FREE(pi_cmd);
      TKMEM_FREE(safe_extra);
      TKMEM_FREE(profile);
      return cmdline;
    }
  }
}
#else /*_WIN32*/

/* 用登录 shell 跑 which <name>（支持用户 ~/.profile / ~/.bash_profile / ~/.zprofile
 * 里的自定义 PATH / nvm / volta / homebrew 等；仅接受简单命令名防注入）。 */
static char* find_via_which(const char* name) {
  const char* p;
  const char* sh;
  char cmd[256];
  char line[1024];
  FILE* fp;
  if (name == NULL || name[0] == '\0') return NULL;
  for (p = name; *p != '\0'; p++) {
    char c = *p;
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
          c == '-' || c == '_' || c == '.')) {
      return NULL;
    }
  }
  sh = getenv("SHELL");
  if (sh == NULL || sh[0] == '\0' || access(sh, X_OK) != 0) sh = "/bin/sh";
  tk_snprintf(cmd, sizeof(cmd), "\"%s\" -lc \"which %s\" 2>/dev/null", sh, name);
  fp = popen(cmd, "r");
  if (fp == NULL) return NULL;
  line[0] = '\0';
  if (fgets(line, (int)sizeof(line), fp) != NULL) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' ')) {
      line[--len] = '\0';
    }
  }
  pclose(fp);
  if (line[0] == '/' && access(line, X_OK) == 0) return xstrdup(line);
  return NULL;
}

/* Linux/macOS 查找可执行文件：
 * 1) 先查当前进程 PATH（最快）；
 * 2) 再用登录 shell 执行 which <name>（兼容自定义 PATH / profile）；
 * 3) 最后兜底扫描 nvm/volta/fnm/local/bin（Ubuntu 默认 ~/.bashrc 非交互会提前 return）。 */
static char* find_posix_bin(const char* name) {
  char* p = os_find_in_path(name);
  char* home = NULL;
  if (p != NULL) return p;
  p = find_via_which(name);
  if (p != NULL) return p;
  home = user_profile_dir();
  if (home != NULL && home[0] != '\0') {
    static const char* const kRelDirs[] = {
        ".local/bin",
        ".npm-global/bin",
        ".volta/bin",
        ".fnm/current/bin",
        ".asdf/shims",
        ".local/share/mise/shims",
        ".pi/agent/bin",
    };
    size_t i;
    for (i = 0; i < sizeof(kRelDirs) / sizeof(kRelDirs[0]); i++) {
      char* cand = xstrdupf("%s/%s/%s", home, kRelDirs[i], name);
      if (cand != NULL && access(cand, X_OK) == 0) {
        TKMEM_FREE(home);
        return cand;
      }
      TKMEM_FREE(cand);
    }
    /* 扫描 ~/.nvm/versions/node/<ver>/bin/<name>，按目录名挑最新版本号 */
    {
      char* nvm_root = xstrdupf("%s/.nvm/versions/node", home);
      DIR* d = nvm_root != NULL ? opendir(nvm_root) : NULL;
      if (d != NULL) {
        struct dirent* ent;
        char best_ver[128] = "";
        char* best_path = NULL;
        while ((ent = readdir(d)) != NULL) {
          char* cand;
          if (ent->d_name[0] != 'v') continue;
          cand = xstrdupf("%s/%s/bin/%s", nvm_root, ent->d_name, name);
          if (cand != NULL && access(cand, X_OK) == 0) {
            if (best_ver[0] == '\0' || strcmp(ent->d_name, best_ver) > 0) {
              tk_strncpy(best_ver, ent->d_name, sizeof(best_ver) - 1);
              TKMEM_FREE(best_path);
              best_path = cand;
              cand = NULL;
            }
          }
          TKMEM_FREE(cand);
        }
        closedir(d);
        TKMEM_FREE(nvm_root);
        if (best_path != NULL) {
          TKMEM_FREE(home);
          return best_path;
        }
      } else {
        TKMEM_FREE(nvm_root);
      }
    }
  }
  TKMEM_FREE(home);
  {
    static const char* const kSysDirs[] = {"/usr/local/bin", "/opt/homebrew/bin", "/usr/bin"};
    size_t i;
    for (i = 0; i < sizeof(kSysDirs) / sizeof(kSysDirs[0]); i++) {
      char* cand = xstrdupf("%s/%s", kSysDirs[i], name);
      if (cand != NULL && access(cand, X_OK) == 0) return cand;
      TKMEM_FREE(cand);
    }
  }
  return NULL;
}

static char* find_in_path(const char* name) {
  return find_posix_bin(name);
}

static bool_t file_exists_utf8(const char* path) {
  return os_file_exists(path);
}

/* 把一行命令拆成 argv（PIGUI_PI_CMD / --session "带空格 的路径" 都靠它）。
 * 双引号、单引号都认；不转义反斜杠（Unix 路径里反斜杠是合法字符）。
 * Windows 那边把这堆东西交给 cmd.exe，所以须洗元字符；这里直接 execv，
 * 不过 shell，路径里带空格/引号也不会变成命令注入。 */
static char** split_cmdline(const char* line, int32_t* out_n) {
  char** out = NULL;
  int32_t n = 0, cap = 0;
  const char* p = line;

  if (out_n != NULL) *out_n = 0;
  if (line == NULL) return NULL;
  while (*p != '\0') {
    const char* start;
    char quote = '\0';
    while (*p == ' ' || *p == '\t' || *p == '\n') p++;
    if (*p == '\0') break;
    start = p;
    if (*p == '"' || *p == '\'') {
      quote = *p;
      p++;
    }
    {
      sb_t token;
      sb_init(&token);
      if (quote != '\0') {
        while (*p != '\0' && *p != quote) {
          sb_append_char(&token, *p);
          p++;
        }
        if (*p == quote) p++;
      } else {
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n') {
          sb_append_char(&token, *p);
          p++;
        }
      }
      /* 引号后面紧跟的非空白字符（--session="x y" 这种写法的尾巴）同一个 token */
      while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n') {
        sb_append_char(&token, *p);
        p++;
      }
      if (n == cap) {
        char** bigger;
        cap = cap == 0 ? 8 : cap * 2;
        bigger = (char**)TKMEM_REALLOC(out, sizeof(char*) * (size_t)cap);
        if (bigger == NULL) break;
        out = bigger;
      }
      /* sb_t 里的缓冲直接接给 argv（所以不能 sb_free：接走 p 就没人再碰它）。 */
      {
        char* tok = token.p;
        token.p = NULL;
        out[n++] = (tok == NULL) ? xstrdup("") : tok;
      }
    }
  }
  if (out != NULL && n > 0) out[n] = NULL;
  if (out_n != NULL) *out_n = n;
  return out;
}

/* 把 extra_args（“--session \"path\"”）拆成若干个 argv 追到尾部。 */
static char** argv_append_args(char** argv, int32_t* n, const char* extra_args) {
  int32_t add = 0, i = 0;
  char** more;
  if (extra_args == NULL || extra_args[0] == '\0') return argv;
  more = split_cmdline(extra_args, &add);
  if (more == NULL || add <= 0) {
    TKMEM_FREE(more);
    return argv;
  }
  argv = (char**)TKMEM_REALLOC(argv, sizeof(char*) * (size_t)(*n + add + 1));
  if (argv == NULL) {
    for (i = 0; i < add; i++) TKMEM_FREE(more[i]);
    TKMEM_FREE(more);
    *n = 0;
    return NULL;
  }
  for (i = 0; i < add; i++) argv[(*n)++] = more[i];
  argv[*n] = NULL;
  TKMEM_FREE(more); /* 只放数组：里面的串已经接给 argv */
  return argv;
}

/* 拼一条人看的描述（迚 “pi 启动方式” 那一行）：把 argv 拼回带引号的样子。 */
static char* argv_describe(char** argv) {
  sb_t s;
  int32_t i;
  sb_init(&s);
  for (i = 0; argv != NULL && argv[i] != NULL; i++) {
    if (i > 0) sb_append_char(&s, ' ');
    if (strchr(argv[i], ' ') != NULL) {
      sb_append_char(&s, '"');
      sb_append(&s, argv[i]);
      sb_append_char(&s, '"');
    } else {
      sb_append(&s, argv[i]);
    }
  }
  return (char*)sb_str(&s); /* 接走 sb 里的缓冲 */
}

/* POSIX 版的“找 pi 开 pi”：跟 Windows 的 build_command_line 同一顺序——
 *   1) PIGUI_PI_CMD（整条命令，拆成 argv）
 *   2) ~/.pi/agent/bin/pi-launcher.js + PATH 里的 node（只有一个子进程，管道干净）
 *   3) PATH 里的 pi
 * 直接组 argv 交给 execvp：不经 shell，所以没有 cmd 那套元字符面。 */
static char** build_argv(const char* extra_args, char** describe) {
  char* profile = user_profile_dir();
  char* launcher = NULL;
  char* node = NULL;
  char** argv = NULL;
  int32_t n = 0;

  *describe = NULL;

  {
    char* custom = env_get("PIGUI_PI_CMD");
    if (custom != NULL && custom[0] != '\0') {
      argv = split_cmdline(custom, &n);
      TKMEM_FREE(custom);
      if (argv != NULL && n > 0) {
        argv = argv_append_args(argv, &n, extra_args);
        *describe = argv_describe(argv);
        return argv;
      }
      return NULL;
    }
    TKMEM_FREE(custom);
  }

  if (profile != NULL) {
    char* cand = path_join(profile, ".pi/agent/bin/pi-launcher.js");
    if (cand != NULL && file_exists_utf8(cand)) launcher = cand;
    else TKMEM_FREE(cand);
  }
  if (launcher == NULL) {
    char* pi = find_in_path("pi");
    if (pi != NULL) {
      char* dir = path_parent(pi);
      char* cand = dir == NULL ? NULL : path_join(dir, "pi-launcher.js");
      if (cand != NULL && file_exists_utf8(cand)) launcher = cand;
      else TKMEM_FREE(cand);
      TKMEM_FREE(dir);
      TKMEM_FREE(pi);
    } else {
      TKMEM_FREE(pi);
    }
  }

  if (launcher != NULL) {
    node = find_in_path("node");
    if (node != NULL) {
      /* POSIX 这份是 execvp 的参数数组：一个数组元素就是一个参数，
         “--mode rpc” 必须拆成两个（Windows 那边拼的是命令行字符串，合在一起没事）。 */
      argv = (char**)TKMEM_ALLOC(sizeof(char*) * 5);
      if (argv != NULL) {
        argv[n++] = node;
        argv[n++] = launcher;
        argv[n++] = xstrdup("--mode");
        argv[n++] = xstrdup("rpc");
        argv[n] = NULL;
        argv = argv_append_args(argv, &n, extra_args);
        *describe = argv_describe(argv);
        TKMEM_FREE(profile);
        return argv;
      }
      TKMEM_FREE(node);
    }
    log_warn("piGui: 找到 %s，但 PATH 里找不到 node（装 Node.js，或把 node 所在目录加进 PATH）\n",
             launcher);
    app_logf("步骤：找 pi：有启动脚本 %s，但没找到 node", launcher);
    TKMEM_FREE(launcher);
  }

  {
    char* pi_cmd = find_in_path("pi");
    if (pi_cmd == NULL) {
      log_warn("piGui: 没找到 pi：~/.pi/agent/bin/pi-launcher.js 不在，PATH 里也没有 pi。"
               "先装 pi（或设置 PIGUI_PI_CMD 指定启动命令）\n");
      app_logf("步骤：找 pi：PATH 里没有 pi，~/.pi/agent/bin 里也没有启动脚本 —— 这台机器没装 pi");
      TKMEM_FREE(profile);
      return NULL;
    }
    argv = (char**)TKMEM_ALLOC(sizeof(char*) * 5);
    if (argv != NULL) {
      argv[n++] = pi_cmd;
      argv[n++] = xstrdup("--mode");
      argv[n++] = xstrdup("rpc");
      argv[n] = NULL;
      argv = argv_append_args(argv, &n, extra_args);
      *describe = argv_describe(argv);
    } else {
      TKMEM_FREE(pi_cmd);
    }
    TKMEM_FREE(profile);
    return argv;
  }
}

/* 复制当前环境，去掉 pi 自己注入的 PI_* 变量（PI_SESSION_FILE 等）：
 * 不然新起的 pi 会以为自己在已有会话里（和 Windows 的 build_child_env_block 同一个理由）。 */
extern char** environ;

static char** build_child_env_posix(void) {
  char** out = NULL;
  int32_t n = 0, cap = 0;
  char** p;
  char* node_bin = find_posix_bin("node");
  char* node_dir = node_bin != NULL ? path_parent(node_bin) : NULL;
  bool_t path_patched = FALSE;
  for (p = environ; p != NULL && *p != NULL; p++) {
    const char* e = *p;
    if (e[0] == '\0') continue;
    if (e[0] == 'P' && e[1] == 'I' && e[2] == '_') continue;
    if (n + 2 >= cap) {
      char** bigger;
      cap = cap == 0 ? 32 : cap * 2;
      bigger = (char**)TKMEM_REALLOC(out, sizeof(char*) * (size_t)cap);
      if (bigger == NULL) break;
      out = bigger;
    }
    if (node_dir != NULL && strncmp(e, "PATH=", 5) == 0 && strstr(e + 5, node_dir) == NULL) {
      out[n++] = xstrdupf("PATH=%s:%s", node_dir, e + 5);
      path_patched = TRUE;
    } else {
      out[n++] = xstrdup(e);
    }
  }
  if (!path_patched && node_dir != NULL && n + 2 < cap) {
    out[n++] = xstrdupf("PATH=%s:/usr/local/bin:/usr/bin:/bin", node_dir);
  }
  TKMEM_FREE(node_dir);
  TKMEM_FREE(node_bin);
  if (out != NULL) out[n] = NULL;
  return out;
}

static void free_child_env_posix(char** env) {
  int32_t i;
  if (env == NULL) return;
  for (i = 0; env[i] != NULL; i++) TKMEM_FREE(env[i]);
  TKMEM_FREE(env);
}

static void free_argv(char** argv) {
  int32_t i;
  if (argv == NULL) return;
  for (i = 0; argv[i] != NULL; i++) TKMEM_FREE(argv[i]);
  TKMEM_FREE(argv);
}
#endif /*_WIN32*/

pi_t* pi_create(void) {
  pi_t* pi = TKMEM_ZALLOC(pi_t);
  if (pi == NULL) return NULL;
  pi_lock_init(&(pi->cs_write));
  pi_lock_init(&(pi->cs_queue));
#ifdef _WIN32
  pi->h_proc = NULL;
  pi->h_stdin_write = NULL;
  pi->h_stdout_read = NULL;
  pi->h_thread = NULL;
  pi->h_job = NULL;
  memset(&(pi->proc_info), 0, sizeof(pi->proc_info));
  pi->proc_info.hProcess = NULL;
#else
  /* fd 0/1/2 都是真可用的描述符（stdin 就是 0）：没进程必须用 -1，不能靠零刟。 */
  pi->pid = -1;
  pi->fd_stdin_write = -1;
  pi->fd_stdout_read = -1;
  pi->thread_started = FALSE;
#endif
  pi->alive = 0;
  return pi;
}

static void queue_push(pi_t* pi, char* text) {
  line_node_t* node;
  node = TKMEM_ZALLOC(line_node_t);
  if (node == NULL) {
    TKMEM_FREE(text);
    return;
  }
  node->text = text;
  pi_lock_enter(&(pi->cs_queue));
  /* 上限判断也得在锁里：锁外读 q_count 是数据竞争（reader 与 pump 两头同时在改） */
  if (pi->q_count >= MAX_QUEUED) {
    pi_lock_leave(&(pi->cs_queue));
    TKMEM_FREE(node->text);
    TKMEM_FREE(node);
    return;
  }
  if (pi->q_tail == NULL) {
    pi->q_head = pi->q_tail = node;
  } else {
    pi->q_tail->next = node;
    pi->q_tail = node;
  }
  pi->q_count++;
  pi_lock_leave(&(pi->cs_queue));
}

static char* queue_pop(pi_t* pi) {
  char* text = NULL;
  line_node_t* node;
  pi_lock_enter(&(pi->cs_queue));
  node = pi->q_head;
  if (node != NULL) {
    pi->q_head = node->next;
    if (pi->q_head == NULL) pi->q_tail = NULL;
    pi->q_count--;
    text = node->text;
  }
  pi_lock_leave(&(pi->cs_queue));
  if (node != NULL) TKMEM_FREE(node);
  return text;
}

#ifdef _WIN32
/* 复制当前环境，去掉 pi 自己注入的 PI_* 变量（PI_SESSION_FILE 等）；
 * 否则新起的 pi 会以为自己在已有会话里，行为异常甚至退出。 */
static wchar_t* build_child_env_block(void) {
  wchar_t* raw = GetEnvironmentStringsW();
  wchar_t* out = NULL;
  size_t out_cap = 0;
  size_t out_len = 0;
  const wchar_t* p = NULL;

  if (raw == NULL) return NULL;
  p = raw;
  while (*p != L'\0') {
    const wchar_t* entry = p;
    size_t entry_len = wcslen(entry);
    p += entry_len + 1;
    if (entry_len == 0) continue;
    if (entry[0] == L'=') continue; /* 跳过隐藏的工作目录映射项 */
    if (entry_len >= 3 && entry[0] == L'P' && entry[1] == L'I' && entry[2] == L'_') continue;
    if (out_len + entry_len + 2 > out_cap) {
      wchar_t* nw;
      out_cap = (out_len + entry_len + 2) * 2;
      /* 先赋临时指针：p = TKMEM_REALLOC(p,..) 失败时旧内容就丢了 */
      nw = (wchar_t*)TKMEM_REALLOC(out, sizeof(wchar_t) * out_cap);
      if (nw == NULL) {
        TKMEM_FREE(out);
        FreeEnvironmentStringsW(raw);
        return NULL;
      }
      out = nw;
    }
    memcpy(out + out_len, entry, sizeof(wchar_t) * (entry_len + 1));
    out_len += entry_len + 1;
  }
  /* 环境变量块以空串结尾（即最后再放一个 NUL，形成双终止）。 */
  if (out != NULL) out[out_len] = L'\0';
  FreeEnvironmentStringsW(raw);
  return out;
}
#endif /*_WIN32*/

/* 从 pi 的 stdout 读一块：>0 字节数，0 管道已关（EOF），<0 读错。 */
static int32_t pi_read_stdout(pi_t* pi, char* buf, int32_t cap) {
#ifdef _WIN32
  DWORD got = 0;
  if (!ReadFile(pi->h_stdout_read, buf, (DWORD)cap, &got, NULL)) return -1;
  return (int32_t)got;
#else /*_WIN32*/
  ssize_t n = read(pi->fd_stdout_read, buf, (size_t)cap);
  return n < 0 ? -1 : (int32_t)n;
#endif /*_WIN32*/
}

/* 把 stdout 切成一行一行塞进队列：两个平台的读取线程只各自 read，
 * 拆行/丢超长行这套只留一份（以前这份只在 Windows 实现在里）。 */
static void reader_loop(pi_t* pi) {
  char* acc = NULL;
  size_t acc_len = 0;
  size_t acc_cap = 0;
  char chunk[READ_CHUNK];
  int32_t got = 0;
  bool_t toolong = FALSE; /* 单行超长（无上限会把内存吃光）：整行丢弃，不无限 realloc */

  while ((got = pi_read_stdout(pi, chunk, (int32_t)sizeof(chunk))) > 0) {
    size_t i = 0;
    size_t start = 0;
    if (toolong) {
      /* 超长行还没完：整块丢掉，直到撞上 \n 才重新开始计行。
       * 不这么做的话后半截会被当成新行入队，送到 cJSON 里变垃圾记录。 */
      while (i < got && chunk[i] != '\n') i++;
      if (i >= got) continue;
      start = i + 1;
      i++;
      toolong = FALSE;
    }
    while (i < got) {
      if (chunk[i] == '\n') {
        size_t line_len = i - start;
        if (acc_len > 0) {
          if (acc_len + line_len + 1 > PI_MAX_LINE) {
            log_warn("piGui: 跳过超长行（>%d 字节）\n", PI_MAX_LINE);
            TKMEM_FREE(acc);
            acc = NULL;
            acc_len = 0;
            acc_cap = 0;
            /* 这里不置 toolong：换行已经看到了，这一行完完整整丢掉了，
             * 同一个块里后面的内容是新的一行，该照常处理。 */
          } else {
            char* na = (char*)TKMEM_REALLOC(acc, acc_len + line_len + 1);
            if (na == NULL) {
              log_warn("piGui: 行缓存分配失败，丢一行\n");
              TKMEM_FREE(acc);
              acc = NULL;
              acc_len = 0;
              acc_cap = 0;
            } else {
              acc = na;
              memcpy(acc + acc_len, chunk + start, line_len);
              acc_len += line_len;
              acc[acc_len] = '\0';
              if (acc_len > 0 && acc[acc_len - 1] == '\r') acc[--acc_len] = '\0';
              queue_push(pi, acc);
              acc = NULL;
              acc_len = 0;
              acc_cap = 0;
            }
          }
        } else {
          char* line = (char*)TKMEM_ALLOC(line_len + 1);
          if (line != NULL) {
            memcpy(line, chunk + start, line_len);
            line[line_len] = '\0';
            if (line_len > 0 && line[line_len - 1] == '\r') line[--line_len] = '\0';
            queue_push(pi, line);
          }
        }
        start = i + 1;
      }
      i++;
    }
    if (start < got) {
      size_t rest = got - start;
      if (acc_len + rest + 1 > PI_MAX_LINE) {
        log_warn("piGui: 丢弃超长行（>%d 字节）\n", PI_MAX_LINE);
        TKMEM_FREE(acc);
        acc = NULL;
        acc_len = 0;
        acc_cap = 0;
        toolong = TRUE;
      } else if (acc_len + rest + 1 > acc_cap) {
        char* na;
        acc_cap = (acc_len + rest + 1) * 2;
        na = (char*)TKMEM_REALLOC(acc, acc_cap);
        if (na == NULL) {
          TKMEM_FREE(acc);
          acc = NULL;
          acc_len = 0;
          acc_cap = 0;
          toolong = TRUE;
        } else {
          acc = na;
          memcpy(acc + acc_len, chunk + start, rest);
          acc_len += rest;
          acc[acc_len] = '\0';
        }
      } else {
        memcpy(acc + acc_len, chunk + start, rest);
        acc_len += rest;
        acc[acc_len] = '\0';
      }
    }
  }

  if (acc_len > 0 && !toolong) {
    queue_push(pi, acc);
    acc = NULL;
  } else if (acc != NULL) {
    TKMEM_FREE(acc);
    acc = NULL;
  }

#ifdef _WIN32
  log_warn("piGui: 读取线程结束 err=%lu got=%ld alive_ticks=%ld\n", (unsigned long)GetLastError(),
           (long)got, (long)(time_now_ms() - (pi->started_ms == 0 ? 0 : pi->started_ms)));
#else /*_WIN32*/
  log_warn("piGui: 读取线程结束 errno=%d got=%ld alive_ticks=%ld\n", errno,
           (long)got, (long)(time_now_ms() - (pi->started_ms == 0 ? 0 : pi->started_ms)));
#endif /*_WIN32*/
  pi_alive_set(pi, FALSE); /* volatile 不够：跟主线程的读要原子 */
}

#ifdef _WIN32
static DWORD WINAPI reader_thread(LPVOID param) {
  reader_loop((pi_t*)param);
  return 0;
}
#else /*_WIN32*/
static void* reader_thread_posix(void* param) {
  reader_loop((pi_t*)param);
  return NULL;
}
#endif /*_WIN32*/

bool_t pi_start(pi_t* pi, const char* cwd, const char* extra_args, pi_record_cb_t cb, void* cb_ctx,
                char** err_msg) {
  /* 项目目录已经不在了（被删掉、临时目录被清、挂载盘拔了）：两个平台都在 fork 之前拦掉。
     以前是让子进程自己去 chdir：POSIX 那边 chdir 失败就 _exit(127)，界面只看到
     「pi exited (code 127)」，日志里一行「pi 退出码=127」，侧栏还是一直在重试——
     人那边表现为「文件夹能打开，可会话就是起不来」。 */
  if (pi != NULL && cwd != NULL && !path_is_dir(cwd)) {
    log_warn("piGui: 项目目录不存在，不启动 pi：%s\n", cwd);
    app_logf("步骤：项目目录不存在，不启动 pi：%s", cwd);
    if (err_msg != NULL)
      *err_msg = xstrdupf(TR("Project folder does not exist (it may have been deleted):\n%s"), cwd);
    return FALSE;
  }
#ifdef _WIN32
  SECURITY_ATTRIBUTES sa;
  HANDLE h_stdout_write = NULL;
  HANDLE h_stdin_read = NULL;
  HANDLE h_stderr_write = NULL;
  STARTUPINFOW si;
  wchar_t* w_exe = NULL;
  wchar_t* w_cmd = NULL;
  wchar_t* w_cwd = NULL;
  char* exe_path = NULL;
  char* cmdline = NULL;
  char* describe = NULL;
  char* log_path = NULL;
  HANDLE h_log = INVALID_HANDLE_VALUE;

  if (pi == NULL || cwd == NULL) return FALSE;
  pi_stop(pi);

  pi->started_ms = time_now_ms();
  cmdline = build_command_line(extra_args, &exe_path, &describe);
  if (cmdline == NULL) {
    if (err_msg != NULL)
      *err_msg = xstrdup(TR("pi not found. Install Pi (https://pi.dev), or set PIGUI_PI_CMD to the command to start."));
    return FALSE;
  }

  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  sa.lpSecurityDescriptor = NULL;

  if (!CreatePipe(&(pi->h_stdin_read), &(pi->h_stdin_write), &sa, 0) ||
      !CreatePipe(&(pi->h_stdout_read), &h_stdout_write, &sa, 0)) {
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to create the pipe."));
    goto fail;
  }
  SetHandleInformation(pi->h_stdin_write, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(pi->h_stdout_read, HANDLE_FLAG_INHERIT, 0);

  /* stderr 写入日志文件，避免管道填满导致子进程阻塞。 */
  {
    char* dir = app_state_dir();
    log_info("piGui: 启动 pi：%s\n", describe);
    path_ensure_dir(dir);
    log_path = path_join(dir, "pi-stderr.log");
    TKMEM_FREE(dir);
    {
      wchar_t* wlog = utf8_to_utf16(log_path);
      if (wlog != NULL) {
        h_log = CreateFileW(wlog, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        TKMEM_FREE(wlog);
      }
    }
    if (h_log == INVALID_HANDLE_VALUE) {
      HANDLE r = NULL, w = NULL;
      if (CreatePipe(&r, &w, &sa, 0)) {
        h_stderr_write = w;
        SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
        CloseHandle(r);
      }
    } else {
      h_stderr_write = h_log;
    }
  }

  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = pi->h_stdin_read;
  si.hStdOutput = h_stdout_write;
  si.hStdError = h_stderr_write;

  w_exe = utf8_to_utf16(exe_path);
  w_cmd = utf8_to_utf16(cmdline);
  w_cwd = utf8_to_utf16(cwd);

  {
    wchar_t* env_block = build_child_env_block();
    DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
    BOOL ok = CreateProcessW(w_exe, w_cmd, NULL, NULL, TRUE, flags, env_block, w_cwd, &si,
                             &(pi->proc_info));
    if (env_block != NULL) TKMEM_FREE(env_block);
    if (!ok) {
      DWORD code = GetLastError();
      log_warn("piGui: 启动失败 %lu: %s\n", (unsigned long)code, cmdline);
      if (err_msg != NULL)
        *err_msg = xstrdupf("启动 pi 失败（%lu）：\n%s", (unsigned long)code, cmdline);
      TKMEM_FREE(cmdline);
      cmdline = NULL;
      goto fail;
    }
  }

  pi->h_proc = pi->proc_info.hProcess;
  CloseHandle(pi->proc_info.hThread);
  pi->proc_info.hThread = NULL;
  /* 进 Job（关句柄即杀整棵进程树）：pi 派生工具子进程时，那些孙进程也继承了
   * stdout 写端；单杀 pi 本身管道不断，reader 线程永远阻塞在 ReadFile 里。 */
  pi->h_job = CreateJobObjectW(NULL, NULL);
  if (pi->h_job != NULL) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim;
    memset(&lim, 0, sizeof(lim));
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(pi->h_job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
    if (!AssignProcessToJobObject(pi->h_job, pi->h_proc)) {
      CloseHandle(pi->h_job);
      pi->h_job = NULL; /* 已经在别的 Job 里（Win8 前不支持嵌套）：退回逐层杀 */
    }
  }
  CloseHandle(h_stdout_write);
  h_stdout_write = NULL;
  CloseHandle(pi->h_stdin_read);
  pi->h_stdin_read = NULL;
  if (h_stderr_write != NULL && h_stderr_write != h_log) CloseHandle(h_stderr_write);
  h_stderr_write = NULL;
  if (h_log != INVALID_HANDLE_VALUE) CloseHandle(h_log);
  h_log = INVALID_HANDLE_VALUE;

  pi->cb = cb;
  pi->cb_ctx = cb_ctx;
  pi->cwd = xstrdup(cwd);
  pi_alive_set(pi, TRUE);
  pi->exit_reported = FALSE;
  pi->exit_code = 0;
  pi->record_count = 0;
  TKMEM_FREE(pi->last_error);
  pi->last_error = describe;
  TKMEM_FREE(exe_path);
  TKMEM_FREE(cmdline);
  TKMEM_FREE(w_exe);
  TKMEM_FREE(w_cmd);
  TKMEM_FREE(w_cwd);

  pi->h_thread = CreateThread(NULL, 0, reader_thread, pi, 0, NULL);
  if (pi->h_thread == NULL) {
    /* 没人读 stdout：管道迟早塞死，pi 会卡在写。当启动失败处理，
     * 把刚起的进程树拆干（不能 goto fail：describe/cmdline 上面已经转移走了）。 */
    log_warn("piGui: reader 线程没建起来（%lu）：当启动失败处理\n", (unsigned long)GetLastError());
    if (err_msg != NULL) *err_msg = xstrdupf("Can't start the reader thread (%lu).", (unsigned long)GetLastError());
    if (pi->h_job != NULL) {
      CloseHandle(pi->h_job);
      pi->h_job = NULL;
    }
    if (pi->h_proc != NULL) {
      TerminateProcess(pi->h_proc, 1);
      WaitForSingleObject(pi->h_proc, 1000);
      CloseHandle(pi->h_proc);
      pi->h_proc = NULL;
    }
    pi_alive_set(pi, FALSE);
    if (pi->h_stdin_write != NULL) {
      CloseHandle(pi->h_stdin_write);
      pi->h_stdin_write = NULL;
    }
    if (pi->h_stdout_read != NULL) {
      CloseHandle(pi->h_stdout_read);
      pi->h_stdout_read = NULL;
    }
    TKMEM_FREE(log_path);
    return FALSE;
  }
  TKMEM_FREE(log_path);
  return TRUE;

fail:
  if (h_stdout_write != NULL) CloseHandle(h_stdout_write);
  if (pi->h_stdin_read != NULL) {
    CloseHandle(pi->h_stdin_read);
    pi->h_stdin_read = NULL;
  }
  if (pi->h_stdin_write != NULL) {
    CloseHandle(pi->h_stdin_write);
    pi->h_stdin_write = NULL;
  }
  if (pi->h_stdout_read != NULL) {
    CloseHandle(pi->h_stdout_read);
    pi->h_stdout_read = NULL;
  }
  if (h_stderr_write != NULL && h_stderr_write != h_log) CloseHandle(h_stderr_write);
  h_stderr_write = NULL;
  if (h_log != INVALID_HANDLE_VALUE) CloseHandle(h_log);
  if (log_path != NULL) {
    wchar_t* wlog = utf8_to_utf16(log_path);
    if (wlog != NULL) { DeleteFileW(wlog); TKMEM_FREE(wlog); }
    TKMEM_FREE(log_path);
  }
  TKMEM_FREE(describe);
  TKMEM_FREE(exe_path);
  TKMEM_FREE(cmdline);
  TKMEM_FREE(w_exe);
  TKMEM_FREE(w_cmd);
  TKMEM_FREE(w_cwd);
  return FALSE;
#else /*_WIN32*/
  int in_pipe[2] = {-1, -1}; /* [0]=给子进程的 stdin, [1]=父进程写端 */
  int out_pipe[2] = {-1, -1}; /* [0]=父进程读端, [1]=子进程的 stdout */
  char** argv = NULL;
  char** env_block = NULL;
  char* describe = NULL;
  char* log_path = NULL;
  int log_fd = -1;
  int64_t deadline = 0;
  pid_t pid;

  if (pi == NULL || cwd == NULL) return FALSE;
  pi_stop(pi);
  /* pi 已死时再往它的 stdin 写会收到 SIGPIPE（默认动作是把界面也带走）：
     当普通错处理，write() 迺 EPIPE。 */
  signal(SIGPIPE, SIG_IGN);

  pi->started_ms = time_now_ms();
  argv = build_argv(extra_args, &describe);
  if (argv == NULL) {
    if (err_msg != NULL)
      *err_msg = xstrdup(TR("pi not found. Install Pi (https://pi.dev), or set PIGUI_PI_CMD to the command to start."));
    return FALSE;
  }

  if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) {
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to create the pipe."));
    goto fail;
  }

  /* stderr 进日志文件（和 Windows 同思路）：管道填满了 pi 会卡在写。 */
  {
    char* dir = app_state_dir();
    log_info("piGui: 启动 pi：%s\n", describe == NULL ? "?" : describe);
    path_ensure_dir(dir);
    log_path = path_join(dir, "pi-stderr.log");
    TKMEM_FREE(dir);
    if (log_path != NULL) log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  }

  env_block = build_child_env_posix();

  /* fork + execvp：不经 shell，参数里带空格/引号也不会变成命令注入（Windows 那边要洗
     cmd 元字符就是因为过了 shell）。子进程另起一个进程组（父子两边都调 setpgid，避免
     竞争），pi_stop 就能杀整组——和 Windows 用 Job Object 同一个理由：孙进程也拿着
     stdout 的写端，只杀 pi 自己管道不断，reader 线程就永远阻塞在 read 里。 */
  pid = fork();
  if (pid < 0) {
    if (err_msg != NULL)
      *err_msg = xstrdupf("启动 pi 失败（errno=%d）：\n%s", errno,
                          describe == NULL ? "?" : describe);
    goto fail;
  }
  if (pid == 0) {
    /* 子进程：接上三个标准流 → 换目录 → exec。 */
    if (setpgid(0, 0) != 0) { /* 设不上也能跑，只是杀孙进程会漏 */ }
    if (dup2(in_pipe[0], STDIN_FILENO) < 0 || dup2(out_pipe[1], STDOUT_FILENO) < 0) _exit(127);
    if (log_fd >= 0) {
      dup2(log_fd, STDERR_FILENO);
    } else {
      int nullfd = open("/dev/null", O_WRONLY);
      if (nullfd >= 0) {
        dup2(nullfd, STDERR_FILENO);
        close(nullfd);
      }
    }
    close(in_pipe[0]);
    close(in_pipe[1]);
    close(out_pipe[0]);
    close(out_pipe[1]);
    if (log_fd >= 0) close(log_fd);
    if (chdir(cwd) != 0) _exit(127);
    /* 把清理过 PI_* 且补好 node 目录到 PATH 的环境真正交给子进程 */
    if (env_block != NULL) environ = env_block;
    execvp(argv[0], argv);
    _exit(127); /* exec 失败：告诉父进程 127，下面当启动失败报 */
  }
  /* 父进程 */
  setpgid(pid, pid); /* 子进程那边也调了：两边都调才能避开 fork→exec 的竞争窗口 */
  if (in_pipe[0] >= 0) close(in_pipe[0]);
  in_pipe[0] = -1;
  if (out_pipe[1] >= 0) close(out_pipe[1]);
  out_pipe[1] = -1;
  if (log_fd >= 0) close(log_fd);
  log_fd = -1;
  TKMEM_FREE(log_path);
  log_path = NULL;
  free_child_env_posix(env_block);
  env_block = NULL;

  /* exec 失败（比如 node 不在 PATH 上了）会在下一拍变成“迺 127 退出”：
     先当启动成功走下面的流程，reader 立即 EOF，pi_pump 会报退出码。 */
  {
    int st = 0;
    pid_t one = waitpid(pid, &st, WNOHANG);
    if (one == pid) {
      log_warn("piGui: pi 一上手就退了（码=%d）\n",
               WIFEXITED(st) ? WEXITSTATUS(st) : -(WTERMSIG(st)));
      if (err_msg != NULL)
        *err_msg = xstrdupf("pi 启动后立即退出（码 %d）：\n%s",
                            WIFEXITED(st) ? WEXITSTATUS(st) : -(WTERMSIG(st)),
                            describe == NULL ? "?" : describe);
      goto fail;
    }
  }

  pi->pid = pid;
  pi->fd_stdin_write = in_pipe[1];
  in_pipe[1] = -1;
  pi->fd_stdout_read = out_pipe[0];
  out_pipe[0] = -1;

  pi->cb = cb;
  pi->cb_ctx = cb_ctx;
  pi->cwd = xstrdup(cwd);
  pi_alive_set(pi, TRUE);
  pi->exit_reported = FALSE;
  pi->exit_code = 0;
  pi->record_count = 0;
  TKMEM_FREE(pi->last_error);
  pi->last_error = describe;
  describe = NULL;

  if (pthread_create(&(pi->thread), NULL, reader_thread_posix, pi) != 0) {
    /* 没人读 stdout：管道迟早塞死，pi 会卡在写。当启动失败处理，把刚起的进程组拆干。 */
    log_warn("piGui: reader 线程没建起来（errno=%d）：当启动失败处理\n", errno);
    if (err_msg != NULL) *err_msg = xstrdupf("Can't start the reader thread (%d).", errno);
    kill(-pid, SIGTERM);
    deadline = time_now_ms() + 1000;
    while (time_now_ms() < deadline && waitpid(pid, NULL, WNOHANG) == 0) usleep(20000);
    kill(-pid, SIGKILL);
    waitpid(pid, NULL, 0);
    pi->pid = -1;
    pi_alive_set(pi, FALSE);
    if (pi->fd_stdin_write >= 0) {
      close(pi->fd_stdin_write);
      pi->fd_stdin_write = -1;
    }
    if (pi->fd_stdout_read >= 0) {
      close(pi->fd_stdout_read);
      pi->fd_stdout_read = -1;
    }
    TKMEM_FREE(log_path);
    free_argv(argv);
    return FALSE;
  }
  pi->thread_started = TRUE;
  TKMEM_FREE(log_path);
  free_argv(argv); /* 串本身没人再用了（last_error 里是 describe 拼好的那句） */
  return TRUE;

fail:
  if (in_pipe[0] >= 0) close(in_pipe[0]);
  if (in_pipe[1] >= 0) close(in_pipe[1]);
  if (out_pipe[0] >= 0) close(out_pipe[0]);
  if (out_pipe[1] >= 0) close(out_pipe[1]);
  if (log_fd >= 0) close(log_fd);
  if (log_path != NULL) {
    remove(log_path);
    TKMEM_FREE(log_path);
  }
  free_child_env_posix(env_block);
  TKMEM_FREE(describe);
  free_argv(argv);
  return FALSE;
#endif
}

static bool_t pi_send_impl(pi_t* pi, cJSON* command, const char* id_prefix, char** out_id) {
  char* text;
  char* id = NULL;
  size_t len;
  bool_t ok = FALSE;

  if (out_id != NULL) *out_id = NULL;
  if (pi == NULL || command == NULL) {
    if (command != NULL) cJSON_Delete(command);
    return FALSE;
  }

  if (id_prefix != NULL) {
    id = xstrdupf("%s-%d", id_prefix, ++(pi->req_seq));
    cJSON_DeleteItemFromObject(command, "id");
    cJSON_AddStringToObject(command, "id", id);
  }

  text = cJSON_PrintUnformatted(command);
  cJSON_Delete(command);
  if (text == NULL) return FALSE;

  /* 开发用：发出去的命令打出来（附件有没有把路径递到 pi 就靠这个看），截断到 500 字 */
  {
    char brief[512];
    int32_t i;
    for (i = 0; i < (int32_t)sizeof(brief) - 4 && text[i] != '\0'; i++) brief[i] = text[i];
    brief[i] = '\0';
    if (text[i] != '\0') {
      brief[i++] = '.';
      brief[i++] = '.';
      brief[i++] = '.';
      brief[i] = '\0';
    }
    log_debug("piGui: 发 → %s\n", brief);
  }

  len = strlen(text);
#ifdef _WIN32
  if (pi->h_stdin_write != NULL) {
    DWORD total = (DWORD)len + 1, off = 0;
    char* buf = (char*)TKMEM_ALLOC(len + 1);
    if (buf != NULL) {
      memcpy(buf, text, len);
      buf[len] = '\n';
      pi_lock_enter(&(pi->cs_write));
      /* 锁内再复查一次：pi_stop 可能在上面判空之后、拿到锁之前把句柄关了，
       * 对已关句柄 WriteFile 是未定义行为。 */
      if (pi->h_stdin_write == NULL) {
        ok = FALSE;
      } else {
        /* 循环写到写完：单次 WriteFile 可能只吐一半（带 base64 图片的大消息），
         * 只写一次会把 JSONL 帧弄断流。 */
        ok = TRUE;
        while (off < total) {
          DWORD wr = 0;
          if (!WriteFile(pi->h_stdin_write, buf + off, total - off, &wr, NULL) || wr == 0) {
            ok = FALSE;
            break;
          }
          off += wr;
        }
      }
      pi_lock_leave(&(pi->cs_write));
      TKMEM_FREE(buf);
    }
  }
#else /*_WIN32*/
  if (pi->fd_stdin_write >= 0) {
    size_t total = len + 1, off = 0;
    char* buf = (char*)TKMEM_ALLOC(len + 1);
    if (buf != NULL) {
      memcpy(buf, text, len);
      buf[len] = '\n';
      pi_lock_enter(&(pi->cs_write));
      /* 同上：锁内再复查一次（fd 0 也是合法描述符，所以用 >=0 判“有没有”）。 */
      if (pi->fd_stdin_write < 0) {
        ok = FALSE;
      } else {
        /* 也是一路写到写完；SIGPIPE 已 SIG_IGN，pi 死了 write 迺 EPIPE，算发送失败。 */
        ok = TRUE;
        while (off < total) {
          ssize_t wr = write(pi->fd_stdin_write, buf + off, total - off);
          if (wr <= 0) {
            if (errno == EINTR) continue;
            ok = FALSE;
            break;
          }
          off += (size_t)wr;
        }
      }
      pi_lock_leave(&(pi->cs_write));
      TKMEM_FREE(buf);
    }
  }
#endif /*_WIN32*/
  /* cJSON_PrintUnformatted 用 malloc：释放必须用 cJSON_free，
   * TKMEM_FREE 是 awtk.dll 里的分配器，跨 DLL 堆必崩。 */
  cJSON_free(text);
  if (!ok) {
    TKMEM_FREE(id);
    return FALSE;
  }
  if (out_id != NULL) {
    *out_id = id;
  } else {
    TKMEM_FREE(id);
  }
  return TRUE;
}

char* pi_send(pi_t* pi, cJSON* command, const char* id_prefix) {
  char* id = NULL;
  pi_send_impl(pi, command, id_prefix, &id);
  return id;
}

bool_t pi_send_simple(pi_t* pi, const char* type) {
  cJSON* cmd = cJSON_CreateObject();
  if (cmd == NULL) return FALSE;
  cJSON_AddStringToObject(cmd, "type", type);
  /* 以前写 pi_send(..., NULL) != NULL：不带 id 时 pi_send 成功也返 NULL，
   * 这个函数永远报失败。现在直接看发送成没成。 */
  return pi_send_impl(pi, cmd, NULL, NULL);
}

int32_t pi_pump(pi_t* pi, int32_t max) {
  int32_t n = 0;
  char* line;

  if (pi == NULL) return 0;
  while (n < max && (line = queue_pop(pi)) != NULL) {
    n++;
    pi->record_count++;
    if (*line != '\0') {
      cJSON* rec = cJSON_Parse(line);
      if (rec != NULL) {
        if (pi->cb != NULL) pi->cb(pi->cb_ctx, rec);
        cJSON_Delete(rec);
      } else {
        log_warn("无法解析的记录: %s", line);
      }
    }
    TKMEM_FREE(line);
  }

  if (!pi_alive_get(pi) && !pi->exit_reported) {
    bool_t empty = FALSE;
    pi_lock_enter(&(pi->cs_queue));
    empty = (pi->q_head == NULL);
    pi_lock_leave(&(pi->cs_queue));
    /* 队列里还有残留就先发完再报退出：早发 __process_exit 会把未消费的记录丢下 */
    if (empty) {
    cJSON* rec;
    pi->exit_reported = TRUE;
#ifdef _WIN32
    if (pi->h_proc != NULL) {
      DWORD code = 0;
      if (GetExitCodeProcess(pi->h_proc, &code)) pi->exit_code = (int32_t)code;
      log_warn("piGui: pi 退出码=%lu\n", (unsigned long)code);
    }
#else /*_WIN32*/
    if (pi->pid > 0) {
      /* reader 线程看到 EOF 只说明管道断了，退出码要 waitpid 才有（WNOHANG：
         不能在这里等，等就是界面卡住）。收着了 pid 也就没了，pi_stop 不会再收。 */
      int st = 0;
      pid_t r = waitpid(pi->pid, &st, WNOHANG);
      if (r == pi->pid) {
        pi->exit_code = WIFEXITED(st) ? (int32_t)WEXITSTATUS(st) : (int32_t)(128 + WTERMSIG(st));
        log_warn("piGui: pi 退出码=%d\n", (int)pi->exit_code);
      }
    }
#endif /*_WIN32*/
    rec = cJSON_CreateObject();
    if (rec != NULL) {
      cJSON_AddStringToObject(rec, "type", "__process_exit");
      cJSON_AddNumberToObject(rec, "exitCode", pi->exit_code);
      if (pi->cb != NULL) pi->cb(pi->cb_ctx, rec);
      cJSON_Delete(rec);
    }
    }
  }
  return n;
}

void pi_stop(pi_t* pi) {
  if (pi == NULL) return;
#ifdef _WIN32
  /* 写 stdin 要在 cs_write 锁里关：另一边 pi_send 可能正拿同一句柄 WriteFile，
   * 锁外关闭 = 往已关句柄里写（崩）。判空也放到锁内，跟 pi_send 的复查配对。 */
  pi_lock_enter(&(pi->cs_write));
  if (pi->h_stdin_write != NULL) {
    CloseHandle(pi->h_stdin_write);
    pi->h_stdin_write = NULL;
  }
  pi_lock_leave(&(pi->cs_write));
  if (pi->h_proc != NULL) {
    if (WaitForSingleObject(pi->h_proc, 3000) != WAIT_OBJECT_0) {
      TerminateProcess(pi->h_proc, 1);
      WaitForSingleObject(pi->h_proc, 1000);
    }
  }
  /* 先断 Job：把继承了 stdout 写端的孙进程一并杀掉，管道才会真 EOF。
   * （没 Job 时只杀了 pi 自己，孙进程还在，reader 的 ReadFile 永远阻塞，
   * 后面销毁 cs/释放 pi 就是 UAF + 已销毁临界区崩溃。） */
  if (pi->h_job != NULL) {
    CloseHandle(pi->h_job);
    pi->h_job = NULL;
  }
  /* 取消阻塞中的 ReadFile，再把 reader 线程真正等死：不等超时，不等完不往下走。 */
  if (pi->h_thread != NULL) {
    if (pi->h_stdout_read != NULL) CancelIoEx(pi->h_stdout_read, NULL);
    WaitForSingleObject(pi->h_thread, INFINITE);
    CloseHandle(pi->h_thread);
    pi->h_thread = NULL;
  }
  if (pi->h_proc != NULL) {
    CloseHandle(pi->h_proc);
    pi->h_proc = NULL;
  }
  if (pi->h_stdout_read != NULL) {
    CloseHandle(pi->h_stdout_read);
    pi->h_stdout_read = NULL;
  }
#else /*_WIN32*/
  /* 和 Windows 同口径：写端在 cs_write 锁里关（pi_send 可能正拿同一个 fd 写），
     判空也放锁里，跟 pi_send 的复查配对。 */
  pi_lock_enter(&(pi->cs_write));
  if (pi->fd_stdin_write >= 0) {
    close(pi->fd_stdin_write);
    pi->fd_stdin_write = -1;
  }
  pi_lock_leave(&(pi->cs_write));

  if (pi->pid > 0) {
    int st = 0;
    pid_t r = 0;
    int64_t deadline;
    /* 先给 3 秒自己退（stdin 已关，正常 pi 会收尾退出），不行再杀整组。
       Windows 那边是 Job Object，这边是进程组：都是为了把继承了 stdout 写端
       的孙进程一并掉，reader 的 read 才会拿到 EOF。 */
    deadline = time_now_ms() + 3000;
    while (time_now_ms() < deadline) {
      r = waitpid(pi->pid, &st, WNOHANG);
      if (r != 0) break;
      usleep(20000);
    }
    if (r == 0) {
      kill(-pi->pid, SIGTERM);
      deadline = time_now_ms() + 1000;
      while (time_now_ms() < deadline) {
        r = waitpid(pi->pid, &st, WNOHANG);
        if (r != 0) break;
        usleep(20000);
      }
      if (r == 0) {
        kill(-pi->pid, SIGKILL);
        r = waitpid(pi->pid, &st, 0);
      }
    }
    if (r == pi->pid) {
      if (WIFEXITED(st)) {
        pi->exit_code = (int32_t)WEXITSTATUS(st);
      } else if (WIFSIGNALED(st)) {
        pi->exit_code = (int32_t)(128 + WTERMSIG(st));
      }
    }
  }
  /* 等 reader 线程真退出再往下走（不等完就释放 pi / 销锁 = UAF）。 */
  if (pi->thread_started) {
    pthread_join(pi->thread, NULL);
    pi->thread_started = FALSE;
  }
  if (pi->fd_stdout_read >= 0) {
    close(pi->fd_stdout_read);
    pi->fd_stdout_read = -1;
  }
  pi->pid = -1;
#endif /*_WIN32*/
  pi_alive_set(pi, FALSE);
}

void pi_destroy(pi_t* pi) {
  if (pi == NULL) return;
  pi_stop(pi);
  {
    char* line;
    while ((line = queue_pop(pi)) != NULL) TKMEM_FREE(line);
  }
  pi_lock_free(&(pi->cs_write));
  pi_lock_free(&(pi->cs_queue));
  TKMEM_FREE(pi->cwd);
  TKMEM_FREE(pi->last_error);
  TKMEM_FREE(pi);
}

bool_t pi_is_alive(pi_t* pi) {
  return pi != NULL ? pi_alive_get(pi) : FALSE;
}

const char* pi_cwd(pi_t* pi) {
  return pi == NULL ? NULL : pi->cwd;
}

const char* pi_last_error(pi_t* pi) {
  return pi == NULL ? NULL : pi->last_error;
}

int32_t pi_record_count(pi_t* pi) {
  return pi == NULL ? 0 : pi->record_count;
}

/* ==================== Node.js / pi 安装检测与一键安装 ==================== */

#ifdef _WIN32
static void save_custom_node_dir(const char* dir) {
  char* base = app_state_dir();
  char* f = NULL;
  if (base == NULL || dir == NULL || dir[0] == '\0') {
    TKMEM_FREE(base);
    return;
  }
  path_ensure_dir(base);
  f = path_join(base, "node_dir.txt");
  if (f != NULL) {
    wchar_t* wf = (wchar_t*)win_utf8_to_utf16(f);
    if (wf != NULL) {
      FILE* fp = _wfopen(wf, L"wb");
      if (fp != NULL) {
        fprintf(fp, "%s\n", dir);
        fclose(fp);
      }
      TKMEM_FREE(wf);
    }
    TKMEM_FREE(f);
  }
  TKMEM_FREE(base);
}

static bool_t load_custom_node_dir(char* out, size_t cap) {
  char* base = app_state_dir();
  char* f = NULL;
  bool_t ok = FALSE;
  if (out == NULL || cap == 0) {
    TKMEM_FREE(base);
    return FALSE;
  }
  out[0] = '\0';
  if (base == NULL) return FALSE;
  f = path_join(base, "node_dir.txt");
  if (f != NULL) {
    wchar_t* wf = (wchar_t*)win_utf8_to_utf16(f);
    if (wf != NULL) {
      FILE* fp = _wfopen(wf, L"rb");
      if (fp != NULL) {
        if (fgets(out, (int)cap, fp) != NULL) {
          size_t n = strlen(out);
          while (n > 0 && (out[n - 1] == '\r' || out[n - 1] == '\n' || out[n - 1] == ' ')) {
            out[--n] = '\0';
          }
          if (n > 0) ok = TRUE;
        }
        fclose(fp);
      }
      TKMEM_FREE(wf);
    }
    TKMEM_FREE(f);
  }
  TKMEM_FREE(base);
  return ok;
}

/* 当 C 盘剩余空间 < 4 GB 时，自动在 D..Z 固定本地磁盘里挑剩余空间最大的盘安装 Node.js */
static bool_t pick_alt_node_dir(char* out, size_t cap, double* out_c_gb) {
  ULARGE_INTEGER c_free;
  DWORD mask;
  wchar_t best_letter = 0;
  ULONGLONG best_free = 0;
  const ULONGLONG kMinC = (ULONGLONG)4096 * 1024 * 1024; /* 4 GB */
  const ULONGLONG kMinAlt = (ULONGLONG)512 * 1024 * 1024; /* 512 MB */
  c_free.QuadPart = 0;
  if (GetDiskFreeSpaceExW(L"C:\\", &c_free, NULL, NULL)) {
    if (out_c_gb != NULL) *out_c_gb = (double)c_free.QuadPart / (1024.0 * 1024.0 * 1024.0);
    if (c_free.QuadPart >= kMinC) {
      return FALSE; /* C 盘空间充足，走默认安装路径即可 */
    }
  } else {
    if (out_c_gb != NULL) *out_c_gb = 0.0;
  }
  mask = GetLogicalDrives();
  {
    int i;
    for (i = 3; i < 26; i++) { /* D(3) .. Z(25) */
      wchar_t root[4];
      ULARGE_INTEGER fb;
      if ((mask & (1u << i)) == 0) continue;
      root[0] = (wchar_t)(L'A' + i);
      root[1] = L':';
      root[2] = L'\\';
      root[3] = L'\0';
      if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
      fb.QuadPart = 0;
      if (GetDiskFreeSpaceExW(root, &fb, NULL, NULL) && fb.QuadPart >= kMinAlt &&
          fb.QuadPart > best_free) {
        best_free = fb.QuadPart;
        best_letter = root[0];
      }
    }
  }
  if (best_letter != 0) {
    tk_snprintf(out, cap, "%c:\\nodejs", (char)best_letter);
    return TRUE;
  }
  return FALSE;
}

bool_t pi_node_install_plan(char* out_dir, size_t cap, bool_t* out_c_low, double* out_c_gb) {
  char* custom = env_get("PIGUI_NODE_INSTALL_CMD");
  char alt_dir[128];
  double c_gb = 0.0;
  if (out_dir != NULL && cap > 0) out_dir[0] = '\0';
  if (out_c_low != NULL) *out_c_low = FALSE;
  if (out_c_gb != NULL) *out_c_gb = 0.0;
  if (custom != NULL && custom[0] != '\0') {
    TKMEM_FREE(custom);
    return FALSE;
  }
  TKMEM_FREE(custom);
  if (pick_alt_node_dir(alt_dir, sizeof(alt_dir), &c_gb)) {
    if (out_dir != NULL && cap > 0) tk_snprintf(out_dir, cap, "%s", alt_dir);
    if (out_c_low != NULL) *out_c_low = TRUE;
    if (out_c_gb != NULL) *out_c_gb = c_gb;
    return TRUE;
  }
  {
    char* pf = env_get("ProgramFiles");
    if (out_dir != NULL && cap > 0) {
      tk_snprintf(out_dir, cap, "%s\\nodejs",
                  (pf != NULL && pf[0] != '\0') ? pf : "C:\\Program Files");
    }
    TKMEM_FREE(pf);
  }
  if (out_c_low != NULL) *out_c_low = FALSE;
  if (out_c_gb != NULL) *out_c_gb = c_gb;
  return TRUE;
}

/* 查 node.exe / npm.cmd：先查 PATH，再查保存的自定义盘，再兜底查默认安装目录 */
static char* find_node_bin(const char* name) {
  char* p = find_in_path(name);
  if (p != NULL) return p;
  {
    char saved[512];
    if (load_custom_node_dir(saved, sizeof(saved))) {
      char* cand = xstrdupf("%s\\%s", saved, name);
      if (cand != NULL && file_exists_utf8(cand)) return cand;
      TKMEM_FREE(cand);
    }
  }
  {
    char* pf = env_get("ProgramFiles");
    if (pf != NULL && pf[0] != '\0') {
      char* cand = xstrdupf("%s\\nodejs\\%s", pf, name);
      if (cand != NULL && file_exists_utf8(cand)) {
        TKMEM_FREE(pf);
        return cand;
      }
      TKMEM_FREE(cand);
    }
    TKMEM_FREE(pf);
  }
  {
    char* local = env_get("LOCALAPPDATA");
    if (local != NULL && local[0] != '\0') {
      char* cand = xstrdupf("%s\\Programs\\nodejs\\%s", local, name);
      if (cand != NULL && file_exists_utf8(cand)) {
        TKMEM_FREE(local);
        return cand;
      }
      TKMEM_FREE(cand);
    }
    TKMEM_FREE(local);
  }
  return NULL;
}
#endif

bool_t pi_has_node(void) {
  if (env_get_bool("PIGUI_SIMULATE_NO_NODE")) return FALSE;
#ifdef _WIN32
  {
    char* n = find_node_bin("node.exe");
    char* m = find_node_bin("npm.cmd");
    bool_t ok = (n != NULL && m != NULL);
    TKMEM_FREE(n);
    TKMEM_FREE(m);
    return ok;
  }
#else
  {
    char* n = find_posix_bin("node");
    char* m = find_posix_bin("npm");
    bool_t ok = (n != NULL && m != NULL);
    TKMEM_FREE(n);
    TKMEM_FREE(m);
    return ok;
  }
#endif
}

bool_t pi_is_installed(void) {
  if (env_get_bool("PIGUI_SIMULATE_NO_PI")) return FALSE;
#ifdef _WIN32
  {
    char* exe = NULL;
    char* desc = NULL;
    char* cmd = build_command_line(NULL, &exe, &desc);
    bool_t ok = (cmd != NULL);
    TKMEM_FREE(cmd);
    TKMEM_FREE(exe);
    TKMEM_FREE(desc);
    return ok;
  }
#else
  {
    char* desc = NULL;
    char** argv = build_argv(NULL, &desc);
    bool_t ok = (argv != NULL);
    free_argv(argv);
    TKMEM_FREE(desc);
    return ok;
  }
#endif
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
      /* npm 进度条常用 \r 覆盖行：转成换行或忽略连续 \r */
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

struct _pi_install_t {
  sb_t buf;
  bool_t done;
  int32_t exit_code;
#ifdef _WIN32
  CRITICAL_SECTION cs;
  HANDLE h_proc;
  HANDLE h_read;
  HANDLE h_thread;
#else
  pthread_mutex_t mu;
  pthread_t th;
  bool_t th_started;
  char* cmd;
#endif
};

#ifdef _WIN32
static DWORD WINAPI install_reader_thread(LPVOID arg) {
  pi_install_t* inst = (pi_install_t*)arg;
  char chunk[2048];
  DWORD got = 0;
  DWORD ec = 1;
  while (inst->h_read != NULL && ReadFile(inst->h_read, chunk, sizeof(chunk), &got, NULL) && got > 0) {
    EnterCriticalSection(&inst->cs);
    install_append_clean(&inst->buf, chunk, (size_t)got);
    LeaveCriticalSection(&inst->cs);
  }
  if (inst->h_proc != NULL) {
    WaitForSingleObject(inst->h_proc, 10000);
    if (!GetExitCodeProcess(inst->h_proc, &ec)) ec = 1;
  }
  EnterCriticalSection(&inst->cs);
  inst->exit_code = (int32_t)ec;
  inst->done = TRUE;
  LeaveCriticalSection(&inst->cs);
  return 0;
}

/* 找到真正的 cmd.exe（优先 %ComSpec%，其次 %SystemRoot%\System32\cmd.exe） */
static char* find_cmd_exe(void) {
  char* comspec = env_get("ComSpec");
  if (comspec != NULL && comspec[0] != '\0' && file_exists_utf8(comspec)) {
    return comspec;
  }
  TKMEM_FREE(comspec);
  {
    char* sys = env_get("SystemRoot");
    char* p = xstrdupf("%s\\System32\\cmd.exe", (sys != NULL && sys[0] != '\0') ? sys : "C:\\Windows");
    TKMEM_FREE(sys);
    if (p != NULL && file_exists_utf8(p)) return p;
    TKMEM_FREE(p);
  }
  {
    char* p = find_in_path("cmd.exe");
    if (p != NULL) return p;
  }
  return xstrdup("C:\\Windows\\System32\\cmd.exe");
}

static pi_install_t* install_spawn_cmd(const char* cmdline, char** err_msg) {
  pi_install_t* inst = NULL;
  char* cmd_exe = find_cmd_exe();
  wchar_t* w_exe = NULL;
  wchar_t* w_cmd = NULL;
  SECURITY_ATTRIBUTES sa;
  HANDLE h_read = NULL;
  HANDLE h_write = NULL;
  STARTUPINFOW si;
  PROCESS_INFORMATION pi_info;

  memset(&sa, 0, sizeof(sa));
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  if (!CreatePipe(&h_read, &h_write, &sa, 0)) {
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to create the pipe."));
    TKMEM_FREE(cmd_exe);
    return NULL;
  }
  SetHandleInformation(h_read, HANDLE_FLAG_INHERIT, 0);

  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = h_write;
  si.hStdError = h_write;
  si.hStdInput = INVALID_HANDLE_VALUE;
  memset(&pi_info, 0, sizeof(pi_info));

  w_exe = (wchar_t*)win_utf8_to_utf16(cmd_exe);
  w_cmd = (wchar_t*)win_utf8_to_utf16(cmdline);
  if (w_exe == NULL || w_cmd == NULL ||
      !CreateProcessW(w_exe, w_cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi_info)) {
    unsigned long le = (unsigned long)GetLastError();
    log_warn("piGui: 启动安装进程失败 err=%lu exe=%s cmd=%s\n", le, cmd_exe == NULL ? "?" : cmd_exe,
             cmdline == NULL ? "?" : cmdline);
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to start the installer process."));
    CloseHandle(h_read);
    CloseHandle(h_write);
    TKMEM_FREE(w_exe);
    TKMEM_FREE(w_cmd);
    TKMEM_FREE(cmd_exe);
    return NULL;
  }
  CloseHandle(h_write);
  CloseHandle(pi_info.hThread);
  TKMEM_FREE(w_exe);
  TKMEM_FREE(w_cmd);
  TKMEM_FREE(cmd_exe);

  inst = TKMEM_ZALLOC(pi_install_t);
  if (inst == NULL) {
    TerminateProcess(pi_info.hProcess, 1);
    CloseHandle(pi_info.hProcess);
    CloseHandle(h_read);
    return NULL;
  }
  InitializeCriticalSection(&inst->cs);
  sb_init(&inst->buf);
  inst->h_proc = pi_info.hProcess;
  inst->h_read = h_read;
  inst->h_thread = CreateThread(NULL, 0, install_reader_thread, inst, 0, NULL);
  if (inst->h_thread == NULL) {
    TerminateProcess(inst->h_proc, 1);
    CloseHandle(inst->h_proc);
    CloseHandle(inst->h_read);
    sb_free(&inst->buf);
    DeleteCriticalSection(&inst->cs);
    TKMEM_FREE(inst);
    return NULL;
  }
  return inst;
}

pi_install_t* pi_install_node_start(char** err_msg) {
  char* custom = env_get("PIGUI_NODE_INSTALL_CMD");
  char* cmd_exe = find_cmd_exe();
  char* cmdline = NULL;
  pi_install_t* inst = NULL;

  if (custom != NULL && custom[0] != '\0') {
    cmdline = xstrdupf("\"%s\" /s /c \"%s\"", cmd_exe, custom);
  } else {
    char* winget = find_in_path("winget.exe");
    if (winget == NULL) winget = find_in_path("winget");
    if (winget == NULL) {
      ShellExecuteW(NULL, L"open", L"https://nodejs.org/", NULL, NULL, SW_SHOWNORMAL);
      if (err_msg != NULL) {
        *err_msg = xstrdup(TR("winget not found. Opened https://nodejs.org/ in your browser — install Node.js LTS, then restart piGui."));
      }
      TKMEM_FREE(custom);
      TKMEM_FREE(cmd_exe);
      return NULL;
    }
    {
      char alt_dir[128];
      double c_gb = 0.0;
      if (pick_alt_node_dir(alt_dir, sizeof(alt_dir), &c_gb)) {
        save_custom_node_dir(alt_dir);
        app_logf("步骤：C 盘剩余空间 %.1f GB (< 4 GB)，自动将 Node.js 安装到 %s", c_gb, alt_dir);
        cmdline = xstrdupf("\"%s\" /s /c \"\"%s\" install -e --id OpenJS.NodeJS.LTS --location \"%s\" --accept-source-agreements --accept-package-agreements\"",
                           cmd_exe, winget, alt_dir);
      } else {
        app_logf("步骤：C 盘剩余空间 %.1f GB，将 Node.js 安装到默认目录", c_gb);
        cmdline = xstrdupf("\"%s\" /s /c \"\"%s\" install -e --id OpenJS.NodeJS.LTS --accept-source-agreements --accept-package-agreements\"",
                           cmd_exe, winget);
      }
    }
    TKMEM_FREE(winget);
  }
  TKMEM_FREE(custom);
  TKMEM_FREE(cmd_exe);
  inst = install_spawn_cmd(cmdline, err_msg);
  TKMEM_FREE(cmdline);
  return inst;
}

pi_install_t* pi_install_start(char** err_msg) {
  char* custom = env_get("PIGUI_PI_INSTALL_CMD");
  char* npm_path = NULL;
  char* cmd_exe = find_cmd_exe();
  char* cmdline = NULL;
  pi_install_t* inst = NULL;

  if (custom != NULL && custom[0] != '\0') {
    cmdline = xstrdupf("\"%s\" /s /c \"%s\"", cmd_exe, custom);
  } else {
    npm_path = find_node_bin("npm.cmd");
    if (npm_path == NULL) npm_path = find_node_bin("npm");
    if (npm_path == NULL) {
      if (err_msg != NULL) {
        *err_msg = xstrdup(TR("Node.js / npm not found. Install Node.js (https://nodejs.org) first, then try again."));
      }
      TKMEM_FREE(custom);
      TKMEM_FREE(cmd_exe);
      return NULL;
    }
    {
      char* npm_dir = path_parent(npm_path);
      cmdline = xstrdupf("\"%s\" /s /c \"set \"PATH=%s;%%PATH%%\" && \"%s\" install -g @earendil-works/pi-coding-agent\"",
                         cmd_exe, npm_dir == NULL ? "" : npm_dir, npm_path);
      TKMEM_FREE(npm_dir);
    }
  }
  TKMEM_FREE(custom);
  TKMEM_FREE(npm_path);
  TKMEM_FREE(cmd_exe);
  inst = install_spawn_cmd(cmdline, err_msg);
  TKMEM_FREE(cmdline);
  return inst;
}

pi_install_t* pi_install_script_start(char** err_msg) {
  char* cmd_exe = find_cmd_exe();
  char* ps_exe = find_in_path("powershell.exe");
  char* cmdline = NULL;
  pi_install_t* inst = NULL;
  if (ps_exe == NULL) {
    char* sys = env_get("SystemRoot");
    char* cand = xstrdupf("%s\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",
                          (sys != NULL && sys[0] != '\0') ? sys : "C:\\Windows");
    TKMEM_FREE(sys);
    if (cand != NULL && file_exists_utf8(cand)) {
      ps_exe = cand;
    } else {
      TKMEM_FREE(cand);
      ps_exe = xstrdup("powershell");
    }
  }
  cmdline = xstrdupf("\"%s\" /s /c \"\"%s\" -NoProfile -ExecutionPolicy Bypass -Command \"irm https://pi.dev/install.ps1 | iex\"\"",
                     cmd_exe, ps_exe);
  TKMEM_FREE(ps_exe);
  TKMEM_FREE(cmd_exe);
  inst = install_spawn_cmd(cmdline, err_msg);
  TKMEM_FREE(cmdline);
  return inst;
}

static char* find_powershell_exe(void) {
  char* p = find_in_path("pwsh.exe");
  if (p != NULL) return p;
  p = find_in_path("powershell.exe");
  if (p != NULL) return p;
  {
    char* sys = env_get("SystemRoot");
    char* cand = xstrdupf("%s\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",
                          (sys != NULL && sys[0] != '\0') ? sys : "C:\\Windows");
    TKMEM_FREE(sys);
    if (cand != NULL && file_exists_utf8(cand)) return cand;
    TKMEM_FREE(cand);
  }
  return NULL;
}

bool_t pi_open_config_console(const char* cwd, char** err_msg) {
  char* ps_exe = find_powershell_exe();
  char* wt_exe = ps_exe != NULL ? find_in_path("wt.exe") : NULL;
  char* cmd_exe = NULL;
  char* target_exe = NULL;
  char* pi_cmd = NULL;
  char* launcher = NULL;
  char* node_exe = NULL;
  char* node_dir = NULL;
  char* custom = NULL;
  char* cmdline = NULL;
  wchar_t* w_exe = NULL;
  wchar_t* w_cmd = NULL;
  wchar_t* w_cwd = NULL;
  wchar_t* env_block = NULL;
  DWORD flags = 0;
  STARTUPINFOW si;
  PROCESS_INFORMATION pi_info;
  bool_t ok = FALSE;

  {
    char* ov = env_get("PIGUI_PI_CMD");
    if (ov != NULL && ov[0] != '\0') {
      custom = ov;
    } else {
      TKMEM_FREE(ov);
    }
  }

  node_exe = find_node_bin("node.exe");
  if (node_exe != NULL) node_dir = path_parent(node_exe);

  if (custom == NULL) {
    char* profile = user_profile_dir();
    if (profile != NULL) {
      char* cand = path_join(profile, ".pi\\agent\\bin\\pi-launcher.js");
      if (cand != NULL && file_exists_utf8(cand)) launcher = cand;
      else TKMEM_FREE(cand);
      TKMEM_FREE(profile);
    }
    if (launcher == NULL || node_exe == NULL) {
      pi_cmd = find_pi_win_bin();
    }
  }

  if (ps_exe != NULL) {
    /* 优先使用 PowerShell（若装有 Windows Terminal wt.exe 则用 wt 承载 PowerShell，
     * 避免旧版 cmd conhost 渲染 TUI 错位）。 */
    const char* sep = (wt_exe != NULL) ? "\\;" : ";";
    char* ps_run = NULL;
    char* ps_body = NULL;
    if (custom != NULL) {
      ps_run = xstrdup(custom);
    } else if (launcher != NULL && node_exe != NULL) {
      ps_run = xstrdupf("& '%s' '%s'", node_exe, launcher);
    } else if (pi_cmd != NULL) {
      ps_run = xstrdupf("& '%s'", pi_cmd);
    } else {
      ps_run = xstrdup("pi");
    }
    if (node_dir != NULL && node_dir[0] != '\0') {
      ps_body = xstrdupf("$env:PATH='%s'+[IO.Path]::PathSeparator+$env:PATH%s %s", node_dir, sep, ps_run);
    } else {
      ps_body = xstrdup(ps_run);
    }
    if (wt_exe != NULL) {
      target_exe = wt_exe;
      flags = 0;
      if (cwd != NULL && cwd[0] != '\0') {
        cmdline = xstrdupf("\"%s\" -d \"%s\" \"%s\" -NoExit -Command \"%s\"", wt_exe, cwd, ps_exe, ps_body);
      } else {
        cmdline = xstrdupf("\"%s\" \"%s\" -NoExit -Command \"%s\"", wt_exe, ps_exe, ps_body);
      }
    } else {
      target_exe = ps_exe;
      flags = CREATE_NEW_CONSOLE;
      cmdline = xstrdupf("\"%s\" -NoExit -Command \"%s\"", ps_exe, ps_body);
    }
    TKMEM_FREE(ps_run);
    TKMEM_FREE(ps_body);
  } else {
    /* 未找到 PowerShell 时兜底使用 cmd.exe */
    char* inner = NULL;
    cmd_exe = find_cmd_exe();
    target_exe = cmd_exe;
    flags = CREATE_NEW_CONSOLE;
    if (custom != NULL) {
      inner = xstrdup(custom);
    } else if (launcher != NULL && node_exe != NULL) {
      inner = xstrdupf("\"%s\" \"%s\"", node_exe, launcher);
    } else if (pi_cmd != NULL) {
      inner = xstrdupf("\"%s\"", pi_cmd);
    } else {
      inner = xstrdup("pi");
    }
    if (node_dir != NULL && node_dir[0] != '\0') {
      cmdline = xstrdupf("\"%s\" /s /k \"set \"PATH=%s;%%PATH%%\" && %s\"", cmd_exe, node_dir, inner);
    } else {
      cmdline = xstrdupf("\"%s\" /s /k \"%s\"", cmd_exe, inner);
    }
    TKMEM_FREE(inner);
  }

  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  memset(&pi_info, 0, sizeof(pi_info));
  w_exe = (wchar_t*)win_utf8_to_utf16(target_exe);
  w_cmd = (wchar_t*)win_utf8_to_utf16(cmdline);
  if (cwd != NULL && cwd[0] != '\0') w_cwd = (wchar_t*)win_utf8_to_utf16(cwd);
  env_block = build_child_env_block();
  if (env_block != NULL) flags |= CREATE_UNICODE_ENVIRONMENT;

  if (w_exe != NULL && w_cmd != NULL &&
      CreateProcessW(w_exe, w_cmd, NULL, NULL, FALSE, flags, env_block, w_cwd, &si, &pi_info)) {
    CloseHandle(pi_info.hThread);
    CloseHandle(pi_info.hProcess);
    ok = TRUE;
  } else {
    log_warn("piGui: 打开 pi 配置控制台失败 err=%lu cmd=%s\n", (unsigned long)GetLastError(),
             cmdline == NULL ? "?" : cmdline);
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to open the pi configuration console."));
  }

  TKMEM_FREE(env_block);
  TKMEM_FREE(w_cwd);
  TKMEM_FREE(w_cmd);
  TKMEM_FREE(w_exe);
  TKMEM_FREE(cmdline);
  TKMEM_FREE(custom);
  TKMEM_FREE(launcher);
  TKMEM_FREE(node_dir);
  TKMEM_FREE(node_exe);
  TKMEM_FREE(pi_cmd);
  TKMEM_FREE(cmd_exe);
  TKMEM_FREE(wt_exe);
  TKMEM_FREE(ps_exe);
  return ok;
}

bool_t pi_install_poll(pi_install_t* inst, sb_t* out_text, bool_t* out_done, int32_t* out_code) {
  bool_t got = FALSE;
  if (inst == NULL) return FALSE;
  EnterCriticalSection(&inst->cs);
  if (inst->buf.len > 0) {
    if (out_text != NULL) sb_append_n(out_text, sb_str(&inst->buf), inst->buf.len);
    sb_clear(&inst->buf);
    got = TRUE;
  }
  if (out_done != NULL) *out_done = inst->done;
  if (out_code != NULL) *out_code = inst->exit_code;
  if (inst->done) got = TRUE;
  LeaveCriticalSection(&inst->cs);
  return got;
}

void pi_install_close(pi_install_t* inst) {
  if (inst == NULL) return;
  if (inst->h_proc != NULL && !inst->done) {
    TerminateProcess(inst->h_proc, 1);
  }
  if (inst->h_read != NULL) {
    CloseHandle(inst->h_read);
    inst->h_read = NULL;
  }
  if (inst->h_thread != NULL) {
    WaitForSingleObject(inst->h_thread, 3000);
    CloseHandle(inst->h_thread);
    inst->h_thread = NULL;
  }
  if (inst->h_proc != NULL) {
    CloseHandle(inst->h_proc);
    inst->h_proc = NULL;
  }
  sb_free(&inst->buf);
  DeleteCriticalSection(&inst->cs);
  TKMEM_FREE(inst);
}
#else
bool_t pi_node_install_plan(char* out_dir, size_t cap, bool_t* out_c_low, double* out_c_gb) {
  if (out_dir != NULL && cap > 0) out_dir[0] = '\0';
  if (out_c_low != NULL) *out_c_low = FALSE;
  if (out_c_gb != NULL) *out_c_gb = 0.0;
  return FALSE;
}

static void* install_reader_posix(void* arg) {
  pi_install_t* inst = (pi_install_t*)arg;
  FILE* fp = popen(inst->cmd, "r");
  char chunk[2048];
  int st = -1;
  if (fp != NULL) {
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
      pthread_mutex_lock(&inst->mu);
      install_append_clean(&inst->buf, chunk, n);
      pthread_mutex_unlock(&inst->mu);
    }
    st = pclose(fp);
  }
  pthread_mutex_lock(&inst->mu);
  inst->exit_code = (st == 0) ? 0 : 1;
  inst->done = TRUE;
  pthread_mutex_unlock(&inst->mu);
  return NULL;
}

pi_install_t* pi_install_node_start(char** err_msg) {
  pi_install_t* inst;
  char* custom = env_get("PIGUI_NODE_INSTALL_CMD");
  if (custom == NULL || custom[0] == '\0') {
#ifdef __APPLE__
    if (system("command -v brew >/dev/null 2>&1") == 0) {
      custom = xstrdup("brew install node");
    } else {
      (void)system("open https://nodejs.org/ >/dev/null 2>&1 &");
      if (err_msg != NULL) {
        *err_msg = xstrdup(TR("Homebrew not found. Opened https://nodejs.org/ — install Node.js LTS, then restart piGui."));
      }
      return NULL;
    }
#else
    if (err_msg != NULL) {
      *err_msg = xstrdup(TR("Node.js / npm not found. Install Node.js (https://nodejs.org) first, then try again."));
    }
    return NULL;
#endif
  }
  inst = TKMEM_ZALLOC(pi_install_t);
  if (inst == NULL) {
    TKMEM_FREE(custom);
    return NULL;
  }
  pthread_mutex_init(&inst->mu, NULL);
  sb_init(&inst->buf);
  inst->cmd = xstrdupf("%s 2>&1", custom);
  TKMEM_FREE(custom);
  if (pthread_create(&inst->th, NULL, install_reader_posix, inst) == 0) {
    inst->th_started = TRUE;
  } else {
    inst->done = TRUE;
    inst->exit_code = 1;
  }
  return inst;
}

pi_install_t* pi_install_start(char** err_msg) {
  pi_install_t* inst;
  char* custom = env_get("PIGUI_PI_INSTALL_CMD");
  char* npm_bin = NULL;
  if (custom == NULL || custom[0] == '\0') {
    npm_bin = find_posix_bin("npm");
    if (npm_bin == NULL) {
      if (err_msg != NULL) {
        *err_msg = xstrdup(TR("Node.js / npm not found. Install Node.js (https://nodejs.org) first, then try again."));
      }
      TKMEM_FREE(custom);
      return NULL;
    }
  }
  inst = TKMEM_ZALLOC(pi_install_t);
  if (inst == NULL) {
    TKMEM_FREE(custom);
    TKMEM_FREE(npm_bin);
    return NULL;
  }
  pthread_mutex_init(&inst->mu, NULL);
  sb_init(&inst->buf);
  if (custom != NULL && custom[0] != '\0') {
    inst->cmd = xstrdupf("%s 2>&1", custom);
  } else {
    char* npm_dir = path_parent(npm_bin);
    inst->cmd = xstrdupf("PATH=\"%s:$PATH\" \"%s\" install -g @earendil-works/pi-coding-agent 2>&1",
                         npm_dir == NULL ? "" : npm_dir, npm_bin);
    TKMEM_FREE(npm_dir);
  }
  TKMEM_FREE(custom);
  TKMEM_FREE(npm_bin);
  if (pthread_create(&inst->th, NULL, install_reader_posix, inst) == 0) {
    inst->th_started = TRUE;
  } else {
    inst->done = TRUE;
    inst->exit_code = 1;
  }
  return inst;
}

pi_install_t* pi_install_script_start(char** err_msg) {
  pi_install_t* inst = TKMEM_ZALLOC(pi_install_t);
  (void)err_msg;
  if (inst == NULL) return NULL;
  pthread_mutex_init(&inst->mu, NULL);
  sb_init(&inst->buf);
  inst->cmd = xstrdup("curl -fsSL https://pi.dev/install.sh | sh 2>&1");
  if (pthread_create(&inst->th, NULL, install_reader_posix, inst) == 0) {
    inst->th_started = TRUE;
  } else {
    inst->done = TRUE;
    inst->exit_code = 1;
  }
  return inst;
}

bool_t pi_open_config_console(const char* cwd, char** err_msg) {
  (void)cwd;
#ifdef __APPLE__
  if (system("osascript -e 'tell application \"Terminal\" to do script \"pi\"' -e 'tell application \"Terminal\" to activate' >/dev/null 2>&1 &") == 0) {
    return TRUE;
  }
#else
  if (system("(x-terminal-emulator -e pi || gnome-terminal -- pi || konsole -e pi || xterm -e pi) >/dev/null 2>&1 &") == 0) {
    return TRUE;
  }
#endif
  if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to open the pi configuration console."));
  return FALSE;
}

bool_t pi_install_poll(pi_install_t* inst, sb_t* out_text, bool_t* out_done, int32_t* out_code) {
  bool_t got = FALSE;
  if (inst == NULL) return FALSE;
  pthread_mutex_lock(&inst->mu);
  if (inst->buf.len > 0) {
    if (out_text != NULL) sb_append_n(out_text, sb_str(&inst->buf), inst->buf.len);
    sb_clear(&inst->buf);
    got = TRUE;
  }
  if (out_done != NULL) *out_done = inst->done;
  if (out_code != NULL) *out_code = inst->exit_code;
  if (inst->done) got = TRUE;
  pthread_mutex_unlock(&inst->mu);
  return got;
}

void pi_install_close(pi_install_t* inst) {
  if (inst == NULL) return;
  if (inst->th_started) pthread_join(inst->th, NULL);
  sb_free(&inst->buf);
  TKMEM_FREE(inst->cmd);
  pthread_mutex_destroy(&inst->mu);
  TKMEM_FREE(inst);
}
#endif
