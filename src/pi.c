/**
 * \file pi.c
 * \brief pi RPC 子进程管理（进程/线程/环境等平台实现已迁入 awtk：tk_process / tk_thread / platform_*）。
 */
#include "pi.h"
#include "i18n.h"
#include "util.h"
#include "tkc/log.h"
#include "tkc/process.h"
#include "tkc/thread.h"
#include "tkc/mutex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
  tk_process_t* proc;
  tk_thread_t* thread;
  tk_mutex_t* cs_queue;
  line_node_t* q_head;
  line_node_t* q_tail;
  int32_t q_count;
  volatile int32_t alive;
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

static bool_t pi_alive_get(pi_t* pi) {
  return pi->alive != 0 ? TRUE : FALSE;
}

static void pi_alive_set(pi_t* pi, bool_t v) {
  pi->alive = v ? 1 : 0;
}

/* ==================== 查找可执行文件 / 拼启动参数 ==================== */

static bool_t file_exists_utf8(const char* path) {
  return path_exists(path);
}

static char* find_in_path(const char* name) {
  return platform_find_in_path(name);
}

/* 自定义 Node.js 安装目录（Windows 自动换盘安装时记在状态目录 node_dir.txt） */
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

static char* find_node_bin(void) {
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

static void free_argv(char** argv) {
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
static char** build_argv(const char* extra_args, bool_t want_rpc, char** describe) {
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
    node = find_node_bin();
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

static int32_t to_exit_code(tk_process_t* proc);

/* ==================== pi 对象与行队列 ==================== */

static void queue_push(pi_t* pi, char* text) {
  line_node_t* node;
  node = TKMEM_ZALLOC(line_node_t);
  if (node == NULL) {
    TKMEM_FREE(text);
    return;
  }
  node->text = text;
  tk_mutex_lock(pi->cs_queue);
  if (pi->q_count >= MAX_QUEUED) {
    tk_mutex_unlock(pi->cs_queue);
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
  tk_mutex_unlock(pi->cs_queue);
}

static char* queue_pop(pi_t* pi) {
  char* text = NULL;
  line_node_t* node;
  tk_mutex_lock(pi->cs_queue);
  node = pi->q_head;
  if (node != NULL) {
    pi->q_head = node->next;
    if (pi->q_head == NULL) pi->q_tail = NULL;
    pi->q_count--;
    text = node->text;
  }
  tk_mutex_unlock(pi->cs_queue);
  if (node != NULL) TKMEM_FREE(node);
  return text;
}

/* 从 pi 的 stdout 读一块：>0 字节数，0 管道已关（EOF），<0 读错。 */
static int32_t pi_read_stdout(pi_t* pi, char* buf, int32_t cap) {
  if (pi->proc == NULL) return 0;
  return tk_process_read(pi->proc, buf, cap);
}

/* 把 stdout 切成一行一行塞进队列。 */
static void reader_loop(pi_t* pi) {
  char* acc = NULL;
  size_t acc_len = 0;
  size_t acc_cap = 0;
  char chunk[READ_CHUNK];
  int32_t got = 0;
  bool_t toolong = FALSE;

  while ((got = pi_read_stdout(pi, chunk, (int32_t)sizeof(chunk))) > 0) {
    size_t i = 0;
    size_t start = 0;
    if (toolong) {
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

  log_warn("piGui: 读取线程结束 got=%ld alive_ticks=%ld\n", (long)got,
           (long)(time_now_ms() - (pi->started_ms == 0 ? 0 : pi->started_ms)));
  pi_alive_set(pi, FALSE);
}

static void* reader_thread(void* param) {
  reader_loop((pi_t*)param);
  return NULL;
}

pi_t* pi_create(void) {
  pi_t* pi = TKMEM_ZALLOC(pi_t);
  if (pi == NULL) return NULL;
  pi->cs_queue = tk_mutex_create();
  if (pi->cs_queue == NULL) {
    TKMEM_FREE(pi);
    return NULL;
  }
  pi->proc = NULL;
  pi->thread = NULL;
  pi->alive = 0;
  return pi;
}

bool_t pi_start(pi_t* pi, const char* cwd, const char* extra_args, pi_record_cb_t cb, void* cb_ctx,
                char** err_msg) {
  char** argv = NULL;
  char** env = NULL;
  char* describe = NULL;
  char* node = NULL;
  char* node_dir = NULL;
  char* log_path = NULL;

  /* 项目目录已经不在了（被删掉、临时目录被清、挂载盘拔了）：在启动子进程之前拦掉。 */
  if (pi != NULL && cwd != NULL && !path_is_dir(cwd)) {
    log_warn("piGui: 项目目录不存在，不启动 pi：%s\n", cwd);
    app_logf("步骤：项目目录不存在，不启动 pi：%s", cwd);
    if (err_msg != NULL)
      *err_msg = xstrdupf(TR("Project folder does not exist (it may have been deleted):\n%s"), cwd);
    return FALSE;
  }
  if (pi == NULL || cwd == NULL) return FALSE;
  pi_stop(pi);

  pi->started_ms = time_now_ms();
  argv = build_argv(extra_args, TRUE, &describe);
  if (argv == NULL) {
    if (err_msg != NULL)
      *err_msg = xstrdup(TR("pi not found. Install Pi (https://pi.dev), or set PIGUI_PI_CMD to the command to start."));
    return FALSE;
  }

  log_info("piGui: 启动 pi：%s\n", describe == NULL ? "?" : describe);
  {
    char* dir = app_state_dir();
    path_ensure_dir(dir);
    log_path = path_join(dir, "pi-stderr.log");
    TKMEM_FREE(dir);
  }
  node = find_node_bin();
  node_dir = node != NULL ? path_parent(node) : NULL;
  env = platform_create_child_env(node_dir);

  pi->proc = tk_process_create();
  if (pi->proc == NULL ||
      tk_process_start(pi->proc, cwd, argv, env, log_path, err_msg) != RET_OK) {
    if (pi->proc != NULL) {
      tk_process_destroy(pi->proc);
      pi->proc = NULL;
    }
    platform_free_env(env);
    TKMEM_FREE(node_dir);
    TKMEM_FREE(node);
    TKMEM_FREE(log_path);
    TKMEM_FREE(describe);
    free_argv(argv);
    return FALSE;
  }
  platform_free_env(env);
  TKMEM_FREE(node_dir);
  TKMEM_FREE(node);
  TKMEM_FREE(log_path);

  /* 启动后立即退出的（比如 exec 失败退出码 127）：当启动失败报出来 */
  if (!tk_process_is_alive(pi->proc)) {
    int32_t code = to_exit_code(pi->proc);
    log_warn("piGui: pi 一上手就退了（码=%d）\n", (int)code);
    if (err_msg != NULL) {
      *err_msg = xstrdupf("pi 启动后立即退出（码 %d）：\n%s", (int)code,
                          describe == NULL ? "?" : describe);
    }
    tk_process_destroy(pi->proc);
    pi->proc = NULL;
    TKMEM_FREE(describe);
    free_argv(argv);
    return FALSE;
  }

  pi->cb = cb;
  pi->cb_ctx = cb_ctx;
  TKMEM_FREE(pi->cwd);
  pi->cwd = xstrdup(cwd);
  pi_alive_set(pi, TRUE);
  pi->exit_reported = FALSE;
  pi->exit_code = 0;
  pi->record_count = 0;
  TKMEM_FREE(pi->last_error);
  pi->last_error = describe;
  describe = NULL;

  pi->thread = tk_thread_create(reader_thread, pi);
  if (pi->thread == NULL || tk_thread_start(pi->thread) != RET_OK) {
    log_warn("piGui: reader 线程没建起来：当启动失败处理\n");
    if (err_msg != NULL) *err_msg = xstrdup("Can't start the reader thread.");
    if (pi->thread != NULL) {
      tk_thread_destroy(pi->thread);
      pi->thread = NULL;
    }
    tk_process_terminate(pi->proc);
    tk_process_destroy(pi->proc);
    pi->proc = NULL;
    pi_alive_set(pi, FALSE);
    free_argv(argv);
    return FALSE;
  }
  free_argv(argv);
  return TRUE;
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
  if (pi->proc != NULL) {
    size_t total = len + 1;
    char* buf = (char*)TKMEM_ALLOC(len + 1);
    if (buf != NULL) {
      memcpy(buf, text, len);
      buf[len] = '\n';
      ok = tk_process_write(pi->proc, buf, (int32_t)total);
      TKMEM_FREE(buf);
    }
  }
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
  return pi_send_impl(pi, cmd, NULL, NULL);
}

static int32_t to_exit_code(tk_process_t* proc) {
  int32_t code = -1;
  if (proc != NULL) {
    if (tk_process_get_exit_code(proc, &code)) return code;
  }
  return code;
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
    tk_mutex_lock(pi->cs_queue);
    empty = (pi->q_head == NULL);
    tk_mutex_unlock(pi->cs_queue);
    if (empty) {
      cJSON* rec;
      pi->exit_reported = TRUE;
      if (pi->proc != NULL) {
        int32_t code = to_exit_code(pi->proc);
        if (code >= 0) {
          pi->exit_code = code;
          log_warn("piGui: pi 退出码=%d\n", (int)code);
        }
      }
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
  if (pi->proc != NULL) {
    tk_process_close_stdin(pi->proc);
    if (!tk_process_wait_exit(pi->proc, 3000)) {
      tk_process_terminate(pi->proc);
    }
  }
  if (pi->thread != NULL) {
    tk_thread_join(pi->thread);
    tk_thread_destroy(pi->thread);
    pi->thread = NULL;
  }
  if (pi->proc != NULL) {
    int32_t code = 0;
    if (tk_process_get_exit_code(pi->proc, &code)) pi->exit_code = code;
    tk_process_destroy(pi->proc);
    pi->proc = NULL;
  }
  pi_alive_set(pi, FALSE);
}

void pi_destroy(pi_t* pi) {
  if (pi == NULL) return;
  pi_stop(pi);
  {
    char* line;
    while ((line = queue_pop(pi)) != NULL) TKMEM_FREE(line);
  }
  if (pi->cs_queue != NULL) tk_mutex_destroy(pi->cs_queue);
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

/* 当系统盘（Windows C 盘）剩余空间 < 4 GB 时，自动在固定本地磁盘里挑剩余空间最大的盘 */
static bool_t pick_alt_node_dir(char* out, size_t cap, double* out_c_gb) {
  const uint64_t kMinC = (uint64_t)4096 * 1024 * 1024;
  const uint64_t kMinAlt = (uint64_t)512 * 1024 * 1024;
  uint64_t c_free = platform_get_free_space("C:\\");
  char letters[32];
  int32_t n = 0;
  int32_t i;
  char best = 0;
  uint64_t best_free = 0;
  if (out_c_gb != NULL) *out_c_gb = (double)c_free / (1024.0 * 1024.0 * 1024.0);
  if (c_free >= kMinC) return FALSE;
  n = platform_get_fixed_drives(letters, sizeof(letters));
  for (i = 0; i < n; i++) {
    char root[4];
    uint64_t fb;
    if (letters[i] >= 'A' && letters[i] <= 'C') continue;
    root[0] = letters[i];
    root[1] = ':';
    root[2] = '\\';
    root[3] = '\0';
    fb = platform_get_free_space(root);
    if (fb >= kMinAlt && fb > best_free) {
      best_free = fb;
      best = letters[i];
    }
  }
  if (best != 0) {
    tk_snprintf(out, cap, "%c:\\nodejs", best);
    return TRUE;
  }
  return FALSE;
}

bool_t pi_node_install_plan(char* out_dir, size_t cap, bool_t* out_c_low, double* out_c_gb) {
  char* custom = platform_get_env("PIGUI_NODE_INSTALL_CMD");
  char* pf = NULL;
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
  pf = platform_get_program_files_dir();
  if (pf == NULL) return FALSE; /* 非 Windows：没有这套换盘安装计划 */
  if (pick_alt_node_dir(alt_dir, sizeof(alt_dir), &c_gb)) {
    if (out_dir != NULL && cap > 0) tk_snprintf(out_dir, cap, "%s", alt_dir);
    if (out_c_low != NULL) *out_c_low = TRUE;
    if (out_c_gb != NULL) *out_c_gb = c_gb;
    TKMEM_FREE(pf);
    return TRUE;
  }
  if (out_dir != NULL && cap > 0) tk_snprintf(out_dir, cap, "%s\\nodejs", pf);
  if (out_c_low != NULL) *out_c_low = FALSE;
  if (out_c_gb != NULL) *out_c_gb = c_gb;
  TKMEM_FREE(pf);
  return TRUE;
}

bool_t pi_has_node(void) {
  if (platform_env_get_bool("PIGUI_SIMULATE_NO_NODE")) return FALSE;
  {
    char* n = find_node_bin();
    char* m = find_in_path("npm");
    bool_t ok = (n != NULL && m != NULL);
    TKMEM_FREE(n);
    TKMEM_FREE(m);
    return ok;
  }
}

bool_t pi_is_installed(void) {
  if (platform_env_get_bool("PIGUI_SIMULATE_NO_PI")) return FALSE;
  {
    char* desc = NULL;
    char** argv = build_argv(NULL, TRUE, &desc);
    bool_t ok = (argv != NULL);
    free_argv(argv);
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

struct _pi_install_t {
  sb_t buf;
  bool_t done;
  int32_t exit_code;
  tk_mutex_t* mu;
  tk_thread_t* th;
  tk_process_t* proc;
};

static void* install_reader_thread(void* arg) {
  pi_install_t* inst = (pi_install_t*)arg;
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

static pi_install_t* install_wrap_process(tk_process_t* proc, char** err_msg) {
  pi_install_t* inst;
  if (proc == NULL) {
    if (err_msg != NULL && *err_msg == NULL) *err_msg = xstrdup(TR("Failed to start the installer process."));
    return NULL;
  }
  inst = TKMEM_ZALLOC(pi_install_t);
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
static pi_install_t* install_spawn_shell(const char* cmdline, const char* path_prefix,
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
static pi_install_t* install_spawn_argv(char* const* argv, const char* path_prefix,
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

static char* find_winget(void) {
  return find_in_path("winget");
}

static char* find_powershell_exe(void) {
  char* p = find_in_path("pwsh");
  if (p != NULL) return p;
  return find_in_path("powershell");
}

pi_install_t* pi_install_node_start(char** err_msg) {
  char* custom = platform_get_env("PIGUI_NODE_INSTALL_CMD");
  char* pf = NULL;
  char* winget = NULL;
  char* cmdline = NULL;
  pi_install_t* inst = NULL;
  if (custom != NULL && custom[0] != '\0') {
    inst = install_spawn_shell(custom, NULL, err_msg);
    TKMEM_FREE(custom);
    return inst;
  }
  TKMEM_FREE(custom);
  pf = platform_get_program_files_dir();
  if (pf != NULL) {
    /* Windows：优先 winget */
    TKMEM_FREE(pf);
    winget = find_winget();
    if (winget == NULL) {
      platform_open_url("https://nodejs.org/");
      if (err_msg != NULL) {
        *err_msg = xstrdup(TR("winget not found. Opened https://nodejs.org/ in your browser — install Node.js LTS, then restart piGui."));
      }
      return NULL;
    }
    {
      char alt_dir[128];
      double c_gb = 0.0;
      if (pick_alt_node_dir(alt_dir, sizeof(alt_dir), &c_gb)) {
        save_custom_node_dir(alt_dir);
        app_logf("步骤：C 盘剩余空间 %.1f GB (< 4 GB)，自动将 Node.js 安装到 %s", c_gb, alt_dir);
        cmdline = xstrdupf("\"%s\" install -e --id OpenJS.NodeJS.LTS --location \"%s\" --accept-source-agreements --accept-package-agreements",
                           winget, alt_dir);
      } else {
        app_logf("步骤：C 盘剩余空间 %.1f GB，将 Node.js 安装到默认目录", c_gb);
        cmdline = xstrdupf("\"%s\" install -e --id OpenJS.NodeJS.LTS --accept-source-agreements --accept-package-agreements",
                           winget);
      }
    }
    TKMEM_FREE(winget);
    inst = install_spawn_shell(cmdline, NULL, err_msg);
    TKMEM_FREE(cmdline);
    return inst;
  }
#if defined(__APPLE__)
  {
    char* brew = find_in_path("brew");
    if (brew != NULL) {
      char* c = xstrdupf("\"%s\" install node", brew);
      TKMEM_FREE(brew);
      inst = install_spawn_shell(c, NULL, err_msg);
      TKMEM_FREE(c);
      return inst;
    }
    platform_open_url("https://nodejs.org/");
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

pi_install_t* pi_install_start(char** err_msg) {
  char* custom = platform_get_env("PIGUI_PI_INSTALL_CMD");
  char* npm = NULL;
  pi_install_t* inst = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (custom != NULL && custom[0] != '\0') {
    inst = install_spawn_shell(custom, NULL, err_msg);
    TKMEM_FREE(custom);
    return inst;
  }
  TKMEM_FREE(custom);
  npm = find_in_path("npm");
  if (npm == NULL) {
    if (err_msg != NULL) {
      *err_msg = xstrdup(TR("Node.js / npm not found. Install Node.js (https://nodejs.org) first, then try again."));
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

pi_install_t* pi_install_script_start(char** err_msg) {
  pi_install_t* inst = NULL;
#if defined(_WIN32)
  {
    char* ps = find_powershell_exe();
    char* cmdline;
    if (ps == NULL) ps = xstrdup("powershell");
    cmdline = xstrdupf("\"%s\" -NoProfile -ExecutionPolicy Bypass -Command \"irm https://pi.dev/install.ps1 | iex\"",
                       ps);
    TKMEM_FREE(ps);
    inst = install_spawn_shell(cmdline, NULL, err_msg);
    TKMEM_FREE(cmdline);
    return inst;
  }
#else
  inst = install_spawn_shell("curl -fsSL https://pi.dev/install.sh | sh", NULL, err_msg);
  return inst;
#endif
}

bool_t pi_open_config_console(const char* cwd, char** err_msg) {
  char* describe = NULL;
  char** argv = NULL;
  char** env = NULL;
  char* node = NULL;
  char* node_dir = NULL;
  bool_t ok = FALSE;
  if (err_msg != NULL) *err_msg = NULL;
  argv = build_argv(NULL, FALSE, &describe);
  if (argv == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to open the pi configuration console."));
    return FALSE;
  }
  node = find_node_bin();
  node_dir = node != NULL ? path_parent(node) : NULL;
  env = platform_create_child_env(node_dir);
  ok = platform_open_terminal(cwd, argv, env);
  platform_free_env(env);
  TKMEM_FREE(node_dir);
  TKMEM_FREE(node);
  free_argv(argv);
  TKMEM_FREE(describe);
  if (!ok) {
    log_warn("piGui: 打开 pi 配置控制台失败\n");
    if (err_msg != NULL) *err_msg = xstrdup(TR("Failed to open the pi configuration console."));
  }
  return ok;
}

bool_t pi_install_poll(pi_install_t* inst, sb_t* out_text, bool_t* out_done, int32_t* out_code) {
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

void pi_install_close(pi_install_t* inst) {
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
