/* Pseudo-terminals for the desktop host: ConPTY on Windows, forkpty
   elsewhere.

   Each process gets a reader thread that turns what it prints, and its exit,
   into events on one queue, then wakes the host's main thread
   (the wake host_stubs.cpp registers with ol_set_wake: a message to its
   window, or webview_dispatch). The main thread drains the queue with
   ol_pty_poll; OCaml only ever runs there.

   A handle is a slot of the table and the slot's generation (slot +
   MAX_PTY * generation): a slot is used again once its process is freed and
   every thread that worked for it has ended, with the next generation, so an
   event or a call of a process that is gone names a handle that is no one's.

   Nothing here makes the main thread wait for a process: what is written to
   one goes on a queue of its own (bounded; a writer thread feeds the
   process), and a process that prints faster than the host takes it waits
   (its reader stops reading while too much of its output is queued, or taken
   and not yet drawn: ol_pty_behind). */

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* pipe2 */
#endif
#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <caml/alloc.h>
#include <caml/fail.h>
#include <caml/memory.h>
#include <caml/mlvalues.h>

/* ---------- the event queue ---------- */

enum { EV_DATA = 0, EV_EXIT = 1, EV_NOTICE = 2, EV_FOCUS = 3, EV_EXEC = 4 };

struct event {
  int kind, h, code;
  char *data;
  size_t len;
  long *counted; /* a process's count of its queued output, which this is part of (or NULL) */
  struct event *next;
};

static struct event *q_head = NULL, *q_tail = NULL;
static int q_waking = 0; /* a wake is on its way: one is enough */

static void nap_ms(int ms) {
#ifdef _WIN32
  Sleep((DWORD)ms);
#else
  struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
  nanosleep(&ts, NULL);
#endif
}

#ifdef _WIN32
static CRITICAL_SECTION q_lock;
static INIT_ONCE q_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK q_init(PINIT_ONCE o, PVOID p, PVOID *c) {
  (void)o; (void)p; (void)c;
  InitializeCriticalSection(&q_lock);
  return TRUE;
}
static void lock(void) { InitOnceExecuteOnce(&q_once, q_init, NULL, NULL); EnterCriticalSection(&q_lock); }
static void unlock(void) { LeaveCriticalSection(&q_lock); }
#else
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&q_lock); }
static void unlock(void) { pthread_mutex_unlock(&q_lock); }
#endif

/* what wakes the host's main thread (host_stubs.cpp sets it when it is
   linked; without it, as in the self-test, the queue is only polled) */
/* The hook says whether the wake was sent (0: it could not be, as when the
   host's window is not there yet): the next event then tries again, rather
   than every later event waiting behind a wake that never comes. */
static int (*volatile wake_hook)(void) = NULL;
void ol_set_wake(int (*f)(void)) { wake_hook = f; }
static void wake_host(void) {
  int (*f)(void) = wake_hook;
  int wake;
  lock();
  wake = !q_waking;
  q_waking = 1;
  unlock();
  if (wake && f && !f()) {
    lock();
    q_waking = 0;
    unlock();
  }
}

/* from any thread; counted: see struct event. An event is never dropped for
   want of memory: a process's exit, or a command's end, would be lost for
   good, and the host would wait for it for ever. It waits for memory. */
static void push_event(int kind, int h, const char *data, size_t len, int code, long *counted) {
  struct event *e;
  while (!(e = malloc(sizeof *e))) nap_ms(20);
  e->kind = kind; e->h = h; e->code = code; e->next = NULL; e->len = len;
  e->data = NULL; e->counted = counted;
  if (len > 0) {
    while (!(e->data = malloc(len))) nap_ms(20);
    memcpy(e->data, data, len);
  }
  if (counted) __atomic_add_fetch(counted, (long)len, __ATOMIC_SEQ_CST);
  lock();
  if (q_tail) q_tail->next = e; else q_head = e;
  q_tail = e;
  unlock();
  wake_host();
}

void ol_push_event(int kind, int h, const char *data, size_t len, int code) { push_event(kind, h, data, len, code, NULL); }

static void event_free(struct event *e) {
  if (e->counted) __atomic_sub_fetch(e->counted, (long)e->len, __ATOMIC_SEQ_CST);
  free(e->data);
  free(e);
}

/* (kind, handle, code, data) list, oldest first; consecutive output of one
   process is joined */
value ol_pty_poll(value unit) {
  CAMLparam1(unit);
  CAMLlocal4(list, cell, tup, s);
  struct event *e;
  lock();
  e = q_head;
  q_head = q_tail = NULL;
  q_waking = 0;
  unlock();
  /* build the list back to front */
  struct event *rev = NULL;
  while (e) { struct event *n = e->next; e->next = rev; rev = e; e = n; }
  list = Val_emptylist;
  while (rev) {
    struct event *x = rev;
    rev = rev->next;
    /* join runs of output, newest first here: x comes after rev's head */
    size_t total = x->len;
    struct event *run = rev;
    if (x->kind == EV_DATA)
      while (run && run->kind == EV_DATA && run->h == x->h) { total += run->len; run = run->next; }
    s = caml_alloc_string(total);
    if (x->kind == EV_DATA && run != rev) {
      /* the run, oldest first, is ...rev (reversed): fill from the end */
      size_t at = total - x->len;
      memcpy((char *)Bytes_val(s) + at, x->data, x->len);
      struct event *y = rev;
      while (y != run) {
        at -= y->len;
        memcpy((char *)Bytes_val(s) + at, y->data, y->len);
        struct event *n = y->next;
        event_free(y);
        y = n;
      }
      rev = run;
    } else if (x->len) memcpy(Bytes_val(s), x->data, x->len);
    tup = caml_alloc_tuple(4);
    Store_field(tup, 0, Val_int(x->kind));
    Store_field(tup, 1, Val_int(x->h));
    Store_field(tup, 2, Val_int(x->code));
    Store_field(tup, 3, s);
    cell = caml_alloc(2, 0);
    Store_field(cell, 0, tup);
    Store_field(cell, 1, list);
    list = cell;
    event_free(x);
  }
  CAMLreturn(list);
}

/* ---------- for the self-test (Shim_selftest) ---------- */

/* one event, as a native would push it (its key or ticket through a C int) */
value ol_shim_push(value kind, value h, value data, value code) {
  ol_push_event(Int_val(kind), Int_val(h), String_val(data), caml_string_length(data), Int_val(code));
  return Val_unit;
}

/* [threads] threads at once, each pushing [per] notices (kind 2, its handle
   base + t, code i) and [per] pieces of output (kind 0, handle base + threads
   + t, the bytes "i,"), interleaved; returns at once */
struct burst { int base, t, threads, per; };

#ifdef _WIN32
static DWORD WINAPI burst_thread(LPVOID p)
#else
static void *burst_thread(void *p)
#endif
{
  struct burst *b = p;
  char buf[32];
  for (int i = 0; i < b->per; i++) {
    ol_push_event(EV_NOTICE, b->base + b->t, NULL, 0, i);
    int n = snprintf(buf, sizeof buf, "%d,", i);
    ol_push_event(EV_DATA, b->base + b->threads + b->t, buf, (size_t)n, 0);
  }
  free(b);
#ifdef _WIN32
  return 0;
#else
  return NULL;
#endif
}

value ol_shim_burst(value base, value threads, value per) {
  int n = Int_val(threads);
  for (int t = 0; t < n; t++) {
    struct burst *b = malloc(sizeof *b);
    if (!b) caml_failwith("out of memory");
    b->base = Int_val(base); b->t = t; b->threads = n; b->per = Int_val(per);
#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 0, burst_thread, b, 0, NULL);
    if (!th) caml_failwith("CreateThread");
    CloseHandle(th);
#else
    pthread_t th;
    if (pthread_create(&th, NULL, burst_thread, b) != 0) caml_failwith("pthread_create");
    pthread_detach(th);
#endif
  }
  return Val_unit;
}

/* the self-test's helper, run in a terminal: its output is UTF-8 (a
   console's code page is the OEM one otherwise), and the terminal's size */
value ol_shim_console_utf8(value unit) {
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCP(CP_UTF8);
#endif
  return unit;
}

/* how many handles (file descriptors) the host holds */
value ol_shim_handles(value unit) {
  (void)unit;
  long n = 0;
#ifdef _WIN32
  DWORD c = 0;
  if (GetProcessHandleCount(GetCurrentProcess(), &c)) n = (long)c;
#else
  for (int fd = 0; fd < 65536; fd++)
    if (fcntl(fd, F_GETFD) != -1) n++;
#endif
  return Val_long(n);
}

value ol_shim_term_size(value unit) {
  CAMLparam1(unit);
  CAMLlocal1(r);
  int cols = -1, rows = -1;
#ifdef _WIN32
  CONSOLE_SCREEN_BUFFER_INFO bi;
  HANDLE out = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
  if (out != INVALID_HANDLE_VALUE) {
    if (GetConsoleScreenBufferInfo(out, &bi)) {
      cols = bi.srWindow.Right - bi.srWindow.Left + 1;
      rows = bi.srWindow.Bottom - bi.srWindow.Top + 1;
    }
    CloseHandle(out);
  }
#else
  struct winsize ws;
  if (ioctl(0, TIOCGWINSZ, &ws) == 0) { cols = ws.ws_col; rows = ws.ws_row; }
#endif
  r = caml_alloc_tuple(2);
  Store_field(r, 0, Val_int(cols));
  Store_field(r, 1, Val_int(rows));
  CAMLreturn(r);
}

/* ---------- processes ---------- */

#define MAX_PTY 4096

/* a terminal's size in cells: both OSes keep it in 16 bits (a Windows
   COORD's SHORT, a winsize's unsigned short), and Windows' console host ends
   itself, and the process in it, at 32767 columns; out of 1..9999 it is
   clamped, never wrapped */
#define MAX_CELLS 9999
static int cells(value v) {
  intnat n = Long_val(v);
  return n < 1 ? 1 : n > MAX_CELLS ? MAX_CELLS : (int)n;
}

/* a slot's generations: slot + MAX_PTY * generation stays a C int */
#define MAX_GEN 500000
/* what a process printed and the host has not drawn yet: above this, its
   reader stops reading, and the process waits as it would for a slow
   terminal. It is also how much is still drawn after a ctrl+c. */
#define OUT_CAP (256L * 1024)
/* what waits to be written to a process: more than this is not taken (a
   process that reads nothing would otherwise keep all that is typed or
   pasted at it for ever) */
#define IN_CAP ((size_t)16 * 1024 * 1024)

#ifdef _WIN32
typedef SRWLOCK mtx_t;
#define MTX_INIT SRWLOCK_INIT
static void mtx_lock(mtx_t *m) { AcquireSRWLockExclusive(m); }
static void mtx_unlock(mtx_t *m) { ReleaseSRWLockExclusive(m); }
typedef CONDITION_VARIABLE cnd_t;
#define CND_INIT CONDITION_VARIABLE_INIT
static void cnd_wait(cnd_t *c, mtx_t *m) { SleepConditionVariableSRW(c, m, INFINITE, 0); }
static void cnd_wake(cnd_t *c) { WakeAllConditionVariable(c); }
#else
typedef pthread_mutex_t mtx_t;
#define MTX_INIT PTHREAD_MUTEX_INITIALIZER
static void mtx_lock(mtx_t *m) { pthread_mutex_lock(m); }
static void mtx_unlock(mtx_t *m) { pthread_mutex_unlock(m); }
typedef pthread_cond_t cnd_t;
#define CND_INIT PTHREAD_COND_INITIALIZER
static void cnd_wait(cnd_t *c, mtx_t *m) { pthread_cond_wait(c, m); }
static void cnd_wake(cnd_t *c) { pthread_cond_broadcast(c); }
#endif

/* The table of processes. [pl] guards every slot's bookkeeping (who uses
   it, its threads, its queue of input); [pcond] wakes the writers.

   used: OCaml holds its handle (from spawn to free). threads: the threads
   working for it (reader, writer, and those that close or kill it); each
   says when it ends (thread_done). The slot's descriptors are let go
   (os_release) once OCaml has freed it and its last thread has ended, and
   only then, with no output of it left in the event queue, is the slot used
   again. */
static mtx_t pl = MTX_INIT;
static cnd_t pcond = CND_INIT;

/* a piece of what is to be written to a process */
struct wbuf {
  struct wbuf *next;
  size_t len, off;
  char data[];
};

struct pty {
  int used, gen, handle;
  int threads, freed, held; /* held: its descriptors are still open */
  long queued;              /* bytes of its output in the event queue */
  long behind;              /* bytes of it that the host took and has not drawn (ol_pty_behind) */
  struct wbuf *w_head, *w_tail;
  size_t w_bytes;
  int w_thread, w_stop, w_dropped;
  volatile int gone;        /* it ended: nothing more is written, no signal sent */
#ifdef _WIN32
  void *pc;                 /* its pseudo-console */
  HANDLE in_w, out_r, proc;
  volatile LONG closed;
  SRWLOCK pc_lock;          /* resizing its console, against closing it (all zero bits: unlocked) */
#else
  int fd;
  pid_t pid;
  int killing;              /* a thread is ending it */
#endif
};
static struct pty ptys[MAX_PTY];
static int next_slot = 1;

static void os_release(struct pty *t);

static void release_if_done(struct pty *t) {
  if (t->freed && t->threads == 0 && t->held) {
    t->held = 0;
    os_release(t);
    while (t->w_head) { struct wbuf *b = t->w_head; t->w_head = b->next; free(b); }
    t->w_tail = NULL; t->w_bytes = 0;
  }
}

/* a thread of the slot's ends */
static void thread_done(struct pty *t) {
  mtx_lock(&pl);
  t->threads--;
  release_if_done(t);
  mtx_unlock(&pl);
}

/* a free slot, taken (0: none): its generation is the next one */
static int slot_take(void) {
  int found = 0;
  mtx_lock(&pl);
  for (int k = 0; k < MAX_PTY - 1 && !found; k++) {
    int i = 1 + (next_slot - 1 + k) % (MAX_PTY - 1);
    struct pty *t = &ptys[i];
    if (!t->used && !t->held && t->threads == 0 && t->gen < MAX_GEN && __atomic_load_n(&t->queued, __ATOMIC_SEQ_CST) == 0) {
      int gen = t->gen + 1;
      memset(t, 0, sizeof *t);
      t->gen = gen;
      t->handle = i + MAX_PTY * (gen - 1);
      t->used = 1;
      found = i;
      next_slot = 1 + i % (MAX_PTY - 1);
    }
  }
  mtx_unlock(&pl);
  return found;
}

/* a slot taken and never started: free again (its generation is spent) */
static void slot_drop(struct pty *t) {
  mtx_lock(&pl);
  t->used = 0;
  mtx_unlock(&pl);
}

/* the process a handle of OCaml's names, while OCaml holds it: an int out of
   range, a slot freed since, or another generation of it is none (NULL) */
static struct pty *pty_of(value v) {
  intnat n = Long_val(v);
  if (n <= 0 || n >= (intnat)MAX_PTY * (MAX_GEN + 1)) return NULL;
  struct pty *t = &ptys[n % MAX_PTY];
  return n % MAX_PTY != 0 && t->used && t->handle == (int)n ? t : NULL;
}

/* its reader, before it queues more output: waits while the host is behind */
static void wait_room(struct pty *t) {
  while (__atomic_load_n(&t->queued, __ATOMIC_SEQ_CST) + __atomic_load_n(&t->behind, __ATOMIC_SEQ_CST) > OUT_CAP && !t->freed) nap_ms(2);
}

/* how much of its output the host has taken and not drawn yet */
value ol_pty_behind(value vh, value bytes) {
  struct pty *t = pty_of(vh);
  if (t) __atomic_store_n(&t->behind, Long_val(bytes), __ATOMIC_SEQ_CST);
  return Val_unit;
}

/* The host has more to do, and lets its windows' loop run first: a wake in a
   few milliseconds (at once, it would come before the windows' own events). */
static int again = 0, again_thread = 0;
#ifdef _WIN32
static DWORD WINAPI waker(LPVOID p)
#else
static void *waker(void *p)
#endif
{
  (void)p;
  for (;;) {
    mtx_lock(&pl);
    while (!again) cnd_wait(&pcond, &pl);
    again = 0;
    mtx_unlock(&pl);
    nap_ms(4);
    wake_host();
  }
  return 0;
}

static int os_write(struct pty *t, const char *p, size_t len, size_t *done);

/* its writer: what is queued for the process, in order, until it ends */
#ifdef _WIN32
static DWORD WINAPI writer(LPVOID p)
#else
static void *writer(void *p)
#endif
{
  struct pty *t = p;
  mtx_lock(&pl);
  for (;;) {
    while (!t->w_head && !t->w_stop) cnd_wait(&pcond, &pl);
    if (t->w_stop) break;
    struct wbuf *b = t->w_head;
    mtx_unlock(&pl);
    size_t n = 0;
    int ok = os_write(t, b->data + b->off, b->len - b->off, &n);
    mtx_lock(&pl);
    b->off += n;
    t->w_bytes -= n;
    if (b->off == b->len) {
      t->w_head = b->next;
      if (!t->w_head) t->w_tail = NULL;
      free(b);
    }
    if (!ok) t->w_stop = 1; /* it reads no more (it ended, or its terminal closed) */
  }
  t->threads--;
  release_if_done(t);
  mtx_unlock(&pl);
  return 0;
}

static int start_thread(struct pty *t,
#ifdef _WIN32
                        LPTHREAD_START_ROUTINE f
#else
                        void *(*f)(void *)
#endif
                        ) {
#ifdef _WIN32
  HANDLE th = CreateThread(NULL, 0, f, t, 0, NULL);
  if (!th) return 0;
  CloseHandle(th);
  return 1;
#else
  pthread_t th;
  if (pthread_create(&th, NULL, f, t) != 0) return 0;
  pthread_detach(th);
  return 1;
#endif
}

value ol_wake_again(value unit) {
  int now = 0;
  mtx_lock(&pl);
  if (!again_thread) again_thread = start_thread(NULL, waker);
  if (again_thread) { again = 1; cnd_wake(&pcond); } else now = 1;
  mtx_unlock(&pl);
  if (now) wake_host();
  return unit;
}

/* Queues the text for the process and returns at once: the host's main
   thread never waits for a process to read. */
value ol_pty_write(value vh, value data) {
  struct pty *t = pty_of(vh);
  size_t len = caml_string_length(data);
  if (!t || t->gone || len == 0) return Val_unit;
  struct wbuf *b = malloc(sizeof *b + len);
  if (!b) return Val_unit;
  b->next = NULL; b->len = len; b->off = 0;
  memcpy(b->data, String_val(data), len);
  mtx_lock(&pl);
  if (t->w_stop || t->w_bytes + len > IN_CAP) {
    if (!t->w_stop && !t->w_dropped) {
      t->w_dropped = 1;
      fprintf(stderr, "ol-desktop: a process is not reading what is written to it: more than %u MB waiting, the rest is left out\n",
              (unsigned)(IN_CAP >> 20));
    }
    mtx_unlock(&pl);
    free(b);
    return Val_unit;
  }
  if (!t->w_thread) {
    t->threads++;
    if (start_thread(t, writer)) t->w_thread = 1;
    else {
      t->threads--;
      mtx_unlock(&pl);
      free(b);
      return Val_unit;
    }
  }
  if (t->w_tail) t->w_tail->next = b; else t->w_head = b;
  t->w_tail = b;
  t->w_bytes += len;
  cnd_wake(&pcond);
  mtx_unlock(&pl);
  return Val_unit;
}

/* after its exit event: OCaml lets the handle go */
value ol_pty_free(value vh) {
  struct pty *t = pty_of(vh);
  if (!t) return Val_unit;
  mtx_lock(&pl);
  t->used = 0;
  t->freed = 1;
  t->w_stop = 1;
  cnd_wake(&pcond);
  release_if_done(t);
  mtx_unlock(&pl);
  return Val_unit;
}

/* the strings a process is started with go to the OS as C strings: one with
   a NUL byte in it would be cut there (and run something else) */
static void c_safe(value s, const char *what) {
  if (!caml_string_is_c_safe(s)) {
    char msg[96];
    snprintf(msg, sizeof msg, "the %s has a NUL byte in it", what);
    caml_failwith(msg);
  }
}
static void c_safe_all(value cmd, value cwd, value extra) {
  c_safe(cmd, "command");
  c_safe(cwd, "folder");
  for (value l = extra; l != Val_emptylist; l = Field(l, 1)) c_safe(Field(l, 0), "environment");
}

#ifdef _WIN32

typedef void *ol_hpcon;
typedef HRESULT(WINAPI *create_pc_t)(COORD, HANDLE, HANDLE, DWORD, ol_hpcon *);
typedef HRESULT(WINAPI *resize_pc_t)(ol_hpcon, COORD);
typedef void(WINAPI *close_pc_t)(ol_hpcon);
static create_pc_t create_pc;
static resize_pc_t resize_pc;
static close_pc_t close_pc;

static void close_console(struct pty *t) {
  AcquireSRWLockExclusive(&t->pc_lock);
  if (InterlockedExchange(&t->closed, 1) == 0) close_pc(t->pc);
  ReleaseSRWLockExclusive(&t->pc_lock);
}

/* the slot's handles, once OCaml has freed it and its threads have ended
   (they are the only ones that read them) */
static void os_release(struct pty *t) {
  CloseHandle(t->in_w);
  CloseHandle(t->out_r);
  CloseHandle(t->proc);
}

/* one write to the process; 0 when it takes no more */
static int os_write(struct pty *t, const char *p, size_t len, size_t *done) {
  DWORD n = 0;
  BOOL ok = WriteFile(t->in_w, p, (DWORD)(len > 65536 ? 65536 : len), &n, NULL);
  *done = n;
  return ok && n > 0;
}

/* the console stays open after its process exits until it is closed, and
   only then does the output pipe end: closing it once the process is gone
   lets the reader drain the last output and see the end */
static DWORD WINAPI waiter(LPVOID p) {
  struct pty *t = p;
  WaitForSingleObject(t->proc, INFINITE);
  close_console(t);
  thread_done(t);
  return 0;
}

static DWORD WINAPI reader(LPVOID p) {
  struct pty *t = p;
  int h = t->handle;
  char buf[16384];
  DWORD n;
  while (ReadFile(t->out_r, buf, sizeof buf, &n, NULL) && n > 0) {
    wait_room(t);
    push_event(EV_DATA, h, buf, n, 0, &t->queued);
  }
  DWORD code = 0;
  WaitForSingleObject(t->proc, INFINITE);
  GetExitCodeProcess(t->proc, &code);
  /* nothing more is written to it: its writer ends */
  mtx_lock(&pl);
  t->gone = 1;
  t->w_stop = 1;
  cnd_wake(&pcond);
  mtx_unlock(&pl);
  CancelIoEx(t->in_w, NULL);
  ol_push_event(EV_EXIT, h, NULL, 0, (int)code);
  thread_done(t);
  return 0;
}

static DWORD WINAPI closer(LPVOID p) {
  close_console(p);
  thread_done(p);
  return 0;
}

static wchar_t *wide(const char *s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
  wchar_t *w = malloc(sizeof(wchar_t) * (n > 0 ? n : 1));
  if (!w) return NULL;
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n); else w[0] = 0;
  return w;
}

/* A command's program is looked up on PATH, not in the folder the host was
   started in: Windows would look there first (CreateProcess), and a program
   someone put there would run in place of the one named. The variable that
   says so is the host's own: it changes how cmd.exe finds programs, so the
   processes do not get it (env_block) unless the user had set it. */
#define NO_CWD L"NoDefaultCurrentDirectoryInExePath"
static int no_cwd_ours = 0;
static void no_cwd_lookup(void) {
  static int done = 0;
  if (done) return;
  done = 1;
  if (GetEnvironmentVariableW(NO_CWD, NULL, 0) == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
    no_cwd_ours = SetEnvironmentVariableW(NO_CWD, L"1") != 0;
}

/* the parent's environment, without the variables [extra] sets, then
   [extra]; NULL when there is no memory for it */
static wchar_t *env_block(value extra) {
  no_cwd_lookup();
  wchar_t *base = GetEnvironmentStringsW();
  if (!base) return NULL;
  size_t cap = 4096, len = 0;
  wchar_t *out = malloc(cap * sizeof(wchar_t));
  int failed = !out;
  #define PUT(str, n) do { \
      while (!failed && len + (n) + 2 > cap) { \
        wchar_t *grown = realloc(out, 2 * cap * sizeof(wchar_t)); \
        if (grown) { out = grown; cap *= 2; } else failed = 1; \
      } \
      if (!failed) { memcpy(out + len, (str), (n) * sizeof(wchar_t)); len += (n); out[len++] = 0; } \
    } while (0)
  for (wchar_t *e = base; *e && !failed; e += wcslen(e) + 1) {
    int skip = no_cwd_ours && _wcsnicmp(e, NO_CWD L"=", wcslen(NO_CWD) + 1) == 0;
    for (value l = extra; l != Val_emptylist; l = Field(l, 1)) {
      wchar_t *x = wide(String_val(Field(l, 0)));
      if (!x) { failed = 1; break; }
      wchar_t *eq = wcschr(x, L'=');
      size_t k = eq ? (size_t)(eq - x) + 1 : wcslen(x);
      if (_wcsnicmp(e, x, k) == 0) skip = 1;
      free(x);
    }
    if (!skip) PUT(e, wcslen(e));
  }
  for (value l = extra; l != Val_emptylist && !failed; l = Field(l, 1)) {
    wchar_t *x = wide(String_val(Field(l, 0)));
    if (!x) { failed = 1; break; }
    PUT(x, wcslen(x));
    free(x);
  }
  #undef PUT
  FreeEnvironmentStringsW(base);
  if (failed) { free(out); return NULL; }
  out[len++] = 0;
  return out;
}

value ol_pty_spawn(value cmd, value cwd, value extra, value cols, value rows) {
  CAMLparam5(cmd, cwd, extra, cols, rows);
  c_safe_all(cmd, cwd, extra);
  if (!create_pc) {
    HMODULE k = GetModuleHandleW(L"kernel32.dll");
    create_pc = (create_pc_t)(void *)GetProcAddress(k, "CreatePseudoConsole");
    resize_pc = (resize_pc_t)(void *)GetProcAddress(k, "ResizePseudoConsole");
    close_pc = (close_pc_t)(void *)GetProcAddress(k, "ClosePseudoConsole");
    if (!create_pc || !resize_pc || !close_pc) caml_failwith("this Windows has no pseudo-consoles (ConPTY needs Windows 10 1809 or later)");
  }
  /* everything that can fail is done, and undone on failure, before the
     slot is anyone's: a start that fails leaves no pipe or console behind */
  const char *why = NULL;
  DWORD err = 0;
  HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
  ol_hpcon con = NULL;
  LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
  int attrs_ready = 0;
  wchar_t *wcmd = NULL, *wcwd = NULL, *env = NULL;
  PROCESS_INFORMATION pi;
  memset(&pi, 0, sizeof pi);
  int slot = slot_take();
  if (!slot) caml_failwith("too many processes");
  struct pty *t = &ptys[slot];
  COORD size = { (SHORT)cells(cols), (SHORT)cells(rows) };
  SIZE_T bytes = 0;
  if (!CreatePipe(&in_r, &in_w, NULL, 0) || !CreatePipe(&out_r, &out_w, NULL, 0)) why = "CreatePipe";
  else if (FAILED(create_pc(size, in_r, out_w, 0, &con))) { con = NULL; why = "CreatePseudoConsole"; }
  else {
    InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
    attrs = malloc(bytes);
    wcmd = wide(String_val(cmd));
    wcwd = caml_string_length(cwd) ? wide(String_val(cwd)) : NULL;
    env = env_block(extra);
    if (!attrs || !wcmd || (caml_string_length(cwd) && !wcwd) || !env) why = "out of memory";
    else if (!InitializeProcThreadAttributeList(attrs, 1, 0, &bytes)) why = "InitializeProcThreadAttributeList";
    else {
      attrs_ready = 1;
      STARTUPINFOEXW si;
      memset(&si, 0, sizeof si);
      si.StartupInfo.cb = sizeof si;
      /* no inherited standard handles: with the host's own redirected (a
         pipe, a file), the child would write there instead of to the console */
      si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
      si.lpAttributeList = attrs;
      if (!UpdateProcThreadAttribute(attrs, 0, 0x00020016 /* PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE */, con, sizeof con, NULL, NULL))
        why = "UpdateProcThreadAttribute";
      else if (!CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, env, wcwd,
                               &si.StartupInfo, &pi)) {
        err = GetLastError();
        why = "could not start the process";
      }
    }
  }
  if (attrs_ready) DeleteProcThreadAttributeList(attrs);
  free(attrs); free(wcmd); free(wcwd); free(env);
  if (in_r) CloseHandle(in_r);
  if (out_w) CloseHandle(out_w);
  if (why) {
    if (con) close_pc(con);
    if (in_w) CloseHandle(in_w);
    if (out_r) CloseHandle(out_r);
    slot_drop(t);
    char msg[128];
    if (err) snprintf(msg, sizeof msg, "%s (Windows error %lu)", why, (unsigned long)err);
    else snprintf(msg, sizeof msg, "%s", why);
    caml_failwith(msg);
  }
  CloseHandle(pi.hThread);
  mtx_lock(&pl);
  t->pc = con; t->in_w = in_w; t->out_r = out_r; t->proc = pi.hProcess;
  t->held = 1;
  t->threads = 2;
  mtx_unlock(&pl);
  int h = t->handle;
  if (!start_thread(t, reader)) {
    /* nothing would read it, or report its end: it ends here, and is no one's */
    TerminateProcess(pi.hProcess, 1);
    close_console(t);
    mtx_lock(&pl);
    t->threads = 0; t->used = 0; t->freed = 1;
    release_if_done(t);
    mtx_unlock(&pl);
    caml_failwith("could not start a thread for the terminal");
  }
  if (!start_thread(t, waiter)) thread_done(t); /* (the reader still sees its end once it is killed) */
  CAMLreturn(Val_int(h));
}

value ol_pty_resize(value vh, value cols, value rows) {
  struct pty *t = pty_of(vh);
  if (!t) return Val_unit;
  COORD size = { (SHORT)cells(cols), (SHORT)cells(rows) };
  /* (held by another: it is being closed, which can wait for the host to
     read what is left, so the host does not wait for it) */
  if (!TryAcquireSRWLockShared(&t->pc_lock)) return Val_unit;
  if (!t->closed && t->pc) resize_pc(t->pc, size);
  ReleaseSRWLockShared(&t->pc_lock);
  return Val_unit;
}

/* Closing the console ends every process attached to it (Windows sends them
   its close event and, a few seconds later, ends those still there); on its
   own thread, since it can wait for the reader to drain. A program started
   from the terminal that has left its console (an editor, a browser) is not
   the terminal's, and stays: no job object ties it to the tab. */
value ol_pty_kill(value vh) {
  struct pty *t = pty_of(vh);
  if (!t) return Val_unit;
  __atomic_store_n(&t->behind, 0, __ATOMIC_SEQ_CST); /* no one draws it any more */
  mtx_lock(&pl);
  t->threads++;
  mtx_unlock(&pl);
  if (!start_thread(t, closer)) thread_done(t);
  return Val_unit;
}

/* The app is quitting: every terminal's console is closed with the host's
   own handles when the process ends, which ends what is attached to it. */
value ol_pty_kill_all(value unit) { return unit; }

/* ---------- commands run to completion (exec) ----------

   No terminal: the command's standard output and error go to one pipe, read
   to the end (at most EXEC_MAX bytes kept), and its exit comes back as one
   event with everything it printed. Its standard input is the text given
   (none: empty). Jobs are numbered apart from terminals. */

#define EXEC_MAX (4 * 1024 * 1024)
static volatile LONG next_job = 1;

struct job { int h; HANDLE out_r, proc; };
struct feed { HANDLE w; char *data; size_t len; };

static DWORD WINAPI job_feeder(LPVOID p) {
  struct feed *f = p;
  const char *q = f->data;
  size_t left = f->len;
  DWORD n;
  while (left > 0 && WriteFile(f->w, q, (DWORD)(left > 65536 ? 65536 : left), &n, NULL) && n > 0) { q += n; left -= n; }
  CloseHandle(f->w);
  free(f->data); free(f);
  return 0;
}

static DWORD WINAPI job_reader(LPVOID p) {
  struct job *j = p;
  size_t cap = 4096, len = 0;
  char *buf = malloc(cap);
  char tmp[8192];
  DWORD n;
  while (ReadFile(j->out_r, tmp, sizeof tmp, &n, NULL) && n > 0) {
    if (len + n > EXEC_MAX) n = (DWORD)(EXEC_MAX > len ? EXEC_MAX - len : 0);
    if (buf && len + n > cap) {
      while (len + n > cap) cap *= 2;
      char *b = realloc(buf, cap);
      if (!b) { free(buf); buf = NULL; }
      else buf = b;
    }
    if (buf) { memcpy(buf + len, tmp, n); len += n; }
  }
  DWORD code = 0;
  WaitForSingleObject(j->proc, INFINITE);
  GetExitCodeProcess(j->proc, &code);
  CloseHandle(j->proc); CloseHandle(j->out_r);
  ol_push_event(EV_EXEC, j->h, buf, buf ? len : 0, (int)code);
  free(buf); free(j);
  return 0;
}

/* Starting a process costs 10 to 40 ms on Windows (more with a virus
   scanner), and an app asks for dozens at once (a git status for each
   worktree): the main thread only prepares the job (pipes, strings) and a
   thread of its own starts the process and then reads it. A command that
   cannot start comes back as its exit event: code -1 and the reason, as
   exec_done documents. */
struct launch {
  struct job *j;
  HANDLE out_w, in_r, in_w, nul, std_in;
  wchar_t *wcmd, *wcwd, *env;
  char *input; size_t ilen;
};

/* one start at a time: many at once only fight the app's own thread for the
   processor, and each takes as long */
static SRWLOCK launch_lock = SRWLOCK_INIT;

static DWORD WINAPI job_launcher(LPVOID p) {
  struct launch *l = p;
  STARTUPINFOEXW si;
  memset(&si, 0, sizeof si);
  si.StartupInfo.cb = sizeof si;
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = l->std_in; si.StartupInfo.hStdOutput = l->out_w; si.StartupInfo.hStdError = l->out_w;
  /* the command inherits its standard handles and nothing else: every other
     inheritable handle of the host (another job's pipe, the command line's
     sockets, a library's) would otherwise go to it too, and keep a pipe or
     a connection open while it runs */
  HANDLE inherit[2] = { l->out_w, l->std_in };
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
  si.lpAttributeList = malloc(bytes);
  PROCESS_INFORMATION pi;
  BOOL ok = FALSE;
  DWORD err = ERROR_NOT_ENOUGH_MEMORY;
  /* without the list of handles it would inherit them all: not started */
  if (si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes)) {
    if (UpdateProcThreadAttribute(si.lpAttributeList, 0, 0x00020002 /* PROC_THREAD_ATTRIBUTE_HANDLE_LIST */, inherit,
                                  (l->std_in != INVALID_HANDLE_VALUE ? 2 : 1) * sizeof(HANDLE), NULL, NULL)) {
      AcquireSRWLockExclusive(&launch_lock);
      ok = CreateProcessW(NULL, l->wcmd, NULL, NULL, TRUE,
                          CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, l->env, l->wcwd,
                          &si.StartupInfo, &pi);
      err = GetLastError();
      ReleaseSRWLockExclusive(&launch_lock);
    } else err = GetLastError();
    DeleteProcThreadAttributeList(si.lpAttributeList);
  }
  free(si.lpAttributeList);
  free(l->wcmd); free(l->wcwd); free(l->env);
  CloseHandle(l->out_w);
  if (l->nul != INVALID_HANDLE_VALUE) CloseHandle(l->nul);
  if (l->in_r) CloseHandle(l->in_r);
  struct job *j = l->j;
  if (!ok) {
    CloseHandle(j->out_r);
    if (l->in_w) CloseHandle(l->in_w);
    char msg[128];
    snprintf(msg, sizeof msg, "could not start the command (Windows error %lu)", (unsigned long)err);
    ol_push_event(EV_EXEC, j->h, msg, strlen(msg), -1);
    free(l->input); free(j); free(l);
    return 0;
  }
  CloseHandle(pi.hThread);
  if (l->in_w) {
    struct feed *f = malloc(sizeof *f);
    HANDLE fth = NULL;
    if (f) {
      f->w = l->in_w; f->len = l->ilen; f->data = l->input;
      fth = CreateThread(NULL, 0, job_feeder, f, 0, NULL);
    }
    if (fth) CloseHandle(fth);
    else {
      /* no one to feed it: its input ends at once */
      CloseHandle(l->in_w);
      free(l->input); free(f);
    }
  } else free(l->input);
  j->proc = pi.hProcess;
  free(l);
  return job_reader(j);   /* this thread is the job's reader */
}

value ol_exec_spawn(value cmd, value cwd, value extra, value input) {
  CAMLparam4(cmd, cwd, extra, input);
  c_safe_all(cmd, cwd, extra);
  SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
  HANDLE out_r, out_w, in_r = NULL, in_w = NULL;
  if (!CreatePipe(&out_r, &out_w, &sa, 0)) caml_failwith("CreatePipe");
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  size_t ilen = caml_string_length(input);
  HANDLE nul = INVALID_HANDLE_VALUE;
  if (ilen > 0) {
    if (!CreatePipe(&in_r, &in_w, &sa, 0)) {
      CloseHandle(out_r); CloseHandle(out_w);
      caml_failwith("CreatePipe");
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  } else
    nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
  struct launch *l = calloc(1, sizeof *l);
  struct job *j = malloc(sizeof *j);
  if (l) {
    l->out_w = out_w; l->in_r = in_r; l->in_w = in_w; l->nul = nul;
    l->std_in = ilen > 0 ? in_r : nul;
    l->wcmd = wide(String_val(cmd));
    l->wcwd = caml_string_length(cwd) ? wide(String_val(cwd)) : NULL;
    l->env = env_block(extra);
    l->ilen = ilen;
    l->input = ilen ? malloc(ilen) : NULL;
  }
  HANDLE th = NULL;
  int h = 0;
  if (l && j && l->wcmd && l->env && (!caml_string_length(cwd) || l->wcwd) && (!ilen || l->input)) {
    if (ilen) memcpy(l->input, String_val(input), ilen);
    j->h = h = (int)InterlockedIncrement(&next_job);
    j->out_r = out_r; j->proc = NULL;
    l->j = j;
    th = CreateThread(NULL, 0, job_launcher, l, 0, NULL);
  }
  if (!th) {
    /* nothing was started: every handle and piece of memory made for it goes */
    CloseHandle(out_r); CloseHandle(out_w);
    if (in_r) CloseHandle(in_r);
    if (in_w) CloseHandle(in_w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (l) { free(l->wcmd); free(l->wcwd); free(l->env); free(l->input); }
    free(l); free(j);
    caml_failwith("could not start the command (no memory, or no thread)");
  }
  CloseHandle(th);
  CAMLreturn(Val_int(h));
}

#else /* ---------- POSIX ---------- */

extern char **environ;

/* how a process ended: its exit status, 128 + the signal that ended it, or
   -1 (it could not be waited for) */
static int reap(pid_t pid) {
  int st = 0;
  pid_t r;
  while ((r = waitpid(pid, &st, 0)) < 0 && errno == EINTR) {}
  if (r != pid) return -1;
  return WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
}

static size_t name_len(const char *e) {
  const char *q = strchr(e, '=');
  return q ? (size_t)(q - e) : strlen(e);
}

/* A child's environment, built before fork: the host's, without the
   variables [extra] sets, then [extra]. (The child of a process with threads
   may make only async-signal-safe calls until it execs; putenv may
   allocate, and a lock another thread held at the fork is never let go.) */
static char **child_env(value extra) {
  size_t n = 0, k = 0, m = 0;
  for (char **e = environ; *e; e++) n++;
  for (value l = extra; l != Val_emptylist; l = Field(l, 1)) k++;
  char **out = calloc(n + k + 1, sizeof *out);
  if (!out) caml_failwith("out of memory");
  for (char **e = environ; *e; e++) {
    size_t len = name_len(*e);
    int skip = 0;
    for (value l = extra; l != Val_emptylist; l = Field(l, 1)) {
      const char *x = String_val(Field(l, 0));
      if (name_len(x) == len && strncmp(x, *e, len) == 0) skip = 1;
    }
    if (!skip && !(out[m++] = strdup(*e))) { m--; goto nomem; }
  }
  for (value l = extra; l != Val_emptylist; l = Field(l, 1))
    if (!(out[m++] = strdup(String_val(Field(l, 0))))) { m--; goto nomem; }
  out[m] = NULL;
  return out;
nomem:
  out[m] = NULL;
  for (char **e = out; *e; e++) free(*e);
  free(out);
  caml_failwith("out of memory");
}

static void free_env(char **env) {
  for (char **e = env; *e; e++) free(*e);
  free(env);
}

/* the host's own ends of pipes and terminals go to no child */
static void cloexec(int fd) { fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC); }
static int pipe_cloexec(int p[2]) {
#ifdef __linux__
  return pipe2(p, O_CLOEXEC); /* at once: a dialog's popen may fork on another thread */
#else
  if (pipe(p) != 0) return -1;
  cloexec(p[0]); cloexec(p[1]);
  return 0;
#endif
}

/* ol_pty_kill against the reader's reaping */
static pthread_mutex_t kill_lock = PTHREAD_MUTEX_INITIALIZER;

/* the slot's terminal, once OCaml has freed it and its threads have ended */
static void os_release(struct pty *t) { close(t->fd); }

/* One write to the process; 0 when it takes no more. The terminal does not
   block (O_NONBLOCK): a process that reads nothing is waited for a tenth of
   a second at a time, so the writer sees its process end, or be freed. */
static int os_write(struct pty *t, const char *p, size_t len, size_t *done) {
  *done = 0;
  while (!t->gone && !t->w_stop) {
    ssize_t n = write(t->fd, p, len > 65536 ? 65536 : len);
    if (n > 0) { *done = (size_t)n; return 1; }
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return 0;
    struct pollfd pf = { t->fd, POLLOUT, 0 };
    if (poll(&pf, 1, 100) != 0 && !(pf.revents & POLLOUT)) nap_ms(10); /* (it cannot tell: not a busy loop) */
  }
  return 0;
}

/* one read of the terminal, waiting for it: 0 at its end */
static ssize_t read_wait(int fd, char *buf, size_t cap) {
#ifdef __APPLE__
  const int wait = 100; /* its poll may not speak for terminals: looked at again all the same */
#else
  const int wait = -1;
#endif
  for (;;) {
    ssize_t n = read(fd, buf, cap);
    if (n >= 0) return n;
    if (errno == EINTR) continue;
    if (errno != EAGAIN && errno != EWOULDBLOCK) return 0; /* EIO once the last process holding the terminal is gone */
    struct pollfd pf = { fd, POLLIN, 0 };
    if (poll(&pf, 1, wait) != 0 && !(pf.revents & (POLLIN | POLLHUP | POLLERR))) nap_ms(10);
  }
}

/* What a process prints comes in pieces as small as it writes them (a
   shell's prompt: dozens), and the host draws its terminal after each event.
   So a piece waits up to 3 ms for the next, and they go as one (as Windows'
   console host does). */
static void *reader(void *p) {
  struct pty *t = p;
  int h = t->handle;
  static const size_t cap = 65536;
  char *buf;
  while (!(buf = malloc(cap))) nap_ms(20);
  for (;;) {
    ssize_t n = read_wait(t->fd, buf, cap);
    if (n <= 0) break;
    size_t len = (size_t)n;
    struct pollfd pf = { t->fd, POLLIN, 0 };
    while (len < cap && poll(&pf, 1, 3) > 0 && (pf.revents & POLLIN)) {
      ssize_t m = read(t->fd, buf + len, cap - len);
      if (m < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
      if (m <= 0) break;
      len += (size_t)m;
    }
    wait_room(t);
    push_event(EV_DATA, h, buf, len, 0, &t->queued);
  }
  free(buf);
  /* ended, not yet reaped: from here ol_pty_kill sends nothing (once it is
     reaped its pid, and so its group's, may be another process's) */
  siginfo_t si;
  while (waitid(P_PID, t->pid, &si, WEXITED | WNOWAIT) != 0 && errno == EINTR) {}
  pthread_mutex_lock(&kill_lock);
  t->gone = 1;
  pthread_mutex_unlock(&kill_lock);
  /* nothing more is written to it: its writer ends */
  mtx_lock(&pl);
  t->w_stop = 1;
  cnd_wake(&pcond);
  mtx_unlock(&pl);
  ol_push_event(EV_EXIT, h, NULL, 0, reap(t->pid));
  thread_done(t);
  return NULL;
}

value ol_pty_spawn(value cmd, value cwd, value extra, value cols, value rows) {
  CAMLparam5(cmd, cwd, extra, cols, rows);
  c_safe_all(cmd, cwd, extra);
  /* everything the child needs, made before fork */
  char *c = strdup(String_val(cmd));
  char *d = strdup(String_val(cwd));
  if (!c || !d) { free(c); free(d); caml_failwith("out of memory"); }
  char **env = child_env(extra);
  int slot = slot_take();
  if (!slot) { free(c); free(d); free_env(env); caml_failwith("too many processes"); }
  struct pty *t = &ptys[slot];
  char *argv[] = { "sh", "-c", c, NULL };
  struct winsize ws = { (unsigned short)cells(rows), (unsigned short)cells(cols), 0, 0 };
  int fd;
  pid_t pid = forkpty(&fd, NULL, NULL, &ws);
  if (pid == 0) {
    if (d[0]) (void)chdir(d);
    signal(SIGPIPE, SIG_DFL);
    execve("/bin/sh", argv, env);
    _exit(127);
  }
  free(c); free(d); free_env(env);
  if (pid < 0) { slot_drop(t); caml_failwith("forkpty failed"); }
  /* no later child (another terminal, a command) holds this terminal open */
  cloexec(fd);
  /* neither its reader nor its writer ever waits in a read or write: both
     wait in poll, where they see the process end */
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
  mtx_lock(&pl);
  t->fd = fd; t->pid = pid;
  t->held = 1;
  t->threads = 1;
  mtx_unlock(&pl);
  int h = t->handle;
  if (!start_thread(t, reader)) {
    /* nothing would read it, or report its end: it ends here, and is no one's */
    kill(-pid, SIGKILL);
    reap(pid);
    mtx_lock(&pl);
    t->threads = 0; t->used = 0; t->freed = 1;
    release_if_done(t);
    mtx_unlock(&pl);
    caml_failwith("could not start a thread for the terminal");
  }
  CAMLreturn(Val_int(h));
}

value ol_pty_resize(value vh, value cols, value rows) {
  struct pty *t = pty_of(vh);
  if (!t || t->gone) return Val_unit;
  struct winsize ws = { (unsigned short)cells(rows), (unsigned short)cells(cols), 0, 0 };
  ioctl(t->fd, TIOCSWINSZ, &ws);
  return Val_unit;
}

/* how long a process asked to end (SIGHUP) has before it is ended (SIGKILL) */
#define KILL_GRACE_MS 2000

/* after the hang-up: what is still there of its group is ended. Never once
   it is reaped (its pid may be another's by then): under kill_lock, as the
   reader's own note that it is gone. */
static void *killer(void *p) {
  struct pty *t = p;
  for (int waited = 0; waited < KILL_GRACE_MS && !t->gone; waited += 50) nap_ms(50);
  pthread_mutex_lock(&kill_lock);
  if (!t->gone) kill(-t->pid, SIGKILL);
  pthread_mutex_unlock(&kill_lock);
  mtx_lock(&pl);
  t->killing = 0;
  mtx_unlock(&pl);
  thread_done(t);
  return NULL;
}

/* The child leads its own session (forkpty): its whole group is hung up,
   and what ignores that is ended two seconds later. (A process that has
   left the group, as a daemon does, is not the terminal's, and stays.) */
value ol_pty_kill(value vh) {
  struct pty *t = pty_of(vh);
  if (!t) return Val_unit;
  __atomic_store_n(&t->behind, 0, __ATOMIC_SEQ_CST); /* no one draws it any more */
  int sent = 0;
  pthread_mutex_lock(&kill_lock);
  if (!t->gone) { kill(-t->pid, SIGHUP); sent = 1; }
  pthread_mutex_unlock(&kill_lock);
  if (!sent) return Val_unit;
  mtx_lock(&pl);
  int start = !t->killing;
  if (start) { t->killing = 1; t->threads++; }
  mtx_unlock(&pl);
  if (start && !start_thread(t, killer)) {
    mtx_lock(&pl);
    t->killing = 0;
    mtx_unlock(&pl);
    thread_done(t);
  }
  return Val_unit;
}

/* Ends every process still there, at once (the app is quitting, and no
   thread of it will be there two seconds from now to do it). */
value ol_pty_kill_all(value unit) {
  pthread_mutex_lock(&kill_lock);
  for (int i = 1; i < MAX_PTY; i++) {
    struct pty *t = &ptys[i];
    if (t->held && !t->gone && t->pid > 0) { kill(-t->pid, SIGHUP); kill(-t->pid, SIGKILL); }
  }
  pthread_mutex_unlock(&kill_lock);
  return unit;
}

/* ---------- commands run to completion (exec), as on Windows ---------- */

#define EXEC_MAX (4 * 1024 * 1024)
static int next_job = 1;
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;

struct job { int h, fd; pid_t pid; };

static void *job_reader(void *p) {
  struct job *j = p;
  size_t cap = 4096, len = 0;
  char *buf = malloc(cap);
  char tmp[8192];
  for (;;) {
    ssize_t n = read(j->fd, tmp, sizeof tmp);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    size_t k = (size_t)n;
    if (len + k > EXEC_MAX) k = EXEC_MAX > len ? EXEC_MAX - len : 0;
    if (buf && len + k > cap) {
      while (len + k > cap) cap *= 2;
      char *b = realloc(buf, cap);
      if (!b) { free(buf); buf = NULL; }
      else buf = b;
    }
    if (buf) { memcpy(buf + len, tmp, k); len += k; }
  }
  close(j->fd);
  int code = reap(j->pid);
  ol_push_event(EV_EXEC, j->h, buf, buf ? len : 0, code);
  free(buf); free(j);
  return NULL;
}

struct feed { int fd; char *data; size_t len; };

/* A command that exits without reading all its input: the write fails with
   EPIPE rather than SIGPIPE ending the host. Linux directs the signal to
   this blocked thread; macOS needs F_SETNOSIGPIPE on the input pipe below. */
static void *job_feeder(void *p) {
  struct feed *f = p;
  sigset_t pipe_sig;
  sigemptyset(&pipe_sig);
  sigaddset(&pipe_sig, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &pipe_sig, NULL);
  size_t off = 0;
  while (off < f->len) {
    ssize_t n = write(f->fd, f->data + off, f->len - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    off += (size_t)n;
  }
  close(f->fd);
  free(f->data); free(f);
  return NULL;
}

value ol_exec_spawn(value cmd, value cwd, value extra, value input) {
  CAMLparam4(cmd, cwd, extra, input);
  c_safe_all(cmd, cwd, extra);
  size_t ilen = caml_string_length(input);
  int ins[2] = { -1, -1 }, fds[2];
  if (ilen > 0 && pipe_cloexec(ins) != 0) caml_failwith("pipe failed");
#ifdef F_SETNOSIGPIPE
  /* Darwin may deliver a pipe's SIGPIPE to another thread in the process.
     Suppress it on this writer without changing the host's signal handlers
     or the behavior of child processes' stdout/stderr. */
  if (ilen > 0 && fcntl(ins[1], F_SETNOSIGPIPE, 1) < 0) {
    close(ins[0]); close(ins[1]);
    caml_failwith("cannot suppress input pipe SIGPIPE");
  }
#endif
  if (pipe_cloexec(fds) != 0) {
    if (ilen > 0) { close(ins[0]); close(ins[1]); }
    caml_failwith("pipe failed");
  }
  char *c = strdup(String_val(cmd));
  char *d = strdup(String_val(cwd));
  if (!c || !d) {
    free(c); free(d);
    close(fds[0]); close(fds[1]);
    if (ilen > 0) { close(ins[0]); close(ins[1]); }
    caml_failwith("out of memory");
  }
  char **env = child_env(extra);
  char *argv[] = { "sh", "-c", c, NULL };
  pid_t pid = fork();
  if (pid == 0) {
    /* dup2 leaves the new descriptors open across exec; every other of the
       host's is close-on-exec */
    if (ilen > 0) dup2(ins[0], 0);
    else { int nul = open("/dev/null", O_RDONLY); if (nul >= 0) dup2(nul, 0); }
    dup2(fds[1], 1); dup2(fds[1], 2);
    if (d[0]) (void)chdir(d);
    signal(SIGPIPE, SIG_DFL);
    execve("/bin/sh", argv, env);
    _exit(127);
  }
  free(c); free(d); free_env(env);
  close(fds[1]);
  if (ilen > 0) close(ins[0]);
  if (pid < 0) {
    close(fds[0]);
    if (ilen > 0) close(ins[1]);
    caml_failwith("fork failed");
  }
  if (ilen > 0) {
    struct feed *f = malloc(sizeof *f);
    char *data = malloc(ilen);
    pthread_t th;
    if (f && data) {
      memcpy(data, String_val(input), ilen);
      f->fd = ins[1]; f->len = ilen; f->data = data;
    }
    if (!f || !data || pthread_create(&th, NULL, job_feeder, f) != 0) { close(ins[1]); free(data); free(f); }
    else pthread_detach(th);
  }
  pthread_mutex_lock(&job_lock);
  int h = next_job++;
  pthread_mutex_unlock(&job_lock);
  struct job *j = malloc(sizeof *j);
  pthread_t th;
  int started = 0;
  if (j) {
    j->h = h; j->fd = fds[0]; j->pid = pid;
    started = pthread_create(&th, NULL, job_reader, j) == 0;
  }
  if (started) pthread_detach(th);
  else {
    /* nothing would read it: it ends, and its end is still an event */
    kill(pid, SIGKILL);
    close(fds[0]);
    free(j);
    ol_push_event(EV_EXEC, h, NULL, 0, reap(pid));
  }
  CAMLreturn(Val_int(h));
}

#endif

/* removes a variable from the environment children inherit */
value ol_unsetenv(value name) {
#ifdef _WIN32
  SetEnvironmentVariableA(String_val(name), NULL);
  _putenv_s(String_val(name), "");
#else
  unsetenv(String_val(name));
#endif
  return Val_unit;
}
