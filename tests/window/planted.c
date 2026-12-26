/* A library with the name of one the host looks for, put in the folder the
   host is started in (window_checks.ml): it says that it was loaded. */
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE self, DWORD why, LPVOID more) {
  (void)self; (void)more;
  if (why == DLL_PROCESS_ATTACH) {
    HANDLE f = CreateFileW(L"loaded.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
  }
  return FALSE;
}
