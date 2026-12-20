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
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define READ_CHUNK 16384
#define MAX_QUEUED 50000
#define MAX_LINE_LEN (16 * 1024 * 1024) /* 单行上限：超了丢弃，避免畸形输出无限 realloc */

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
  HANDLE h_job; /* JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE：连同孙子进程一起清理 */
  PROCESS_INFORMATION proc_info;
#endif
  CRITICAL_SECTION cs_write;
  CRITICAL_SECTION cs_queue;
  line_node_t* q_head;
  line_node_t* q_tail;
  int32_t q_count;
  volatile bool_t alive;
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
#define utf8_to_utf16(s) ((wchar_t*)win_utf8_to_utf16(s))

static char* find_in_path(const char* name) {
  return win_find_in_path(name);
}

static bool_t file_exists_utf8(const char* path) {
  return win_file_exists(path);
}

/* 按 CommandLineToArgvW 规则给一个参数加引号：含空格/引号/尾反斜杠时才需要，
 * 反斜杠只在引号或结尾前加倍。返回 TKMEM_ALLOC 的串。 */
static char* win_quote_arg(const char* s) {
  size_t n, i, out_len = 0;
  bool_t need_quote = (s == NULL || *s == '\0');
  char* out;
  if (s == NULL) s = "";
  for (i = 0; s[i] != '\0'; i++) {
    if (s[i] == ' ' || s[i] == '\t' || s[i] == '"' || s[i] == '\n' || s[i] == '\r') need_quote = TRUE;
  }
  if (!need_quote) return xstrdup(s);
  n = strlen(s);
  out_len = n + 3; /* 两边引号 + 余量 */
  for (i = 0; i < n; i++) {
    if (s[i] == '\\') {
      size_t j = i;
      while (s[j] == '\\') j++;
      if (s[j] == '"' || s[j] == '\0') out_len += (j - i);
      i = j - 1;
    }
  }
  out = (char*)TKMEM_ALLOC(out_len + 1);
  if (out == NULL) return NULL;
  out_len = 0;
  out[out_len++] = '"';
  for (i = 0; s[i] != '\0'; i++) {
    if (s[i] == '\\') {
      size_t j = i, run = 0;
      while (s[j] == '\\') { j++; run++; }
      if (s[j] == '"') {
        memset(out + out_len, '\\', (size_t)run * 2);
        out_len += (size_t)run * 2;
        out[out_len++] = '\\';
        out[out_len++] = '"';
      } else if (s[j] == '\0') {
        memset(out + out_len, '\\', (size_t)run * 2);
        out_len += (size_t)run * 2;
      } else {
        memset(out + out_len, '\\', (size_t)run);
        out_len += (size_t)run;
      }
      i = j - 1;
    } else if (s[i] == '"') {
      out[out_len++] = '\\';
      out[out_len++] = '"';
    } else {
      out[out_len++] = s[i];
    }
  }
  out[out_len++] = '"';
  out[out_len] = '\0';
  return out;
}

/* 给 cmd.exe 的参数：% 先于引号解析，必须加倍；引号/换行在 cmd 语境下无法
 * 安全转义（且对 pi 的路径毫无意义），直接拒绝。返回 NULL 表示不可用。 */
static char* cmd_quote_arg(const char* s) {
  size_t n, i, out_len = 0;
  char* out;
  if (s == NULL) return xstrdup("\"\"");
  for (i = 0; s[i] != '\0'; i++) {
    if (s[i] == '"' || s[i] == '\n' || s[i] == '\r') return NULL;
    if (s[i] == '%') out_len++;
  }
  n = strlen(s);
  out = (char*)TKMEM_ALLOC(n + out_len + 3);
  if (out == NULL) return NULL;
  out[out_len++] = '"';
  for (i = 0; s[i] != '\0'; i++) {
    if (s[i] == '%') out[out_len++] = '%';
    out[out_len++] = s[i];
  }
  out[out_len++] = '"';
  out[out_len] = '\0';
  return out;
}

/* 解析 pi 启动方式：优先 node + pi-launcher.js（只有一个子进程，管道干净），
 * 其次 cmd.exe /c pi.cmd，最后交给用户配置的命令。
 * session_path 由本函数用 win_quote_arg / cmd_quote_arg 转义后拼成 --session，
 * 绝不直接把调用方给的路径插进命令行（路径里的空格/元字符以前会直接截断或注入）。 */
static char* build_command_line(const char* session_path, char** exe_path, char** describe) {
  char* profile = user_profile_dir();
  char* launcher = NULL;
  char* node = NULL;
  char* result = NULL;

  *exe_path = NULL;
  *describe = NULL;

  /* 1. 用户显式配置：PIGUI_PI_CMD（整条命令，参数会追加在后面）。
   *    这是用户自己的环境变量，属可信配置；追加的 --session 仍按规则转义。 */
  {
    char* custom = env_get("PIGUI_PI_CMD");
    if (custom != NULL && *custom != '\0') {
      *describe = xstrdup(custom);
      if (session_path != NULL) {
        char* q = win_quote_arg(session_path);
        if (q != NULL) {
          result = xstrdupf("%s --session %s", custom, q);
          TKMEM_FREE(q);
        }
      } else {
        result = xstrdup(custom);
      }
      TKMEM_FREE(custom);
      goto done;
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
    node = find_in_path("node");
    if (node == NULL) node = find_in_path("node.exe");
    if (node != NULL) {
      char* qn = win_quote_arg(node);
      char* ql = win_quote_arg(launcher);
      char* qs = session_path != NULL ? win_quote_arg(session_path) : NULL;
      if (qn != NULL && ql != NULL && (session_path == NULL || qs != NULL)) {
        *exe_path = node; node = NULL;
        *describe = xstrdupf("node %s", launcher);
        result = xstrdupf("%s %s --mode rpc%s%s", qn, ql,
                          session_path != NULL ? " --session " : "",
                          session_path != NULL ? qs : "");
      }
      TKMEM_FREE(qn);
      TKMEM_FREE(ql);
      TKMEM_FREE(qs);
      TKMEM_FREE(node);
      TKMEM_FREE(launcher);
      goto done;
    }
    /* 托管安装的启动脚本在，但机器上没有 node：这个原因要说清楚，不然界面里只看到“启动失败” */
    log_warn("piGui: 找到 %s，但 PATH 里找不到 node（装 Node.js，或把 node 所在目录加进 PATH）\n",
             launcher);
    app_logf("步骤：找 pi：有启动脚本 %s，但没找到 node", launcher);
    TKMEM_FREE(launcher);
    goto done;
  }

  /* 3. 通过 cmd.exe 调用 pi：用 /s /c ""..."" 包裹，外层引号被 cmd 剥掉一对、
   *    内层参数引号保留，带引号的路径才不会被截断。 */
  {
    char* pi_cmd = find_in_path("pi");
    char* sys = NULL;
    char* cmd_exe = NULL;
    if (pi_cmd == NULL) {
      log_warn("piGui: 没找到 pi：~\\.pi\\agent\\bin\\pi-launcher.js 不在，PATH 里也没有 pi。"
               "先装 pi（或设置 PIGUI_PI_CMD 指定启动命令）\n");
      app_logf("步骤：找 pi：PATH 里没有 pi，~\\.pi\\agent\\bin 里也没有启动脚本 —— 这台机器没装 pi");
      goto done;
    }
    sys = env_get("SystemRoot");
    cmd_exe = path_join(sys == NULL ? "C:\\Windows\\System32" : sys, "cmd.exe");
    if (!file_exists_utf8(cmd_exe)) {
      TKMEM_FREE(cmd_exe);
      cmd_exe = xstrdup("cmd.exe");
    }
    {
      char* qe = win_quote_arg(cmd_exe);
      char* qp = cmd_quote_arg(pi_cmd);
      char* qs = session_path != NULL ? cmd_quote_arg(session_path) : NULL;
      if (qe != NULL && qp != NULL && (session_path == NULL || qs != NULL)) {
        *exe_path = cmd_exe; cmd_exe = NULL;
        *describe = xstrdupf("cmd /c %s", pi_cmd);
        /* exe 名也写进命令行首位（CreateProcess 的 lpCommandLine 对 cmd 仍按
         * 完整命令行解析）；/s /c ""..."" 的外层一对引号由 cmd 剥除。 */
        result = xstrdupf("%s /s /c \"\"%s --mode rpc%s%s\"\"", qe, qp,
                          session_path != NULL ? " --session " : "",
                          session_path != NULL ? qs : "");
      }
      TKMEM_FREE(qe);
      TKMEM_FREE(qp);
      TKMEM_FREE(qs);
    }
    TKMEM_FREE(pi_cmd);
    TKMEM_FREE(sys);
    TKMEM_FREE(cmd_exe);
  }

done:
  TKMEM_FREE(profile);
  return result;
}
#endif /*_WIN32*/

pi_t* pi_create(void) {
  pi_t* pi = TKMEM_ZALLOC(pi_t);
  if (pi == NULL) return NULL;
  InitializeCriticalSection(&(pi->cs_write));
  InitializeCriticalSection(&(pi->cs_queue));
#ifdef _WIN32
  pi->h_proc = NULL;
  pi->h_stdin_write = NULL;
  pi->h_stdout_read = NULL;
  pi->h_thread = NULL;
  pi->h_job = NULL;
  memset(&(pi->proc_info), 0, sizeof(pi->proc_info));
  pi->proc_info.hProcess = NULL;
#endif
  pi->alive = FALSE;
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
  EnterCriticalSection(&(pi->cs_queue));
  if (pi->q_count >= MAX_QUEUED) {
    LeaveCriticalSection(&(pi->cs_queue));
    TKMEM_FREE(node);
    TKMEM_FREE(text);
    return;
  }
  if (pi->q_tail == NULL) {
    pi->q_head = pi->q_tail = node;
  } else {
    pi->q_tail->next = node;
    pi->q_tail = node;
  }
  pi->q_count++;
  LeaveCriticalSection(&(pi->cs_queue));
}

static char* queue_pop(pi_t* pi) {
  char* text = NULL;
  line_node_t* node;
  EnterCriticalSection(&(pi->cs_queue));
  node = pi->q_head;
  if (node != NULL) {
    pi->q_head = node->next;
    if (pi->q_head == NULL) pi->q_tail = NULL;
    pi->q_count--;
    text = node->text;
  }
  LeaveCriticalSection(&(pi->cs_queue));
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
      size_t want = (out_len + entry_len + 2) * 2;
      wchar_t* grown;
      if (out_len + entry_len + 2 > (size_t)-1 / 2) {
        FreeEnvironmentStringsW(raw);
        TKMEM_FREE(out);
        return NULL;
      }
      grown = (wchar_t*)TKMEM_REALLOC(out, sizeof(wchar_t) * want);
      if (grown == NULL) {
        FreeEnvironmentStringsW(raw);
        TKMEM_FREE(out);
        return NULL;
      }
      out = grown;
      out_cap = want;
    }
    memcpy(out + out_len, entry, sizeof(wchar_t) * (entry_len + 1));
    out_len += entry_len + 1;
  }
  /* 环境变量块以空串结尾（即最后再放一个 NUL，形成双终止）。 */
  if (out != NULL) out[out_len] = L'\0';
  FreeEnvironmentStringsW(raw);
  return out;
}

static DWORD WINAPI reader_thread(LPVOID param) {
  pi_t* pi = (pi_t*)param;
  char* acc = NULL;
  size_t acc_len = 0;
  size_t acc_cap = 0;
  char chunk[READ_CHUNK];
  DWORD got = 0;

  while (ReadFile(pi->h_stdout_read, chunk, sizeof(chunk), &got, NULL) && got > 0) {
    size_t i = 0;
    size_t start = 0;
    while (i < got) {
      if (chunk[i] == '\n') {
        size_t line_len = i - start;
        if (line_len > sizeof(chunk)) {
          start = i + 1;
          continue; /* 不可能出现（i < got <= sizeof(chunk)）；防御编译器误报 */
        }
        if (acc_len > 0) {
          if (acc_len + line_len + 1 > MAX_LINE_LEN + sizeof(chunk)) {
            TKMEM_FREE(acc);
            acc = NULL;
            acc_len = 0;
            acc_cap = 0;
            start = i + 1;
            continue;
          }
          char* grown = (char*)TKMEM_REALLOC(acc, acc_len + line_len + 1);
          if (grown == NULL) {
            TKMEM_FREE(acc);
            acc = NULL;
            acc_len = 0;
            acc_cap = 0;
            start = i + 1;
            continue;
          }
          acc = grown;
          memcpy(acc + acc_len, chunk + start, line_len);
          acc_len += line_len;
          acc[acc_len] = '\0';
          if (acc_len > MAX_LINE_LEN) {
            TKMEM_FREE(acc);
            acc = NULL;
            acc_len = 0;
            acc_cap = 0;
          } else {
            if (acc_len > 0 && acc[acc_len - 1] == 0x0d) acc[--acc_len] = '\0';
            queue_push(pi, acc);
            acc = NULL;
            acc_len = 0;
            acc_cap = 0;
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
      if (acc_len + rest > MAX_LINE_LEN) {
        TKMEM_FREE(acc);
        acc = NULL;
        acc_len = 0;
        acc_cap = 0;
      } else if (acc_len + rest + 1 > acc_cap) {
        size_t want = (acc_len + rest + 1) * 2;
        char* grown = (char*)TKMEM_REALLOC(acc, want);
        if (grown == NULL) {
          TKMEM_FREE(acc);
          acc = NULL;
          acc_len = 0;
          acc_cap = 0;
        } else {
          acc = grown;
          acc_cap = want;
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

  if (acc_len > 0) {
    queue_push(pi, acc);
    acc = NULL;
  }

  log_warn("piGui: 读取线程结束 err=%lu got=%lu alive_ticks=%ld\n", (unsigned long)GetLastError(),
           (unsigned long)got, (long)(time_now_ms() - (pi->started_ms == 0 ? 0 : pi->started_ms)));
  pi->alive = FALSE;
  return 0;
}
#endif /*_WIN32*/

bool_t pi_start(pi_t* pi, const char* cwd, const char* session_path, pi_record_cb_t cb, void* cb_ctx,
                char** err_msg) {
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
  cmdline = build_command_line(session_path, &exe_path, &describe);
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
  CloseHandle(h_stdout_write);
  h_stdout_write = NULL;
  CloseHandle(pi->h_stdin_read);
  pi->h_stdin_read = NULL;
  if (h_stderr_write != NULL && h_stderr_write != h_log) CloseHandle(h_stderr_write);
  h_stderr_write = NULL;
  if (h_log != INVALID_HANDLE_VALUE) CloseHandle(h_log);
  h_log = INVALID_HANDLE_VALUE;
  TKMEM_FREE(log_path);
  log_path = NULL;

  /* 作业对象：关掉它就连同 pi 派生的孙子进程一起杀掉，stdout 管道随即 EOF，
   * 读取线程才能退出——以前孙子进程握着管道句柄时 pi_stop 等 2 秒就放手释放。 */
  {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
    pi->h_job = CreateJobObjectW(NULL, NULL);
    if (pi->h_job != NULL) {
      memset(&jeli, 0, sizeof(jeli));
      jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      if (!SetInformationJobObject(pi->h_job, JobObjectExtendedLimitInformation, &jeli,
                                   sizeof(jeli)) ||
          !AssignProcessToJobObject(pi->h_job, pi->h_proc)) {
        CloseHandle(pi->h_job);
        pi->h_job = NULL;
      }
    }
  }

  pi->cb = cb;
  pi->cb_ctx = cb_ctx;
  pi->cwd = xstrdup(cwd);
  pi->alive = TRUE;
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
    log_warn("piGui: 创建 pi 读取线程失败\n");
    pi->alive = FALSE;
    pi_stop(pi);
    return FALSE;
  }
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
  if (h_log != INVALID_HANDLE_VALUE) CloseHandle(h_log);
  TKMEM_FREE(log_path);
  TKMEM_FREE(exe_path);
  TKMEM_FREE(cmdline);
  TKMEM_FREE(w_exe);
  TKMEM_FREE(w_cmd);
  TKMEM_FREE(w_cwd);
  return FALSE;
#else
  if (err_msg != NULL) *err_msg = xstrdup(TR("Starting processes is not implemented on this platform yet (Windows first)."));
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
  if (text == NULL) {
    TKMEM_FREE(id);
    return FALSE;
  }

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
    char* buf = (char*)TKMEM_ALLOC(len + 1);
    if (buf != NULL) {
      size_t sent = 0;
      memcpy(buf, text, len);
      buf[len] = '\n';
      EnterCriticalSection(&(pi->cs_write));
      /* 循环写完：单次 WriteFile 不保证写满，带大附件的帧会被截断 */
      while (sent < len + 1) {
        DWORD written = 0;
        if (!WriteFile(pi->h_stdin_write, buf + sent, (DWORD)(len + 1 - sent), &written, NULL) ||
            written == 0) {
          ok = FALSE;
          break;
        }
        sent += written;
      }
      if (sent == len + 1) ok = TRUE;
      LeaveCriticalSection(&(pi->cs_write));
      TKMEM_FREE(buf);
    }
  }
#endif
  cJSON_free(text);
  if (!ok) {
    TKMEM_FREE(id);
    return FALSE;
  }
  if (out_id != NULL) *out_id = id;
  else TKMEM_FREE(id);
  return TRUE;
}

char* pi_send(pi_t* pi, cJSON* command, const char* id_prefix) {
  char* id = NULL;
  if (!pi_send_impl(pi, command, id_prefix, &id)) return NULL;
  return id;
}

bool_t pi_send_simple(pi_t* pi, const char* type) {
  cJSON* cmd = cJSON_CreateObject();
  if (cmd == NULL) return FALSE;
  cJSON_AddStringToObject(cmd, "type", type);
  return pi_send_impl(pi, cmd, NULL, NULL);
}

static bool_t queue_is_empty(pi_t* pi) {
  bool_t empty;
  EnterCriticalSection(&(pi->cs_queue));
  empty = (pi->q_head == NULL);
  LeaveCriticalSection(&(pi->cs_queue));
  return empty;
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

  /* 只在队列真正排空时才报退出：一次泵最多 max 条，若还有残留就提前报，
   * 下一轮泵再报也会晚一轮；先排空再报，顺序才对。 */
  if (!pi->alive && !pi->exit_reported && queue_is_empty(pi)) {
    cJSON* rec;
    pi->exit_reported = TRUE;
#ifdef _WIN32
    if (pi->h_proc != NULL) {
      DWORD code = 0;
      if (GetExitCodeProcess(pi->h_proc, &code)) pi->exit_code = (int32_t)code;
      log_warn("piGui: pi 退出码=%lu\n", (unsigned long)code);
    }
#endif
    rec = cJSON_CreateObject();
    if (rec != NULL) {
      cJSON_AddStringToObject(rec, "type", "__process_exit");
      cJSON_AddNumberToObject(rec, "exitCode", pi->exit_code);
      if (pi->cb != NULL) pi->cb(pi->cb_ctx, rec);
      cJSON_Delete(rec);
    }
  }
  return n;
}

void pi_stop(pi_t* pi) {
  if (pi == NULL) return;
#ifdef _WIN32
  /* 先在 cs_write 下关 stdin：pi_send 的 WriteFile 也持这把锁，关句柄时
   * 不会有写入在飞行中。 */
  if (pi->h_stdin_write != NULL) {
    EnterCriticalSection(&(pi->cs_write));
    CloseHandle(pi->h_stdin_write);
    pi->h_stdin_write = NULL;
    LeaveCriticalSection(&(pi->cs_write));
  }
  if (pi->h_proc != NULL) {
    if (WaitForSingleObject(pi->h_proc, 3000) != WAIT_OBJECT_0) {
      TerminateProcess(pi->h_proc, 1);
      WaitForSingleObject(pi->h_proc, 1000);
    }
    CloseHandle(pi->h_proc);
    pi->h_proc = NULL;
  }
  /* 关作业对象：杀掉仍握着 stdout 管道的孙子进程，管道随即 EOF。 */
  if (pi->h_job != NULL) {
    CloseHandle(pi->h_job);
    pi->h_job = NULL;
  }
  if (pi->h_thread != NULL) {
    /* 取消阻塞中的 ReadFile，然后无超时等线程退出——只有它退出后，
     * 下面关句柄、销毁临界区、释放 pi 才安全（以前只等 2 秒就放手）。 */
    if (pi->h_stdout_read != NULL) CancelIoEx(pi->h_stdout_read, NULL);
    WaitForSingleObject(pi->h_thread, INFINITE);
    CloseHandle(pi->h_thread);
    pi->h_thread = NULL;
  }
  if (pi->h_stdout_read != NULL) {
    CloseHandle(pi->h_stdout_read);
    pi->h_stdout_read = NULL;
  }
#endif
  pi->alive = FALSE;
}

void pi_destroy(pi_t* pi) {
  if (pi == NULL) return;
  pi_stop(pi);
  {
    char* line;
    while ((line = queue_pop(pi)) != NULL) TKMEM_FREE(line);
  }
  DeleteCriticalSection(&(pi->cs_write));
  DeleteCriticalSection(&(pi->cs_queue));
  TKMEM_FREE(pi->cwd);
  TKMEM_FREE(pi->last_error);
  TKMEM_FREE(pi);
}

bool_t pi_is_alive(pi_t* pi) {
  return pi != NULL ? pi->alive : FALSE;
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
