/**
 * \file pi.c
 * \brief pi RPC 子进程管理（进程/线程/环境等平台实现已迁入 awtk：tk_process / tk_thread / platform_*）。
 */
#include "pi.h"
#include "i18n.h"
#include "util.h"
#include "tkc/log.h"
#include "pi_launch.h"
#include "remote.h"
#include "app_log.h"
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
  remote_conn_t* rconn;
  bool_t remote;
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
  if (pi->remote) {
    if (pi->rconn == NULL) return 0;
    return remote_conn_read(pi->rconn, buf, cap);
  }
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

/* 给子进程环境设一个键值（大小写不敏感替换旧值，Windows 环境变量名不区分大小写）。
 * 工具输出经 pi 的 stdout 按 UTF-8 读取；Windows 上 Python/tqdm 重定向输出默认按
 * GBK(cp936) 写，进度条的 '█' 等字符会变成非法 UTF-8，被 pi 替换成 U+FFFD 存进会话。
 * 启动 pi 时强制 PYTHONIOENCODING=utf-8 / PYTHONUTF8=1，所有派生的 Python 工具都继承。 */
static char** pi_env_set(char** env, const char* key, const char* value) {
  size_t klen = strlen(key);
  int32_t n = 0;
  int32_t i = 0;
  char* item = NULL;
  char** ne = NULL;
  if (env != NULL) {
    while (env[n] != NULL) n++;
    for (i = 0; i < n;) {
      const char* e = env[i];
      bool_t match = TRUE;
      size_t j;
      for (j = 0; j < klen; j++) {
        char a = e[j];
        char b = key[j];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) {
          match = FALSE;
          break;
        }
      }
      if (match && e[klen] == '=') {
        TKMEM_FREE(env[i]);
        memmove(&env[i], &env[i + 1], sizeof(char*) * (size_t)(n - i));
        n--;
      } else {
        i++;
      }
    }
  }
  item = xstrdupf("%s=%s", key, value);
  if (item == NULL) return env;
  ne = (char**)TKMEM_REALLOC(env, sizeof(char*) * (size_t)(n + 2));
  if (ne == NULL) {
    TKMEM_FREE(item);
    return env;
  }
  ne[n] = item;
  ne[n + 1] = NULL;
  return ne;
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
  argv = pi_build_argv(extra_args, TRUE, &describe);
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
  node = pi_find_node_bin();
  node_dir = node != NULL ? path_parent(node) : NULL;
  env = platform_create_child_env(node_dir);
  env = pi_env_set(env, "PYTHONIOENCODING", "utf-8");
  env = pi_env_set(env, "PYTHONUTF8", "1");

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
    pi_free_argv(argv);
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
    pi_free_argv(argv);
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
    pi_free_argv(argv);
    return FALSE;
  }
  pi_free_argv(argv);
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
  if (pi->remote) {
    if (pi->rconn != NULL) ok = remote_conn_write_line(pi->rconn, text, (int32_t)len);
  } else if (pi->proc != NULL) {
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
        cJSON* tv = cJSON_GetObjectItemCaseSensitive(rec, "type");
        if (cJSON_IsString(tv) && tk_str_eq(tv->valuestring, "__process_exit")) {
          pi->exit_reported = TRUE;
        }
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

bool_t pi_start_hub(pi_t* pi, const remote_host_t* host, const char* cwd, const char* session_path,
                    pi_record_cb_t cb, void* cb_ctx, char** err_msg) {
  if (err_msg != NULL) *err_msg = NULL;
  if (pi == NULL || host == NULL || cwd == NULL) return FALSE;
  pi_stop(pi);
  pi->started_ms = time_now_ms();
  pi->rconn = remote_connect_open(host, cwd, session_path, err_msg);
  if (pi->rconn == NULL) return FALSE;
  pi->remote = TRUE;
  pi->proc = NULL;
  pi->req_seq = 0;
  pi->record_count = 0;
  TKMEM_FREE(pi->cwd);
  pi->cwd = xstrdup(cwd);
  TKMEM_FREE(pi->last_error);
  pi->last_error = xstrdupf("hub %s:%d", host->host == NULL ? "?" : host->host, (int)host->port);
  pi->cb = cb;
  pi->cb_ctx = cb_ctx;
  pi_alive_set(pi, TRUE);
  pi->exit_reported = FALSE;
  pi->exit_code = 0;
  pi->thread = tk_thread_create(reader_thread, pi);
  if (pi->thread == NULL || tk_thread_start(pi->thread) != RET_OK) {
    if (err_msg != NULL) *err_msg = xstrdup("Can't start the reader thread.");
    if (pi->thread != NULL) tk_thread_destroy(pi->thread);
    pi->thread = NULL;
    remote_conn_close(pi->rconn);
    pi->rconn = NULL;
    pi->remote = FALSE;
    pi_alive_set(pi, FALSE);
    return FALSE;
  }
  return TRUE;
}

bool_t pi_start_remote(pi_t* pi, const char* host_id, const char* cwd, const char* session_path,
                       pi_record_cb_t cb, void* cb_ctx, char** err_msg) {
  const remote_host_t* h = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  if (pi == NULL || cwd == NULL) return FALSE;
  h = remote_host_find(host_id);
  if (h == NULL) {
    if (err_msg != NULL) *err_msg = xstrdupf("未配置远程主机：%s", host_id == NULL ? "?" : host_id);
    return FALSE;
  }
  return pi_start_hub(pi, h, cwd, session_path, cb, cb_ctx, err_msg);
}

void pi_stop(pi_t* pi) {
  if (pi == NULL) return;
  if (pi->remote) {
    if (pi->rconn != NULL) remote_conn_shutdown(pi->rconn);
  }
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
  if (pi->remote) {
    if (pi->rconn != NULL) {
      remote_conn_close(pi->rconn);
      pi->rconn = NULL;
    }
  }
  if (pi->proc != NULL) {
    int32_t code = 0;
    if (tk_process_get_exit_code(pi->proc, &code)) pi->exit_code = code;
    tk_process_destroy(pi->proc);
    pi->proc = NULL;
  }
  pi->remote = FALSE;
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

bool_t pi_is_hub(pi_t* pi) {
  return (pi != NULL && pi->remote) ? TRUE : FALSE;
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
