/**
 * \file tools/typeit.c
 * \brief 测试辅助：往界面上注入**真**键盘/鼠标输入（SendInput）。
 *
 * 为什么不用 PowerShell 的 SendKeys：那是 WM_ 消息那种假按键，实测在 SDL 窗口和
 * 原生选文件夹对话框上都不落（一条都收不到）。SendInput 是系统级注入：谁在前台给谁。
 *
 * 编：gcc tools/typeit.c -o tools/typeit.exe -luser32
 * 用（参数按顺序执行）：
 *   tools/typeit.exe "D:\\Work\\piGui\\.tmptest\\projB"     打字（UTF-8，中文也行；不带 -- 的参数就是打字）
 *   tools/typeit.exe --text "那段路" --enter                同上，只是写成选项，路径里带空格也不怕
 *   tools/typeit.exe --enter | --esc | --tab               回车 / Esc / Tab
 *   tools/typeit.exe --where                               打目标窗口的矩形/客户区原点/DPI（坐标对不上先看这个）
 *   tools/typeit.exe --raise                               把目标窗口拉到最前（点不中的时候先试这个）
 *   tools/typeit.exe --click 1200 760                      在屏幕坐标点一下鼠标左键
 *   tools/typeit.exe --clickwin 28 30                      在窗口客户区坐标点一下（默认窗口标题 piGui）
 *   tools/typeit.exe --movewin 28 30                       同上但只挪鼠标、不按键（测悬停用）
 *   tools/typeit.exe --rclickwin 28 30                     同上但是右键（AWTK 里等于 EVT_CONTEXT_MENU）
 *                                                        = AWTK 里的坐标（日志里 widget_to_global 那种）
 *   tools/typeit.exe --dragwin 120 300 420 300             客户区坐标拖一程（按住左键挪过去再松开，测拖选）
 *   tools/typeit.exe --dblwin 200 300                      客户区坐标连点两下（测双击选词）
 *   tools/typeit.exe --clickshot 101 127                   在截图坐标点一下（和 tools/shot.ps1 对得上）
 *   tools/typeit.exe --title "选择文件夹" --clickwin 787 340 换目标窗口
 *   tools/typeit.exe --key ctrl+z | --key del | --key space  真按键/组合键（测键盘撤销、删除、勾选）
 *   tools/typeit.exe --wait 800                            中间等一下
 * 例：先弹选框 → 打字 → 隔 2 秒回车（一次打完立刻回车会被自动补全吃掉）
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static wchar_t g_title[128] = L"piGui";

static void send_wchar(WCHAR c) {
  INPUT in;
  memset(&in, 0, sizeof(in));
  in.type = INPUT_KEYBOARD;
  in.ki.wScan = c;
  in.ki.dwFlags = KEYEVENTF_UNICODE;
  SendInput(1, &in, sizeof(in));
  Sleep(12);
  in.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
  SendInput(1, &in, sizeof(in));
}

static void send_vk(WORD vk) {
  INPUT in[2];
  memset(in, 0, sizeof(in));
  in[0].type = INPUT_KEYBOARD;
  in[0].ki.wVk = vk;
  in[0].ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
  in[1].type = INPUT_KEYBOARD;
  in[1].ki.wVk = vk;
  in[1].ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
  in[1].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(2, in, sizeof(INPUT));
  Sleep(30);
}

/* 把窗口真正带到最前。只 SetForegroundWindow 常常被系统拦住（前台锁定），
 * 于是白点一下别的窗口。技巧：模拟一下 Alt，再 BringWindowToTop。 */
static void raise_win(HWND hwnd) {
  HWND fg = GetForegroundWindow();
  DWORD fg_tid = GetWindowThreadProcessId(fg, NULL);
  DWORD my_tid = GetCurrentThreadId();
  BOOL joined = FALSE;
  if (fg != NULL && fg_tid != 0 && fg_tid != my_tid) joined = AttachThreadInput(my_tid, fg_tid, TRUE);
  keybd_event(VK_MENU, 0, 0, 0);
  keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
  BringWindowToTop(hwnd);
  SetForegroundWindow(hwnd);
  SetActiveWindow(hwnd);
  if (joined) AttachThreadInput(my_tid, fg_tid, FALSE);
  Sleep(250);
}

#define LEFT 0
#define RIGHT 1
static int g_btn = LEFT; /* click_at 用哪一种键 */

static void click_at(int x, int y, HWND expect) {
  POINT p;
  HWND hit;
  p.x = x;
  p.y = y;
  if (!SetCursorPos(x, y)) {
    printf("SetCursorPos(%d,%d) 失败 err=%lu\n", x, y, (unsigned long)GetLastError());
    return;
  }
  hit = WindowFromPoint(p);
  if (expect != NULL && hit != NULL && GetAncestor(hit, GA_ROOT) != expect) {
    wchar_t cls[128] = L"", tit[128] = L"";
    GetClassNameW(hit, cls, 127);
    GetWindowTextW(hit, tit, 127);
    printf("警告：这点落在 class='%ls' title='%ls'，不是目标窗口（这一发不会生效）\n", cls, tit);
  }
  Sleep(60);
  if (g_btn == RIGHT) {
    mouse_event(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0);
    Sleep(60);
    mouse_event(MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0);
    printf("右键 %d,%d\n", x, y);
  } else {
    mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
    Sleep(60);
    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
    printf("点击 %d,%d\n", x, y);
  }
  Sleep(60);
}

static HWND find_win(const wchar_t* title) {
  HWND hwnd = FindWindowW(NULL, title);
  if (hwnd == NULL) {
    printf("找不到标题为 %ls 的窗口（--title 可以改）\n", title);
    return NULL;
  }
  return hwnd;
}

/* 打诊断：窗口矩形 / 客户区原点 / DPI。坐标对不上时先看这里。 */
static void where_is(const wchar_t* title) {
  HWND hwnd = find_win(title);
  RECT wr, cr;
  POINT o;
  if (hwnd == NULL) return;
  GetWindowRect(hwnd, &wr);
  GetClientRect(hwnd, &cr);
  o.x = 0;
  o.y = 0;
  ClientToScreen(hwnd, &o);
  printf("hwnd=%lld 窗口矩形=%d,%d..%d,%d 客户区=%dx%d 客户区原点=%d,%d dpi=%u 在前=%s\n",
         (long long)(INT_PTR)hwnd, (int)wr.left, (int)wr.top, (int)wr.right, (int)wr.bottom,
         (int)cr.right, (int)cr.bottom, (int)o.x, (int)o.y, (unsigned)GetDpiForWindow(hwnd),
         (GetForegroundWindow() == hwnd) ? "是" : "否");
}

static void click_client(const wchar_t* title, int x, int y) {
  HWND hwnd = find_win(title);
  POINT p;
  POINT o;
  if (hwnd == NULL) return;
  raise_win(hwnd);
  /* 这里的 x/y 就是 AWTK 里的坐标（日志里 widget_to_global 打出来的那种）：
     客户区原点 (0,0) 用 ClientToScreen 换成屏幕坐标。截图上的像素 = 这个 + 标题栏/边框。 */
  o.x = 0;
  o.y = 0;
  if (ClientToScreen(hwnd, &o)) {
    printf("客户区原点=%d,%d（所以 %d,%d -> 屏幕 %d,%d）\n", (int)o.x, (int)o.y, x, y, (int)(o.x + x),
           (int)(o.y + y));
  }
  p.x = x;
  p.y = y;
  if (!ClientToScreen(hwnd, &p)) {
    printf("ClientToScreen 失败\n");
    return;
  }
  click_at(p.x, p.y, hwnd);
}

/* 只把光标移到窗口客户区某个点（不按键）——测悬停效果用的。
   坐标同 --clickwin：就是 AWTK 日志里那套客户区坐标。 */
static void move_client(const wchar_t* title, int x, int y) {
  HWND hwnd = find_win(title);
  POINT o;
  if (hwnd == NULL) return;
  raise_win(hwnd);
  o.x = 0;
  o.y = 0;
  if (ClientToScreen(hwnd, &o)) {
    printf("客户区原点=%d,%d（所以 %d,%d -> 屏幕 %d,%d）\n", (int)o.x, (int)o.y, x, y, (int)(o.x + x),
           (int)(o.y + y));
    if (!SetCursorPos((int)o.x + x, (int)o.y + y))
      printf("SetCursorPos 失败 err=%lu\n", (unsigned long)GetLastError());
  } else {
    printf("ClientToScreen 失败 err=%lu\n", (unsigned long)GetLastError());
  }
}

/* 拖一程：按住左键从 (x1,y1) 挪到 (x2,y2) 再松开（坐标同 --clickwin：AWTK 客户区坐标）。
   中间分几步走，AWTK 才收得到 POINTER_MOVE（一步跨过去就没过程了）。 */
static void drag_client(const wchar_t* title, int x1, int y1, int x2, int y2) {
  HWND hwnd = find_win(title);
  POINT o;
  int i, steps = 14;
  if (hwnd == NULL) return;
  raise_win(hwnd);
  o.x = 0;
  o.y = 0;
  if (!ClientToScreen(hwnd, &o)) {
    printf("ClientToScreen 失败 err=%lu\n", (unsigned long)GetLastError());
    return;
  }
  x1 += (int)o.x;
  y1 += (int)o.y;
  x2 += (int)o.x;
  y2 += (int)o.y;
  if (!SetCursorPos(x1, y1)) {
    printf("SetCursorPos(%d,%d) 失败 err=%lu\n", x1, y1, (unsigned long)GetLastError());
    return;
  }
  Sleep(80);
  mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
  Sleep(90);
  for (i = 1; i <= steps; i++) {
    int mx = x1 + (x2 - x1) * i / steps;
    int my = y1 + (y2 - y1) * i / steps;
    if (!SetCursorPos(mx, my)) {
      printf("SetCursorPos(%d,%d) 失败 err=%lu\n", mx, my, (unsigned long)GetLastError());
      break;
    }
    Sleep(40);
  }
  Sleep(90);
  mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
  printf("拖拽 屏幕 %d,%d -> %d,%d\n", x1, y1, x2, y2);
  Sleep(90);
}

/* 连点两下（隔 100 毫秒，让应用自己数出“第二次点击”） */
static void dbl_client(const wchar_t* title, int x, int y) {
  HWND hwnd = find_win(title);
  POINT o;
  if (hwnd == NULL) return;
  raise_win(hwnd);
  o.x = 0;
  o.y = 0;
  if (!ClientToScreen(hwnd, &o)) {
    printf("ClientToScreen 失败 err=%lu\n", (unsigned long)GetLastError());
    return;
  }
  click_at((int)o.x + x, (int)o.y + y, hwnd);
  Sleep(100);
  click_at((int)o.x + x, (int)o.y + y, hwnd);
  printf("连点两下 客户区 %d,%d\n", x, y);
}

static void click_window(const wchar_t* title, int x, int y) {
  HWND hwnd = find_win(title);
  RECT rc;
  if (hwnd == NULL) return;
  if (!GetWindowRect(hwnd, &rc)) {
    printf("GetWindowRect 失败\n");
    return;
  }
  raise_win(hwnd);
  click_at(rc.left + x, rc.top + y, hwnd);
}

static UINT next_cp(const unsigned char* p, int* adv) {
  UINT cp = 0;
  if (p[0] < 0x80) {
    cp = p[0];
    *adv = 1;
  } else if ((p[0] & 0xE0) == 0xC0) {
    cp = (UINT)(p[0] & 0x1F);
    cp = (cp << 6) | (p[1] & 0x3F);
    *adv = 2;
  } else if ((p[0] & 0xF0) == 0xE0) {
    cp = (UINT)(p[0] & 0x0F);
    cp = (cp << 6) | (p[1] & 0x3F);
    cp = (cp << 6) | (p[2] & 0x3F);
    *adv = 3;
  } else {
    cp = (UINT)(p[0] & 0x07);
    cp = (cp << 6) | (p[1] & 0x3F);
    cp = (cp << 6) | (p[2] & 0x3F);
    cp = (cp << 6) | (p[3] & 0x3F);
    *adv = 4;
    if (cp > 0xFFFF) cp = 0xFFFD; /* 增补平面要走代理对，测试里用不上 */
  }
  return cp;
}

/* --key ctrl+z / del / esc / space / up / down / ctrl+a：真按键（测键盘删除、撤销、多选）。
   发 scan code 是为了 SDL 那边能认出 keycode（只发 wVk 有时映射不到）。 */
static void vk_downup(int vk, int down) {
  INPUT in;
  memset(&in, 0, sizeof(in));
  in.type = INPUT_KEYBOARD;
  in.ki.wVk = (WORD)vk;
  in.ki.wScan = (WORD)MapVirtualKeyA((UINT)vk, MAPVK_VK_TO_VSC);
  in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
  if (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == VK_DELETE ||
      vk == VK_INSERT || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT)
    in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
  SendInput(1, &in, sizeof(in));
}

static int vk_named(const char* name) {
  if (_stricmp(name, "del") == 0) return VK_DELETE;
  if (_stricmp(name, "esc") == 0) return VK_ESCAPE;
  if (_stricmp(name, "space") == 0) return VK_SPACE;
  if (_stricmp(name, "up") == 0) return VK_UP;
  if (_stricmp(name, "down") == 0) return VK_DOWN;
  if (_stricmp(name, "left") == 0) return VK_LEFT;
  if (_stricmp(name, "right") == 0) return VK_RIGHT;
  if (_stricmp(name, "enter") == 0) return VK_RETURN;
  if (_stricmp(name, "tab") == 0) return VK_TAB;
  if (strlen(name) == 1) {
    char c = name[0];
    if (c >= 'a' && c <= 'z') return 'A' + (c - 'a');
    if (c >= 'A' && c <= 'Z') return c;
    if (c >= '0' && c <= '9') return c;
    /* Ctrl+= / Ctrl+- 缩放快捷键：这两个符号得自己映射（OEM 键位）。
       `+` 和 `=` 是同一个物理键，发 scan code 时 SDL 那边都能认。 */
    if (c == '=' || c == '+') return VK_OEM_PLUS;
    if (c == '-') return VK_OEM_MINUS;
  }
  return 0;
}

static void send_combo(const char* spec) {
  char buf[128];
  char* p;
  int ctrl = 0, shift = 0, alt = 0, vk = 0;
  strncpy(buf, spec, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';
  for (;;) {
    if (_strnicmp(buf, "ctrl+", 5) == 0) {
      ctrl = 1;
      memmove(buf, buf + 5, strlen(buf + 5) + 1);
    } else if (_strnicmp(buf, "shift+", 6) == 0) {
      shift = 1;
      memmove(buf, buf + 6, strlen(buf + 6) + 1);
    } else if (_strnicmp(buf, "alt+", 4) == 0) {
      alt = 1;
      memmove(buf, buf + 4, strlen(buf + 4) + 1);
    } else
      break;
  }
  p = buf;
  if (p[0] == '\0') return;
  vk = vk_named(p);
  if (vk == 0) {
    printf("typeit: 不认的按键名 %s\n", p);
    return;
  }
  if (ctrl) vk_downup(VK_CONTROL, 1);
  if (shift) vk_downup(VK_SHIFT, 1);
  if (alt) vk_downup(VK_MENU, 1);
  vk_downup(vk, 1);
  Sleep(40);
  vk_downup(vk, 0);
  if (alt) vk_downup(VK_MENU, 0);
  if (shift) vk_downup(VK_SHIFT, 0);
  if (ctrl) vk_downup(VK_CONTROL, 0);
  printf("typeit: 按键 %s\n", spec);
}

static void make_dpi_aware(void) {
  /* 自己必须是 DPI 感知进程，否则 Windows 会帮这个进程把坐标虚化（缩放不是 100% 时
     SetCursorPos/ClientToScreen 拿到的都是虚化坐标，跟 AWTK 里的像素坐标对不上）。 */
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  typedef BOOL(WINAPI* fn_ctx)(void*);
  if (user32 != NULL) {
    fn_ctx f = (fn_ctx)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (f != NULL && f((void*)-4)) return; /* PER_MONITOR_AWARE_V2 */
  }
  SetProcessDPIAware();
}

int main(int argc, char** argv) {
  int i;
  int typed = 0;
  make_dpi_aware();
  for (i = 1; i < argc; i++) {
    const char* a = argv[i];
    if (strcmp(a, "--enter") == 0) {
      send_vk(VK_RETURN);
    } else if (strcmp(a, "--text") == 0 && i + 1 < argc) {
      const unsigned char* p = (const unsigned char*)argv[++i];
      while (*p != '\0') {
        int adv = 1;
        UINT cp = next_cp(p, &adv);
        p += adv;
        if (cp <= 0xFFFF) {
          send_wchar((WCHAR)cp);
          typed++;
        }
      }
    } else if (strcmp(a, "--key") == 0 && i + 1 < argc) {
      send_combo(argv[++i]);
    } else if (strcmp(a, "--esc") == 0) {
      send_vk(VK_ESCAPE);
    } else if (strcmp(a, "--tab") == 0) {
      send_vk(VK_TAB);
    } else if (strcmp(a, "--wait") == 0 && i + 1 < argc) {
      Sleep((DWORD)atoi(argv[++i]));
    } else if (strcmp(a, "--title") == 0 && i + 1 < argc) {
      MultiByteToWideChar(CP_UTF8, 0, argv[++i], -1, g_title, (int)(sizeof(g_title) / sizeof(wchar_t)));
    } else if (strcmp(a, "--click") == 0 && i + 2 < argc) {
      int x = atoi(argv[++i]);
      int y = atoi(argv[++i]);
      click_at(x, y, NULL);
    } else if (strcmp(a, "--where") == 0) {
      where_is(g_title);
    } else if (strcmp(a, "--raise") == 0) {
      HWND h = find_win(g_title);
      if (h != NULL) raise_win(h);
    } else if (strcmp(a, "--move") == 0 && i + 2 < argc) {
      /* 纯屏幕坐标，只挪不点 */
      int x = atoi(argv[++i]);
      int y = atoi(argv[++i]);
      if (!SetCursorPos(x, y)) printf("SetCursorPos(%d,%d) 失败 err=%lu\n", x, y, (unsigned long)GetLastError());
    } else if (strcmp(a, "--movewin") == 0 && i + 2 < argc) {
      int x = atoi(argv[++i]);
      int y = atoi(argv[++i]);
      move_client(g_title, x, y);
    } else if (strcmp(a, "--clickwin") == 0 && i + 2 < argc) {
      int x = atoi(argv[++i]);
      int y = atoi(argv[++i]);
      click_client(g_title, x, y);
    } else if (strcmp(a, "--clickshot") == 0 && i + 2 < argc) {
      int x = atoi(argv[++i]);
      int y = atoi(argv[++i]);
      click_window(g_title, x, y);
    } else if (strcmp(a, "--rclick") == 0 && i + 2 < argc) {
      int x = atoi(argv[++i]);
      int y = atoi(argv[++i]);
      g_btn = RIGHT;
      click_at(x, y, NULL);
      g_btn = LEFT;
    } else if (strcmp(a, "--rclickwin") == 0 && i + 2 < argc) {
      int x = atoi(argv[++i]);
      int y = atoi(argv[++i]);
      g_btn = RIGHT;
      click_client(g_title, x, y);
      g_btn = LEFT;
    } else if (strcmp(a, "--dragwin") == 0 && i + 4 < argc) {
      int x1 = atoi(argv[++i]);
      int y1 = atoi(argv[++i]);
      int x2 = atoi(argv[++i]);
      int y2 = atoi(argv[++i]);
      drag_client(g_title, x1, y1, x2, y2);
    } else if (strcmp(a, "--dblwin") == 0 && i + 2 < argc) {
      int x = atoi(argv[++i]);
      int y = atoi(argv[++i]);
      dbl_client(g_title, x, y);
    } else {
      const unsigned char* p = (const unsigned char*)a;
      while (*p != '\0') {
        int adv = 1;
        UINT cp = next_cp(p, &adv);
        p += adv;
        if (cp <= 0xFFFF) {
          send_wchar((WCHAR)cp);
          typed++;
        }
      }
    }
  }
  printf("typeit: 注入 %d 个字符（窗口标题=%ls）\n", typed, g_title);
  return 0;
}
