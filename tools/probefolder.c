/* 单独验证：Windows 原生“选文件夹”对话框能不能编过/能不能跑（IFileOpenDialog 在 MinGW-w64 下走 lpVtbl）
 * 编：gcc -DUNICODE -D_UNICODE tools/probefolder.c -o /tmp/pf.exe -lole32 -lshell32 -luuid -luser32
 */
#include <windows.h>
#include <shobjidl.h>
#include <stdio.h>

int main(void) {
  HRESULT hr;
  IFileOpenDialog* dlg = NULL;
  IShellItem* item = NULL;
  wchar_t* path = NULL;
  FILEOPENDIALOGOPTIONS opts = 0;

  hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  printf("CoInitializeEx=%08lx\n", (unsigned long)hr);

  hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog,
                        (void**)&dlg);
  printf("CoCreateInstance=%08lx dlg=%p\n", (unsigned long)hr, (void*)dlg);
  if (FAILED(hr) || dlg == NULL) return 1;

  hr = dlg->lpVtbl->GetOptions(dlg, &opts);
  printf("GetOptions=%08lx opts=%u\n", (unsigned long)hr, (unsigned)opts);
  hr = dlg->lpVtbl->SetOptions(dlg, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
  printf("SetOptions=%08lx\n", (unsigned long)hr);
  hr = dlg->lpVtbl->SetTitle(dlg, L"选一个项目文件夹（probe）");
  printf("SetTitle=%08lx\n", (unsigned long)hr);

  hr = dlg->lpVtbl->Show(dlg, NULL);
  printf("Show=%08lx\n", (unsigned long)hr);
  if (SUCCEEDED(hr)) {
    hr = dlg->lpVtbl->GetResult(dlg, &item);
    printf("GetResult=%08lx item=%p\n", (unsigned long)hr, (void*)item);
    if (SUCCEEDED(hr) && item != NULL) {
      hr = item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &path);
      printf("GetDisplayName=%08lx path=%ls\n", (unsigned long)hr, path == NULL ? L"(null)" : path);
      CoTaskMemFree(path);
      item->lpVtbl->Release(item);
    }
  }
  dlg->lpVtbl->Release(dlg);
  CoUninitialize();
  return 0;
}
