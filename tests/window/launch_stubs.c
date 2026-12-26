/* Starts the host for the window checks, in a folder, with what it prints
   going to a file.
   On Windows on a desktop of its own, which is never shown: its windows can
   be neither seen nor given the keyboard. Gives what Unix.waitpid takes. */
#define CAML_NAME_SPACE
#include <caml/mlvalues.h>
#include <caml/fail.h>
#include <caml/memory.h>

#ifdef _WIN32
#include <windows.h>

static wchar_t *wide(const char *s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
  wchar_t *w = malloc(n * sizeof(wchar_t));
  if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
  return w;
}

value ol_test_launch(value vcmd, value vdir, value vout) {
  CAMLparam3(vcmd, vdir, vout);
  static wchar_t name[] = L"ol-window-checks";
  /* (kept open: a desktop goes with its last handle) */
  static HDESK desk = NULL;
  if (!desk) desk = CreateDesktopW(name, NULL, NULL, 0, GENERIC_ALL, NULL);
  if (!desk) caml_failwith("no desktop for the checks");
  SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
  wchar_t *cmd = wide(String_val(vcmd)), *dir = wide(String_val(vdir)), *out = wide(String_val(vout));
  if (!cmd || !dir || !out) caml_raise_out_of_memory();
  HANDLE o = CreateFileW(out, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, 0, NULL);
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ, &sa, OPEN_EXISTING, 0, NULL);
  STARTUPINFOW si = {0};
  PROCESS_INFORMATION pi = {0};
  si.cb = sizeof si;
  si.lpDesktop = name;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = nul;
  si.hStdOutput = si.hStdError = o;
  BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, dir, &si, &pi);
  free(cmd);
  free(dir);
  free(out);
  CloseHandle(o);
  CloseHandle(nul);
  if (!ok) caml_failwith("the host did not start");
  CloseHandle(pi.hThread);
  CAMLreturn(Val_long((intnat)pi.hProcess));
}
#else
value ol_test_launch(value cmd, value dir, value out) {
  (void)cmd; (void)dir; (void)out;
  caml_failwith("ol_test_launch: Windows only");
}
#endif
