/* The desktop host without windows, for its regression checks (checks.ml):
   the natives of host_stubs.cpp, each doing nothing but noting what it was
   asked (OL_FAKE_LOG: a line "eval WID JS" for each script sent to a page,
   "html WID KEY", "create WID", "close WID"), and a windows' loop that plays
   the pages' part from a script (OL_FAKE_SCRIPT), a line a step:

     call WID NAME JSON     a call from window WID's page (NAME: __ol_tick, ...):
                            with the window's key, as oldesk.js sends it
     rawcall WID NAME JSON  a call as it is, without the key, as another
                            document in the window would make it
     wake                   the event queue's wake
     wait MS                that long, with a wake whenever the queue asks
     until MS TEXT          so too, but only until a page is sent TEXT

   and then ends, as when the last window closes. No window, web view or
   dialog is ever opened. */

#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#endif

#include <caml/alloc.h>
#include <caml/callback.h>
#include <caml/memory.h>
#include <caml/mlvalues.h>
#include <caml/signals.h>

static int64_t now_ms(void) {
#ifdef _WIN32
  return (int64_t)GetTickCount64();
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

/* the event queue's wake (pty_stubs.c), from any thread */
void ol_set_wake(int (*f)(void));
static volatile int woken = 0;
static int on_wake(void) { woken = 1; return 1; }

/* each window's key, from the page it was given (oldesk.js takes it there) */
#define WINS 64
static char keys[WINS][128];
static char *key_of(long wid) { return keys[wid >= 0 && wid < WINS ? wid : WINS - 1]; }

static const char *awaited = NULL; /* an until step's text, until it is seen */

static void note(const char *what, value wid, const char *text) {
  if (awaited && strstr(text, awaited)) awaited = NULL;
  const char *f = getenv("OL_FAKE_LOG");
  if (!f) return;
  FILE *o = fopen(f, "ab");
  if (!o) return;
  fprintf(o, "%s %ld %s\n", what, (long)Long_val(wid), text);
  fclose(o);
}

value ol_wv_create(value wid, value debug, value title, value at_mouse) {
  (void)debug; (void)at_mouse;
  note("create", wid, String_val(title));
  return Val_unit;
}
value ol_wv_close(value wid) { note("close", wid, ""); return Val_unit; }
value ol_wv_raise(value wid) { (void)wid; return Val_unit; }
value ol_wv_set_html(value wid, value html) {
  static const char mark[] = "window.__ol_key = \"";
  char *key = key_of(Long_val(wid));
  key[0] = 0;
  const char *p = strstr(String_val(html), mark);
  if (p) {
    p += sizeof mark - 1;
    size_t n = strcspn(p, "\"");
    if (n < sizeof keys[0]) { memcpy(key, p, n); key[n] = 0; }
  }
  note("html", wid, key);
  return Val_unit;
}
value ol_wv_eval(value wid, value js) { note("eval", wid, String_val(js)); return Val_unit; }
value ol_wv_bind(value wid, value name) { (void)wid; (void)name; return Val_unit; }
value ol_wv_return(value wid, value id, value status, value result) {
  (void)id; (void)status; (void)result;
  note("return", wid, "");
  return Val_unit;
}
value ol_wv_set_title(value wid, value title) { note("title", wid, String_val(title)); return Val_unit; }
value ol_wv_notify(value title, value body, value key, value app) {
  (void)title; (void)body; (void)key; (void)app;
  return Val_unit;
}
value ol_wv_pick_folder(value wid, value key, value title) { (void)wid; (void)key; (void)title; return Val_unit; }
value ol_wv_set_icon(value png) { (void)png; return Val_unit; }
value ol_wv_set_frameless(value on) { (void)on; return Val_unit; }
value ol_wv_window(value wid, value action) { (void)wid; (void)action; return Val_unit; }
value ol_open_url(value url) { (void)url; return Val_unit; }
value ol_clipboard_text(value unit) { (void)unit; return caml_copy_string(""); }
value ol_reveal(value path, value dir) { (void)path; (void)dir; return Val_unit; }
value ol_wv_navigate(value wid, value url) { (void)wid; (void)url; return Val_unit; }
value ol_wv_quit(value unit) { return unit; }
value ol_stamp_icon(value exe, value png) { (void)exe; (void)png; return Val_false; }
value ol_attach_console(value unit) { return unit; }

/* macOS: the app's OCaml runs on a thread of its own, which ends the
   process; the main thread only waits */
value ol_wv_host(value unit) {
#ifdef __APPLE__
  caml_enter_blocking_section();
  for (;;) pause();
#endif
  return unit;
}

static void nap(long ms) {
#ifdef _WIN32
  Sleep((DWORD)ms);
#else
  usleep((useconds_t)ms * 1000);
#endif
}

static void wake(void) {
  woken = 0;
  const value *cb = caml_named_value("ol_wv_wake");
  if (!cb) return;
  value r = caml_callback_exn(*cb, Val_unit);
  if (Is_exception_result(r)) note("raised", Val_long(0), "wake");
}

value ol_wv_run(value unit) {
  CAMLparam1(unit);
  CAMLlocal3(a, b, c);
  ol_set_wake(on_wake);
  wake();
  const char *f = getenv("OL_FAKE_SCRIPT");
  FILE *in = f ? fopen(f, "rb") : NULL;
  if (in) {
    size_t cap = 1 << 22; /* a pasted megabyte is a line */
    char *line = malloc(cap);
    while (line && fgets(line, (int)cap, in)) {
      size_t n = strlen(line);
      while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
      if (strcmp(line, "wake") == 0) wake();
      else if (strncmp(line, "wait ", 5) == 0 || strncmp(line, "until ", 6) == 0) {
        int upto = line[0] == 'u';
        char *rest = NULL;
        long ms = strtol(line + (upto ? 6 : 5), &rest, 10);
        awaited = upto && *rest == ' ' ? rest + 1 : NULL;
        for (int64_t until = now_ms() + ms; now_ms() < until && (!upto || awaited);) {
          caml_enter_blocking_section();
          nap(1);
          caml_leave_blocking_section();
          if (woken) wake();
        }
        awaited = NULL;
        wake();
      } else if (strncmp(line, "call ", 5) == 0 || strncmp(line, "rawcall ", 8) == 0) {
        /* "call WID NAME JSON": OCaml gets "WID/NAME", an id and the JSON */
        int raw = line[0] == 'r';
        char *wid = line + (raw ? 8 : 5), *name = strchr(wid, ' ');
        if (!name) continue;
        *name++ = 0;
        char *req = strchr(name, ' ');
        if (!req) continue;
        *req++ = 0;
        size_t k = strlen(wid) + strlen(name) + 2;
        char *packed = malloc(k);
        if (!packed) continue;
        snprintf(packed, k, "%s/%s", wid, name);
        const value *cb = caml_named_value("ol_wv_call");
        if (cb) {
          a = caml_copy_string(packed);
          b = caml_copy_string("1");
          const char *key = key_of(atol(wid));
          if (raw || !key[0]) c = caml_copy_string(req);
          else {
            /* [ARGS] -> ["KEY",ARGS] */
            size_t m = strlen(req) + strlen(key) + 8;
            char *with = malloc(m);
            if (!with) continue;
            snprintf(with, m, "[\"%s\"%s%s", key, strcmp(req, "[]") == 0 ? "" : ",", req + 1);
            c = caml_copy_string(with);
            free(with);
          }
          value r = caml_callback3_exn(*cb, a, b, c);
          if (Is_exception_result(r)) note("raised", Val_long(0), name);
        }
        free(packed);
      }
    }
    free(line);
    fclose(in);
  }
  CAMLreturn(Val_unit);
}
