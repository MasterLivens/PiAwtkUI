/**
 * \file pi_launch.c
 * \brief 查找 pi / Node.js 可执行文件并拼装启动参数。
 */
#include "pi_launch.h"
#include "app_log.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

/* ==================== 查找可执行文件 / 拼启动参数 ==================== */

static bool_t file_exists_utf8(const char* path) {
  return path_exists(path);
}

static char* find_in_path(const char* name) {
  return platform_find_in_path(name);
}

/* 自定义 Node.js 安装目录（Windows 自动换盘安装时记在状态目录 node_dir.txt） */
void pi_save_custom_node_dir(const char* dir) {
  char* base = app_state_dir();
  char* f = NULL;
  if (base == NULL || dir == NULL || dir[0] == '\0') {
    TKMEM_FREE(base);
    return;
  }
  path_ensure_dir(base);
  f = path_join(base, "node_dir.txt");
  if (f != NULL) {
    char buf[1024];
    int32_t n = tk_snprintf(buf, sizeof(buf), "%s\n", dir);
    if (n > 0) write_file_all(f, buf, (size_t)n);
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
    char* text = read_file_all(f, NULL);
    if (text != NULL) {
      size_t n = 0;
      while (text[n] != '\0' && text[n] != '\n' && text[n] != '\r' && text[n] != ' ' &&
             n + 1 < cap) {
        out[n] = text[n];
        n++;
      }
      out[n] = '\0';
      ok = n > 0 ? TRUE : FALSE;
      TKMEM_FREE(text);
    }
    TKMEM_FREE(f);
  }
  TKMEM_FREE(base);
  return ok;
}

char* pi_find_node_bin(void) {
  char* p = find_in_path("node");
  if (p != NULL) return p;
  {
    char saved[512];
    if (load_custom_node_dir(saved, sizeof(saved))) {
      char* cand = path_join(saved, "node");
      if (cand != NULL) {
        p = find_in_path(cand);
        TKMEM_FREE(cand);
        if (p != NULL) return p;
      }
    }
  }
  return NULL;
}

char* pi_find_npm_bin(void) {
  char* p = find_in_path("npm");
  if (p != NULL) return p;
  {
    char saved[512];
    if (load_custom_node_dir(saved, sizeof(saved))) {
      char* cand = path_join(saved, "npm");
      if (cand != NULL) {
        p = find_in_path(cand);
        TKMEM_FREE(cand);
        if (p != NULL) return p;
      }
    }
  }
  /* 和 node 放在同一个安装目录：node 通过兜底目录找到时，npm 直接取它的同级文件 */
  {
    char* node = pi_find_node_bin();
    if (node != NULL) {
      char* dir = path_parent(node);
      TKMEM_FREE(node);
      if (dir != NULL) {
        char* cand = path_join(dir, "npm");
        if (cand != NULL) {
          p = find_in_path(cand);
          TKMEM_FREE(cand);
        }
        TKMEM_FREE(dir);
        if (p != NULL) return p;
      }
    }
  }
  return NULL;
}

/* 把一行命令拆成 argv（PIGUI_PI_CMD / --session "带空格的路径" 都靠它）。
 * 双引号、单引号都认；不转义反斜杠。 */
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
      {
        char* tok = token.p;
        token.p = NULL;
        out[n++] = (tok == NULL) ? xstrdup("") : tok;
      }
    }
    (void)start;
  }
  if (out != NULL && n > 0) out[n] = NULL;
  if (out_n != NULL) *out_n = n;
  return out;
}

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
  TKMEM_FREE(more);
  return argv;
}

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
  return (char*)sb_str(&s);
}

void pi_free_argv(char** argv) {
  int32_t i;
  if (argv == NULL) return;
  for (i = 0; argv[i] != NULL; i++) TKMEM_FREE(argv[i]);
  TKMEM_FREE(argv);
}

/* 找 pi 开 pi：
 *   1) PIGUI_PI_CMD（整条命令，拆成 argv）
 *   2) ~/.pi/agent/bin/pi-launcher.js + PATH 里的 node（只有一个子进程，管道干净）
 *   3) PATH 里的 pi（Windows 优先 pi.exe / pi.cmd，POSIX 用 pi）
 */
char** pi_build_argv(const char* extra_args, bool_t want_rpc, char** describe) {
  char* profile = platform_get_home_dir();
  char* launcher = NULL;
  char* node = NULL;
  char** argv = NULL;
  int32_t n = 0;

  *describe = NULL;

  {
    char* custom = platform_get_env("PIGUI_PI_CMD");
    if (custom != NULL && custom[0] != '\0') {
      argv = split_cmdline(custom, &n);
      TKMEM_FREE(custom);
      if (argv != NULL && n > 0) {
        argv = argv_append_args(argv, &n, extra_args);
        *describe = argv_describe(argv);
        TKMEM_FREE(profile);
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
    }
  }

  if (launcher != NULL) {
    node = pi_find_node_bin();
    if (node != NULL) {
      argv = (char**)TKMEM_ALLOC(sizeof(char*) * 8);
      if (argv != NULL) {
        argv[n++] = node;
        argv[n++] = launcher;
        if (want_rpc) {
          argv[n++] = xstrdup("--mode");
          argv[n++] = xstrdup("rpc");
        }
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
    argv = (char**)TKMEM_ALLOC(sizeof(char*) * 8);
    if (argv != NULL) {
      argv[n++] = pi_cmd;
      if (want_rpc) {
        argv[n++] = xstrdup("--mode");
        argv[n++] = xstrdup("rpc");
      }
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


