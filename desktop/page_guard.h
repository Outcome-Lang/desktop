// An app's window shows the app's own page, and nothing else.
//
// The page is the app's: its links, forms, scripts and what is dropped on it
// could each make the web view replace it with another document, which would
// then sit in the app's window as if it were the app. So of the moves of a
// window's main page only the load the host asked for (guard_page) is let
// through; for a reload, the host loads the page again (the web view has only
// its text, and would show an empty page). A web address (http, https) the
// user went to is opened in the system's browser instead; every other move
// does nothing. So does a new window a page asks for. Frames in the page go
// where they like (they are web pages the app chose to show), and so does the
// main page of a browser window (guard_browser: a `browser` fact's).
//
// What is refused is never shown and never runs, but WebView2 may have asked
// the server for it by then.
//
// This keeps the window the app's; it is not what keeps another document from
// calling the host: that is the window's key (ol_desktop.ml, on_call).

#ifndef OL_PAGE_GUARD_H
#define OL_PAGE_GUARD_H

#include "webview.h"

#include <functional>
#include <map>
#include <string>

struct page_guard {
  webview_t w;
  std::string html;     // the app's page
  bool browser = false; // a browser window: it goes where the user goes
  int loading = 0;      // loads of the app's page the host asked for that have not begun
  bool by_user = false; // GTK: whether a click or a key asked for the last move
  std::function<void(const std::string &)> open; // a web address, for the system's browser
};

// each window's, for as long as the app runs (a few bytes a window)
static std::map<webview_t, page_guard *> guards;

static page_guard *guard_of(webview_t w) {
  auto it = guards.find(w);
  return it == guards.end() ? nullptr : it->second;
}

static bool guard_starts(const std::string &s, const char *p) {
  return strncasecmp(s.c_str(), p, strlen(p)) == 0;
}

static void guard_load(webview_t w, void *arg) {
  page_guard *g = (page_guard *)arg;
  g->loading++;
  webview_set_html(w, g->html.c_str());
}

// refused, but a web address the user went to is for the system's browser
// (WebView2 takes a script's move for the user's for some seconds after the
// host ran one in the page)
static void guard_refuse(page_guard *g, const std::string &url, bool by_user) {
  if (by_user && (guard_starts(url, "http://") || guard_starts(url, "https://"))) g->open(url);
}

// May the window's main page become the one at [url]?
static bool guard_main(page_guard *g, const std::string &url, bool by_user, bool reload) {
  if (g->browser) return true;
  // (a page given as text is at about:blank; WebView2 says data:, and that the
  // same text given again is a reload)
  if (g->loading > 0 && (guard_starts(url, "about:blank") || guard_starts(url, "data:text/html"))) {
    g->loading--;
    return true;
  }
  if (reload) {
    webview_dispatch(g->w, guard_load, g);
    return false;
  }
  guard_refuse(g, url, by_user);
  return false;
}

// loads the app's page
static void guard_page(webview_t w, const std::string &html) {
  if (page_guard *g = guard_of(w)) {
    g->html = html;
    guard_load(w, g);
  }
}
// the window is a browser window from now on
static void guard_browser(webview_t w) {
  if (page_guard *g = guard_of(w)) g->browser = true;
}

#ifdef _WIN32

static std::string guard_utf8(LPWSTR s) {
  if (!s) return "";
  int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
  std::string out(n > 1 ? n - 1 : 0, '\0');
  if (n > 1) WideCharToMultiByte(CP_UTF8, 0, s, -1, &out[0], n, nullptr, nullptr);
  CoTaskMemFree(s);
  return out;
}

// NavigationStarting is the main page's only (frames have an event of their
// own), and a move within the page (#...) raises none.
struct guard_events : ICoreWebView2NavigationStartingEventHandler, ICoreWebView2NewWindowRequestedEventHandler {
  page_guard *g;
  ULONG refs = 1;
  explicit guard_events(page_guard *g) : g(g) {}
  virtual ~guard_events() = default;
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG n = --refs;
    if (n == 0) delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **p) override {
    if (!p) return E_POINTER;
    if (IsEqualIID(id, IID_ICoreWebView2NewWindowRequestedEventHandler))
      *p = static_cast<ICoreWebView2NewWindowRequestedEventHandler *>(this);
    else if (IsEqualIID(id, IID_ICoreWebView2NavigationStartingEventHandler) || IsEqualIID(id, IID_IUnknown))
      *p = static_cast<ICoreWebView2NavigationStartingEventHandler *>(this);
    else {
      *p = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *a) override {
    LPWSTR u = nullptr;
    BOOL by_user = FALSE;
    a->get_Uri(&u);
    a->get_IsUserInitiated(&by_user);
    bool reload = false;
    ICoreWebView2NavigationStartingEventArgs3 *a3 = nullptr;
    if (SUCCEEDED(a->QueryInterface(IID_ICoreWebView2NavigationStartingEventArgs3, (void **)&a3)) && a3) {
      COREWEBVIEW2_NAVIGATION_KIND kind;
      reload = SUCCEEDED(a3->get_NavigationKind(&kind)) && kind == COREWEBVIEW2_NAVIGATION_KIND_RELOAD;
      a3->Release();
    }
    if (!guard_main(g, guard_utf8(u), by_user, reload)) a->put_Cancel(TRUE);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *a) override {
    if (g->browser) return S_OK;
    LPWSTR u = nullptr;
    BOOL by_user = FALSE;
    a->get_Uri(&u);
    a->get_IsUserInitiated(&by_user);
    guard_refuse(g, guard_utf8(u), by_user);
    a->put_Handled(TRUE);
    return S_OK;
  }
};

static bool guard_attach(webview_t w, page_guard *g) {
  auto *ctl = (ICoreWebView2Controller *)webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
  ICoreWebView2 *core = nullptr;
  if (!ctl || FAILED(ctl->get_CoreWebView2(&core)) || !core) return false;
  guard_events *e = new guard_events(g);
  EventRegistrationToken t1, t2;
  bool ok = SUCCEEDED(core->add_NavigationStarting(e, &t1)) && SUCCEEDED(core->add_NewWindowRequested(e, &t2));
  e->Release();
  core->Release();
  return ok;
}

#elif defined(__APPLE__)

#include <objc/message.h>
#include <objc/runtime.h>

template <typename R, typename... A> static R guard_msg(id o, const char *sel, A... a) {
  return ((R(*)(id, SEL, A...))objc_msgSend)(o, sel_registerName(sel), a...);
}

// a block, called without the compiler's own syntax for it
struct guard_block {
  void *isa;
  int flags, reserved;
  void (*invoke)(void *, long);
};

static char guard_key; // the delegate's page_guard is kept under its address

// webView:decidePolicyForNavigationAction:decisionHandler: (0 cancels, 1
// allows). A new window has no target frame, and there is none to give it.
static void guard_decide(id self, SEL, id, id action, void *decide) {
  page_guard *g = (page_guard *)objc_getAssociatedObject(self, &guard_key);
  id target = guard_msg<id>(action, "targetFrame");
  id url = guard_msg<id>(guard_msg<id>(action, "request"), "URL");
  id text = url ? guard_msg<id>(url, "absoluteString") : nullptr;
  const char *s = text ? guard_msg<const char *>(text, "UTF8String") : nullptr;
  std::string u = s ? s : "";
  long type = guard_msg<long>(action, "navigationType"); // 0 a link, 3 a reload
  bool go = true;
  if (!target) {
    if (!g->browser) {
      guard_refuse(g, u, type == 0);
      go = false;
    }
  } else if (guard_msg<BOOL>(target, "isMainFrame"))
    go = guard_starts(u, "about:blank#") /* within the page */ || guard_main(g, u, type == 0, type == 3);
  ((guard_block *)decide)->invoke(decide, go ? 1 : 0);
}

static bool guard_attach(webview_t w, page_guard *g) {
  id wk = (id)webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
  if (!wk) return false;
  Class c = objc_lookUpClass("OlPageGuard");
  if (!c) {
    c = objc_allocateClassPair((Class)objc_getClass("NSObject"), "OlPageGuard", 0);
    if (Protocol *p = objc_getProtocol("WKNavigationDelegate")) class_addProtocol(c, p);
    class_addMethod(c, sel_registerName("webView:decidePolicyForNavigationAction:decisionHandler:"), (IMP)guard_decide,
                    "v@:@@@?");
    objc_registerClassPair(c);
  }
  id d = guard_msg<id>((id)c, "new"); // (the web view does not keep it: it stays for as long as the app runs)
  objc_setAssociatedObject(d, &guard_key, (id)g, OBJC_ASSOCIATION_ASSIGN);
  guard_msg<void>(wk, "setNavigationDelegate:", d);
  return true;
}

#else

// WebKitGTK does not say, when a move is asked for, whether it is the main
// page's or a frame's; it does when the answer comes, before any of it is
// shown or run (2.40; before that, by its address).
static gboolean guard_decide(WebKitWebView *v, WebKitPolicyDecision *d, WebKitPolicyDecisionType type, gpointer data) {
  page_guard *g = (page_guard *)data;
  if (g->browser) return FALSE;
  if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
    WebKitResponsePolicyDecision *r = WEBKIT_RESPONSE_POLICY_DECISION(d);
    const char *u = webkit_uri_request_get_uri(webkit_response_policy_decision_get_request(r));
#if WEBKIT_CHECK_VERSION(2, 40, 0)
    bool main = webkit_response_policy_decision_is_main_frame_main_resource(r);
    (void)v;
#else
    bool main = g_strcmp0(u, webkit_web_view_get_uri(v)) == 0;
#endif
    if (!main || !u || guard_starts(u, "about:")) return FALSE;
    guard_refuse(g, u, g->by_user);
  } else {
    WebKitNavigationAction *a = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(d));
    g->by_user = webkit_navigation_action_is_user_gesture(a);
    if (type != WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) return FALSE;
    const char *u = webkit_uri_request_get_uri(webkit_navigation_action_get_request(a));
    guard_refuse(g, u ? u : "", g->by_user);
  }
  webkit_policy_decision_ignore(d);
  return TRUE;
}

static bool guard_attach(webview_t w, page_guard *g) {
  auto *v = (WebKitWebView *)webview_get_native_handle(w, WEBVIEW_NATIVE_HANDLE_KIND_BROWSER_CONTROLLER);
  if (!v) return false;
  g_signal_connect(v, "decide-policy", G_CALLBACK(guard_decide), g);
  return true;
}

#endif

// a new window, before it loads anything; false: it cannot be guarded (and
// must not be used)
static bool guard_window(webview_t w, std::function<void(const std::string &)> open) {
  page_guard *g = new page_guard;
  g->w = w;
  g->open = std::move(open);
  guards[w] = g;
  return guard_attach(w, g);
}

#endif
