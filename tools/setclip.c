/* 开发用：往 Windows 剪贴板放东西，验证 piGui 的 Ctrl+V 附件链路。
   用法：
     setclip img [持有秒]                放一张画出来的 32 位图（等同截图：只有内存里的位图）
     setclip files <文件1> [文件2 ...]   放"文件"（等同资源管理器复制文件）
     setclip text <文本>                 放纯文本（验证普通粘贴不受影响）
   编译：gcc -O2 -o tools/setclip.exe tools/setclip.c -luser32 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  DWORD pFiles; /* 文件名列表相对本结构开头的偏移 */
  POINT pt;
  BOOL fNC;
  BOOL fWide;
} my_dropfiles;

static int set_image(int hold) {
  const int w = 320, h = 200;
  BITMAPINFOHEADER bi;
  size_t stride = (size_t)w * 4;
  size_t sz = sizeof(bi) + stride * (size_t)h;
  HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, sz);
  uint8_t* p;
  int x, y;
  if (hMem == NULL) return 1;
  p = (uint8_t*)GlobalLock(hMem);
  memset(&bi, 0, sizeof(bi));
  bi.biSize = sizeof(bi);
  bi.biWidth = w;
  bi.biHeight = -h; /* top-down，跟截图一样 */
  bi.biPlanes = 1;
  bi.biBitCount = 32;
  bi.biCompression = BI_RGB;
  memcpy(p, &bi, sizeof(bi));
  for (y = 0; y < h; y++) {
    uint8_t* row = p + sizeof(bi) + (size_t)y * stride;
    for (x = 0; x < w; x++) {
      uint8_t* q = row + (size_t)x * 4;
      int dx = x - 120, dy = y - 90;
      q[2] = 30; /* R */
      q[1] = 60; /* G */
      q[0] = 180; /* B */
      q[3] = 0; /* 截图的 alpha 全是 0 */
      if (dx * dx + dy * dy < 60 * 60) {
        q[2] = 240;
        q[1] = 220;
        q[0] = 60; /* 黄圆 */
      }
      if (x > 200 && x < 300 && y > 25 && y < 155) {
        q[2] = 40;
        q[1] = 180;
        q[0] = 90; /* 绿方块 */
      }
      if (y > 160 && y < 172 && ((x / 7) % 3) != 0) {
        q[2] = 255;
        q[1] = 255;
        q[0] = 255; /* 一行白色横纹，检查行序/对齐 */
      }
    }
  }
  GlobalUnlock(hMem);
  if (!OpenClipboard(NULL)) {
    printf("open clipboard failed\n");
    return 1;
  }
  EmptyClipboard();
  if (SetClipboardData(CF_DIB, hMem) == NULL) {
    printf("set CF_DIB failed\n");
    CloseClipboard();
    return 1;
  }
  CloseClipboard();
  printf("clipboard: CF_DIB %dx%d\n", w, h);
  fflush(stdout);
  if (hold > 0) Sleep((DWORD)hold * 1000);
  return 0;
}

static int set_files(int argc, char** argv, int hold) {
  int i;
  size_t wchars = 1;
  size_t bytes;
  my_dropfiles* df;
  HGLOBAL hMem;
  WCHAR* cur;
  for (i = 0; i < argc; i++) wchars += strlen(argv[i]) + 1;
  wchars += 1;
  bytes = sizeof(my_dropfiles) + wchars * sizeof(WCHAR);
  hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
  if (hMem == NULL) return 1;
  df = (my_dropfiles*)GlobalLock(hMem);
  df->pFiles = sizeof(my_dropfiles);
  df->fWide = TRUE;
  cur = (WCHAR*)((uint8_t*)df + sizeof(my_dropfiles));
  for (i = 0; i < argc; i++) {
    WCHAR tmp[1024];
    int n = MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, tmp, (int)(sizeof(tmp) / sizeof(WCHAR)));
    if (n <= 0) continue;
    memcpy(cur, tmp, sizeof(WCHAR) * (size_t)n);
    cur += n;
  }
  *cur = L'\0';
  GlobalUnlock(hMem);
  if (!OpenClipboard(NULL)) {
    printf("open clipboard failed\n");
    return 1;
  }
  EmptyClipboard();
  if (SetClipboardData(CF_HDROP, hMem) == NULL) {
    printf("set CF_HDROP failed\n");
    CloseClipboard();
    return 1;
  }
  CloseClipboard();
  printf("clipboard: %d files\n", argc);
  fflush(stdout);
  if (hold > 0) Sleep((DWORD)hold * 1000);
  return 0;
}

static int set_text(const char* s, int hold) {
  size_t n = strlen(s) + 1;
  HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, n * sizeof(WCHAR));
  WCHAR* p;
  if (hMem == NULL) return 1;
  p = (WCHAR*)GlobalLock(hMem);
  MultiByteToWideChar(CP_UTF8, 0, s, -1, p, (int)n);
  GlobalUnlock(hMem);
  if (!OpenClipboard(NULL)) return 1;
  EmptyClipboard();
  SetClipboardData(CF_UNICODETEXT, hMem);
  CloseClipboard();
  printf("clipboard: text\n");
  fflush(stdout);
  if (hold > 0) Sleep((DWORD)hold * 1000);
  return 0;
}

/* MSYS/MinGW 把命令行按 ANSI 码页解码，中文参数到 argv 里已经不是 UTF-8；
   自己从 GetCommandLineW 拿一遍再转 UTF-8（和 pigui 里 argv_utf8 同一招） */
static int g_argc = 0;
static char* g_argv[64];

static void utf8_args(void) {
  int n = 0, i;
  LPWSTR* wv = CommandLineToArgvW(GetCommandLineW(), &n);
  if (wv == NULL) return;
  if (n > 63) n = 63;
  for (i = 0; i < n; i++) {
    int need = WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, NULL, 0, NULL, NULL);
    char* s = (char*)malloc(need > 0 ? (size_t)need : 1);
    if (s == NULL) continue;
    if (need > 0) WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, s, need, NULL, NULL);
    g_argv[i] = s;
  }
  g_argv[n] = NULL;
  g_argc = n;
}

int main(int argc, char** argv) {
  const char* mode;
  (void)argc;
  (void)argv;
  utf8_args();
  argc = g_argc;
  argv = g_argv;
  /* 用法：setclip img [持有秒] / setclip files <持有秒> <文件...> / setclip text <持有秒> <文本> */
  if (argc < 2) {
    printf("用法：setclip img [持有秒] | setclip files <持有秒> <文件...> | setclip text <持有秒> <文本>\n");
    return 2;
  }
  mode = argv[1];
  if (strcmp(mode, "img") == 0) {
    return set_image(argc > 2 ? atoi(argv[2]) : 0);
  } else if (strcmp(mode, "files") == 0) {
    if (argc < 4) {
      printf("至少要一个文件\n");
      return 2;
    }
    return set_files(argc - 3, argv + 3, argc > 2 ? atoi(argv[2]) : 0);
  } else if (strcmp(mode, "text") == 0) {
    return set_text(argc > 3 ? argv[3] : "hello", argc > 2 ? atoi(argv[2]) : 0);
  }
  printf("不认识的模式：%s\n", mode);
  return 2;
}
