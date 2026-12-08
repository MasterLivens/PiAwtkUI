/* ptest.c — 诊断 pi --mode rpc 子进程为何退出。
 * 用法: ptest [variant]
 *   variant: 0=基线(CREATE_NO_WINDOW, stderr=文件, env=继承)
 *            1=stderr=管道  2=不用 CREATE_NO_WINDOW  3=显式 env 块(去掉 PI_*)
 *            4=CREATE_NEW_CONSOLE  5=基线但多写一条命令
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <stdarg.h>

static FILE* L = NULL;
static void blog(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  if (L == NULL) L = fopen("D:\\Work\\piGui\\build\\ptest_out.log", "a");
  if (L != NULL) { vfprintf(L, fmt, ap); fflush(L); }
  va_end(ap);
}

static const wchar_t* kLauncher = L"C:\\Users\\HP\\.pi\\agent\\bin\\pi-launcher.js";

static wchar_t* build_env_block(void) {
  wchar_t* raw = GetEnvironmentStringsW();
  wchar_t* out = NULL;
  size_t cap = 0, len = 0;
  const wchar_t* p = raw;
  while (*p) {
    const wchar_t* e = p;
    size_t n = wcslen(e);
    p += n + 1;
    if (n == 0 || e[0] == L'=') continue;
    if (n >= 3 && e[0] == L'P' && e[1] == L'I' && e[2] == L'_') continue;
    if (len + n + 2 > cap) {
      cap = (len + n + 2) * 2;
      out = realloc(out, sizeof(wchar_t) * cap);
    }
    memcpy(out + len, e, sizeof(wchar_t) * (n + 1));
    len += n + 1;
  }
  if (out) out[len] = L'\0'; /* 末尾再补一个空串，构成双终止 */
  FreeEnvironmentStringsW(raw);
  return out;
}

static DWORD WINAPI reader(LPVOID p) {
  HANDLE h = (HANDLE)p;
  char buf[8192];
  DWORD got = 0;
  while (ReadFile(h, buf, sizeof(buf), &got, NULL) && got > 0) {
    DWORD w = 0;
    buf[got] = '\0';
    { char m[9216]; DWORD n = (DWORD)got; memcpy(m, buf, got); m[got]=0; blog("[out] %s", m); }
  }
  blog("[reader] done err=%lu\n", (unsigned long)GetLastError());
  return 0;
}

int main(int argc, char* argv[]) {
  L = fopen("D:\\Work\\piGui\\build\\ptest_out.log", "w");
  int variant = argc > 1 ? atoi(argv[1]) : atoi(getenv("PITEST_V") ? getenv("PITEST_V") : "0");
  SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
  HANDLE in_r, in_w, out_r, out_w, err_w = NULL;
  HANDLE err_r = NULL;
  HANDLE hlog = INVALID_HANDLE_VALUE;
  STARTUPINFOW si;
  PROCESS_INFORMATION pi;
  wchar_t* env = NULL;
  DWORD flags = CREATE_NO_WINDOW;
  wchar_t cmd_line[512];
  LARGE_INTEGER t0, t1, f;

  swprintf(cmd_line, 512, L"\"node\" \"%ls\" --mode rpc", kLauncher);

  if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0)) {
    blog("pipe failed\n");
    return 1;
  }
  SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);

  if (variant == 1) {
    if (!CreatePipe(&err_r, &err_w, &sa, 0)) return 1;
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
  } else if (variant == 5) {
    err_w = CreateFileW(L"D:\\Work\\piGui\\build\\ptest_err.log", GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
  } else if (variant == 6 || variant == 7) {
    err_w = out_w; /* stderr 合流到 stdout 管道，方便看错误 */
  } else {
    err_w = CreateFileW(L"D:\\Work\\piGui\\build\\ptest_err.log", GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
  }
  hlog = err_w;

  if (variant == 3 || variant == 7) {
    env = build_env_block();
    flags |= CREATE_UNICODE_ENVIRONMENT;
  }
  if (variant == 2) flags = 0;
  if (variant == 4) flags = CREATE_NEW_CONSOLE;

  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = in_r;
  si.hStdOutput = out_w;
  si.hStdError = (err_w != NULL && err_w != INVALID_HANDLE_VALUE) ? err_w : GetStdHandle(STD_ERROR_HANDLE);

  {
    char tmp[1024];
    WideCharToMultiByte(CP_UTF8, 0, cmd_line, -1, tmp, sizeof(tmp), NULL, NULL);
    blog("[ptest] cmdline=[%s]\n", tmp);
  }
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t0);

  if (!CreateProcessW(NULL, (wchar_t*)cmd_line, NULL, NULL, TRUE, flags, env,
                      L"D:\\Work\\piGui", &si, &pi)) {
    blog("CreateProcess failed=%lu\n", (unsigned long)GetLastError());
    return 1;
  }
  CloseHandle(in_r);
  CloseHandle(out_w);
  if (err_w && err_w != GetStdHandle(STD_ERROR_HANDLE)) CloseHandle(err_w);
  blog("[ptest] variant=%d pid=%lu\n", variant, (unsigned long)pi.dwProcessId);
  fflush(stdout);

  {
    HANDLE th = CreateThread(NULL, 0, reader, out_r, 0, NULL);
    (void)th;
  }

  {
    const char* c1 = "{\"type\":\"get_state\",\"id\":\"a1\"}\n";
    DWORD w = 0;
    WriteFile(in_w, c1, (DWORD)strlen(c1), &w, NULL);
    if (variant == 7) {
      static const char* cmds[] = {
        "{\"type\":\"get_available_models\",\"id\":\"a2\"}\n",
        "{\"type\":\"get_commands\",\"id\":\"a3\"}\n",
        "{\"type\":\"get_session_stats\",\"id\":\"a4\"}\n",
        "{\"type\":\"get_state\",\"id\":\"a5\"}\n"};
      int k;
      for (k = 0; k < 4; k++) WriteFile(in_w, cmds[k], (DWORD)strlen(cmds[k]), &w, NULL);
    }
    if (variant == 5) {
      Sleep(200);
      c1 = "{\"type\":\"get_commands\",\"id\":\"a2\"}\n";
      WriteFile(in_w, c1, (DWORD)strlen(c1), &w, NULL);
    }
  }

  {
    DWORD r = WaitForSingleObject(pi.hProcess, 5000);
    QueryPerformanceCounter(&t1);
    blog("[ptest] wait=%lu after=%lldms\n", (unsigned long)r,
           (long long)((t1.QuadPart - t0.QuadPart) * 1000 / f.QuadPart));
    if (r == WAIT_OBJECT_0) {
      DWORD code = 0;
      GetExitCodeProcess(pi.hProcess, &code);
      blog("[ptest] exit code=%lu\n", (unsigned long)code);
    } else {
      blog("[ptest] still alive\n");
      TerminateProcess(pi.hProcess, 1);
    }
  }
  CloseHandle(in_w);
  return 0;
}

int WINAPI WinMain(HINSTANCE h, HINSTANCE p, LPSTR c, int s) { return main(0, NULL); }
