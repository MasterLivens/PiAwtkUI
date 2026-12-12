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
#define PI_MAX_LINE (8 * 1024 * 1024) /* 单行上限：无上限时一条坏输出能把内存吃光 */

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
#endif
  CRITICAL_SECTION cs_write;
  CRITICAL_SECTION cs_queue;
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
    node = find_in_path("node");
    if (node == NULL) node = find_in_path("node.exe");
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

  /* 3. 通过 cmd.exe 调用 pi */
  {
    char* pi_cmd = find_in_path("pi");
    if (pi_cmd == NULL) {
      log_warn("piGui: 没找到 pi：~\\.pi\\agent\\bin\\pi-launcher.js 不在，PATH 里也没有 pi。"
               "先装 pi（或设置 PIGUI_PI_CMD 指定启动命令）\n");
      app_logf("步骤：找 pi：PATH 里没有 pi，~\\.pi\\agent\\bin 里也没有启动脚本 —— 这台机器没装 pi");
      TKMEM_FREE(profile);
      return NULL;
    }
    {
      char* sys = env_get("SystemRoot");
      char* cmd_exe = path_join(sys == NULL ? "C:\\Windows\\System32" : sys, "cmd.exe");
      char* cmdline;
      char* inner;
      char* safe_extra = sanitize_for_cmd(extra_args); /* 只有这条路径过 cmd.exe，只在这洗 */
      if (!file_exists_utf8(cmd_exe)) {
        TKMEM_FREE(cmd_exe);
        cmd_exe = xstrdup("cmd.exe");
      }
      *describe = xstrdupf("cmd /c %s", pi_cmd);
      /* /s /c "…"：外层只套一对引号，/s 保证 cmd 恰好剥掉这一对；
       * inner 自带首尾引号，剥完正好剩下 "pi.cmd" --mode rpc …。
       * 以前套两层（""%s""）剩个多余引号，带空格路径直接启动失败。 */
      inner = xstrdupf("\"%s\" --mode rpc%s%s", pi_cmd, safe_extra == NULL ? "" : " ",
                       safe_extra == NULL ? "" : safe_extra);
      cmdline = xstrdupf("\"%s\" /s /c \"%s\"", cmd_exe, inner);
      TKMEM_FREE(inner);
      *exe_path = cmd_exe;
      TKMEM_FREE(pi_cmd);
      TKMEM_FREE(sys);
      TKMEM_FREE(safe_extra);
      TKMEM_FREE(profile);
      return cmdline;
    }
  }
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
  EnterCriticalSection(&(pi->cs_queue));
  /* 上限判断也得在锁里：锁外读 q_count 是数据竞争（reader 与 pump 两头同时在改） */
  if (pi->q_count >= MAX_QUEUED) {
    LeaveCriticalSection(&(pi->cs_queue));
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

static DWORD WINAPI reader_thread(LPVOID param) {
  pi_t* pi = (pi_t*)param;
  char* acc = NULL;
  size_t acc_len = 0;
  size_t acc_cap = 0;
  char chunk[READ_CHUNK];
  DWORD got = 0;
  bool_t toolong = FALSE; /* 单行超长（无上限会把内存吃光）：整行丢弃，不无限 realloc */

  while (ReadFile(pi->h_stdout_read, chunk, sizeof(chunk), &got, NULL) && got > 0) {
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

  log_warn("piGui: 读取线程结束 err=%lu got=%lu alive_ticks=%ld\n", (unsigned long)GetLastError(),
           (unsigned long)got, (long)(time_now_ms() - (pi->started_ms == 0 ? 0 : pi->started_ms)));
  pi_alive_set(pi, FALSE); /* volatile 不够：跟主线程的读要原子 */
  return 0;
}
#endif /*_WIN32*/

bool_t pi_start(pi_t* pi, const char* cwd, const char* extra_args, pi_record_cb_t cb, void* cb_ctx,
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
      EnterCriticalSection(&(pi->cs_write));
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
      LeaveCriticalSection(&(pi->cs_write));
      TKMEM_FREE(buf);
    }
  }
#endif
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
    EnterCriticalSection(&(pi->cs_queue));
    empty = (pi->q_head == NULL);
    LeaveCriticalSection(&(pi->cs_queue));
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
#endif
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
  EnterCriticalSection(&(pi->cs_write));
  if (pi->h_stdin_write != NULL) {
    CloseHandle(pi->h_stdin_write);
    pi->h_stdin_write = NULL;
  }
  LeaveCriticalSection(&(pi->cs_write));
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
#endif
  pi_alive_set(pi, FALSE);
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
