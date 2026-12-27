// The window and the web view that draws the interface. The header of WebView2 is not part of Windows,
// so the few methods that are used are called by their place in the interface.
#include "host_win.h"
#include <dwmapi.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <stdio.h>
#include <wchar.h>
#include <wincodec.h>
#include <windowsx.h>

#define METHOD(o, i) ((*(void ***)(o))[i])
#define CALL(o, i, types, ...) ((HRESULT(STDMETHODCALLTYPE *) types)METHOD(o, i))(o, ##__VA_ARGS__)
// ICoreWebView2Environment, and its version 10
#define Env_CreateController(o, window, handler) CALL(o, 3, (void *, HWND, void *), window, handler)
#define Env_CreateResponse(o, stream, code, why, headers, out) CALL(o, 4, (void *, IStream *, int, LPCWSTR, LPCWSTR, void **), stream, code, why, headers, out)
#define Env10_CreateOptions(o, out) CALL(o, 20, (void *, void **), out)
#define Env10_CreateController(o, window, options, handler) CALL(o, 21, (void *, HWND, void *, void *), window, options, handler)
#define Options_SetPrivate(o, on) CALL(o, 6, (void *, BOOL), on)
// ICoreWebView2Controller, and its version 2
#define Ctl_SetVisible(o, on) CALL(o, 4, (void *, BOOL), on)
#define Ctl_SetBounds(o, r) CALL(o, 6, (void *, RECT), r)
#define Ctl_MoveFocus(o) CALL(o, 12, (void *, int), 0)
#define Ctl_ParentMoved(o) CALL(o, 23, (void *))
#define Ctl_Close(o) CALL(o, 24, (void *))
#define Ctl_GetView(o, out) CALL(o, 25, (void *, void **), out)
#define Ctl2_SetBackground(o, color) CALL(o, 27, (void *, Color), color)
// ICoreWebView2
#define View_GetSettings(o, out) CALL(o, 3, (void *, void **), out)
#define View_Navigate(o, url) CALL(o, 5, (void *, LPCWSTR), url)
#define View_OnNavigation(o, handler, token) CALL(o, 7, (void *, void *, int64_t *), handler, token)
#define View_OnLoaded(o, handler, token) CALL(o, 15, (void *, void *, int64_t *), handler, token)
#define View_OnPermission(o, handler, token) CALL(o, 23, (void *, void *, int64_t *), handler, token)
#define View_OnFailure(o, handler, token) CALL(o, 25, (void *, void *, int64_t *), handler, token)
#define View_AddScript(o, js, handler) CALL(o, 27, (void *, LPCWSTR, void *), js, handler)
#define View_Run(o, js) CALL(o, 29, (void *, LPCWSTR, void *), js, NULL)
#define View_OnMessage(o, handler, token) CALL(o, 34, (void *, void *, int64_t *), handler, token)
#define View_OnWindow(o, handler, token) CALL(o, 44, (void *, void *, int64_t *), handler, token)
#define View_OnRequest(o, handler, token) CALL(o, 55, (void *, void *, int64_t *), handler, token)
#define View_FilterRequests(o, url) CALL(o, 57, (void *, LPCWSTR, int), url, 0)
#define View19_SetSaving(o, on) CALL(o, 120, (void *, int), on)
// Texts that somebody has to free, of a request, a message, a navigation and a file.
#define Get_Text(o, i, out) CALL(o, i, (void *, WCHAR **), out)
#define Args_GetRequest(o, out) CALL(o, 3, (void *, void **), out)
#define Args_SetResponse(o, response) CALL(o, 5, (void *, void *), response)
#define Args_GetDeferral(o, out) CALL(o, 6, (void *, void **), out)
#define Deferral_Complete(o) CALL(o, 3, (void *))
#define Message2_GetObjects(o, out) CALL(o, 6, (void *, void **), out)
#define Objects_GetCount(o, out) CALL(o, 3, (void *, UINT32 *), out)
#define Objects_GetAt(o, i, out) CALL(o, 4, (void *, UINT32, void **), i, out)

typedef struct { BYTE a, r, g, b; } Color;
static const GUID IID_Env10 = {0xEE0EB9DF, 0x6F12, 0x46CE, {0xB5, 0x3F, 0x3F, 0x47, 0xB9, 0xC9, 0x28, 0xE0}};
static const GUID IID_Ctl2 = {0xC979903E, 0xD4CA, 0x4228, {0x92, 0xEB, 0x47, 0xEE, 0x3F, 0xA9, 0x6E, 0xAB}};
static const GUID IID_View19 = {0x6921F954, 0x79B0, 0x437F, {0xA9, 0x97, 0xC8, 0x58, 0x11, 0x89, 0x7C, 0x68}};
static const GUID IID_Settings3 = {0xFDB5AB74, 0xAF33, 0x4854, {0x84, 0xF0, 0x0A, 0x63, 0x1D, 0xEB, 0x5E, 0xBA}};
static const GUID IID_Message2 = {0x06FC7AB7, 0xC90C, 0x4297, {0x93, 0x89, 0x33, 0xCA, 0x01, 0xCF, 0x6D, 0x5E}};
static const GUID IID_File = {0xF2C19559, 0x6BC1, 0x4583, {0xA7, 0x57, 0x90, 0x02, 0x1B, 0xE9, 0xAF, 0xEC}};
static const GUID IID_Options = {0x2FDE08A8, 0x1E9A, 0x4766, {0x8C, 0x05, 0x95, 0xA9, 0xCE, 0xB9, 0xD1, 0xC5}};

// Before the page's own scripts. Each message says with its first letter what it is.
static const WCHAR BRIDGE[] =
    L"(()=>{const w=window.chrome.webview;window.ipc={postMessage:t=>w.postMessage('m'+t)};"
    L"let over=false;const files=e=>e.dataTransfer&&Array.from(e.dataTransfer.types).includes('Files');"
    L"const drag=on=>{if(on!==over){over=on;w.postMessage(on?'+':'-')}};"
    L"addEventListener('dragover',e=>{if(files(e)){e.preventDefault();e.dataTransfer.dropEffect='copy';drag(true)}},true);"
    L"addEventListener('dragleave',e=>{if(!e.relatedTarget)drag(false)},true);"
    L"addEventListener('drop',e=>{if(files(e)){e.preventDefault();e.stopPropagation();drag(false);w.postMessageWithAdditionalObjects('f',e.dataTransfer.files)}},true)})()";

enum { WIDTH = 1360, HEIGHT = 860, MIN_WIDTH = 960, MIN_HEIGHT = 600 };
// The same limit as `MAX_REQUEST_BYTES`.
enum { MAX_MESSAGE = 8388608 };
#define GROUND RGB(10, 10, 10)

typedef struct Waiting { struct Waiting *next; uint64_t request; void *args, *deferral; } Waiting;

static struct {
    HWND window;
    // The place among the openings of the window: what was asked for a closed one is dropped.
    uint32_t turn;
    void *env, *controller, *view;
    WCHAR *home, *origin;        // the first page, and the address before it with its `/`
    Waiting *waiting;
    uint64_t last;
    bool shown;
} P;

HWND gestor_window(void) { return P.window && IsWindowVisible(P.window) ? P.window : NULL; }

// ---- what WebView2 calls -----------------------------------------------------------------------

// Every handler of WebView2 has one method with two arguments, so one kind of object serves for all.
typedef struct Handler Handler;
struct Handler { void **lpVtbl; _Atomic long refs; void (*heard)(void *a, void *b); uint32_t turn; };

static HRESULT STDMETHODCALLTYPE handler_query(Handler *me, REFIID iid, void **out) { (void)iid; atomic_fetch_add(&me->refs, 1); *out = me; return S_OK; }
static ULONG STDMETHODCALLTYPE handler_add(Handler *me) { return (ULONG)atomic_fetch_add(&me->refs, 1) + 1; }
static ULONG STDMETHODCALLTYPE handler_release(Handler *me) {
    long left = atomic_fetch_sub(&me->refs, 1) - 1;
    if (!left) free(me);
    return (ULONG)left;
}
static HRESULT STDMETHODCALLTYPE handler_invoke(Handler *me, void *a, void *b) {
    if (me->turn == P.turn) me->heard(a, b);
    return S_OK;
}
static void *HANDLER[] = {(void *)handler_query, (void *)handler_add, (void *)handler_release, (void *)handler_invoke};

static Handler *handler(void (*heard)(void *, void *)) {
    Handler *h = calloc(1, sizeof *h);
    if (h) { h->lpVtbl = HANDLER; atomic_store(&h->refs, 1); h->heard = heard; h->turn = P.turn; }
    return h;
}

// Uses a handler once, and lets go of it.
#define WITH(heard, call) do { Handler *it = handler(heard); if (it) { call; handler_release(it); } } while (0)

static WCHAR *for_com(const WCHAR *s) {
    size_t n = (wcslen(s) + 1) * sizeof *s;
    WCHAR *out = CoTaskMemAlloc(n);
    if (out) memcpy(out, s, n);
    return out;
}

// How the browser starts.
typedef struct { void **lpVtbl; } Settings;
static HRESULT STDMETHODCALLTYPE options_query(Settings *me, REFIID iid, void **out) {
    bool known = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_Options);
    *out = known ? me : NULL;
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE options_count(Settings *me) { (void)me; return 1; }
static HRESULT STDMETHODCALLTYPE options_arguments(Settings *me, WCHAR **out) {
    (void)me;
    // At most some 500 letters. The processor paints: for the few times that something moves here, the
    // driver of a GPU keeps a hundred megabytes.
    *out = for_com(L"--disable-features=msWebOOUI,msPdfOOUI,BackForwardCache,Prerender2,SpareRendererForSitePerProcess,msEdgeSidebarV2,msSmartScreenProtection "
        L"--enable-features=NetworkServiceInProcess2 --disable-gpu --num-raster-threads=2 --js-flags=--max-old-space-size=128,--optimize-for-size "
        L"--disable-sync --disable-extensions --disable-background-networking --disable-component-update --disable-breakpad --renderer-process-limit=1 --disk-cache-size=1048576");
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE options_none(Settings *me, WCHAR **out) { (void)me; *out = NULL; return S_OK; }
static HRESULT STDMETHODCALLTYPE options_version(Settings *me, WCHAR **out) { (void)me; *out = for_com(L"121.0.2277.83"); return *out ? S_OK : E_OUTOFMEMORY; }
static HRESULT STDMETHODCALLTYPE options_no(Settings *me, BOOL *out) { (void)me; *out = FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE options_set(Settings *me, void *value) { (void)me; (void)value; return S_OK; }
static void *OPTIONS[] = {(void *)options_query, (void *)options_count, (void *)options_count, (void *)options_arguments, (void *)options_set, (void *)options_none, (void *)options_set,
    (void *)options_version, (void *)options_set, (void *)options_no, (void *)options_set};
static Settings G_options = {OPTIONS};

// ---- the page ----------------------------------------------------------------------------------

static bool is_ours(const WCHAR *url) { return url && !wcsncmp(url, P.origin, wcslen(P.origin)); }

static void post_text(int kind, const WCHAR *text) {
    Bytes b = {0};
    if (gestor_add_text(&b, text) && b.n <= MAX_MESSAGE) gestor_post(kind, 0, b.bytes, b.n);
    free(b.bytes);
}

// The page cannot see where a file is, only hand it over.
static void post_files(void *args) {
    void *message = NULL, *objects = NULL;
    UINT32 n = 0;
    Bytes paths = {0};
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)args, &IID_Message2, &message)) && SUCCEEDED(Message2_GetObjects(message, &objects)) && objects) Objects_GetCount(objects, &n);
    for (UINT32 i = 0; i < n; i++) {
        void *object = NULL, *file = NULL;
        WCHAR *path = NULL;
        if (SUCCEEDED(Objects_GetAt(objects, i, &object)) && object && SUCCEEDED(IUnknown_QueryInterface((IUnknown *)object, &IID_File, &file)) && SUCCEEDED(Get_Text(file, 3, &path)) && path && *path) {
            if (gestor_add_path(&paths, path)) gestor_add(&paths, "", 1);
        }
        if (path) CoTaskMemFree(path);
        RELEASE(file);
        RELEASE(object);
    }
    if (paths.n) gestor_post(GestorDropped, 0, paths.bytes, paths.n);
    free(paths.bytes);
    RELEASE(objects);
    RELEASE(message);
}

// Only the main document is heard here, never a frame in it.
static void on_message(void *view, void *args) {
    (void)view;
    WCHAR *from = NULL, *text = NULL;
    if (SUCCEEDED(Get_Text(args, 3, &from)) && is_ours(from) && SUCCEEDED(Get_Text(args, 5, &text)) && text) {
        if (*text == 'm') post_text(GestorMessage, text + 1);
        if (*text == '+' || *text == '-') gestor_post(GestorDragging, *text == '+', NULL, 0);
        if (*text == 'f') post_files(args);
        gestor_wake();
    }
    if (text) CoTaskMemFree(text);
    if (from) CoTaskMemFree(from);
}

static void on_request(void *view, void *args) {
    (void)view;
    void *request = NULL;
    WCHAR *url = NULL, *method = NULL;
    Waiting *w = calloc(1, sizeof *w);
    Bytes b = {0};
    if (w && SUCCEEDED(Args_GetRequest(args, &request)) && SUCCEEDED(Get_Text(request, 3, &url)) && is_ours(url) && SUCCEEDED(Get_Text(request, 5, &method)) && !wcscmp(method, L"GET") &&
        SUCCEEDED(Args_GetDeferral(args, &w->deferral))) {
        IUnknown_AddRef((IUnknown *)args);
        w->args = args;
        w->request = ++P.last;
        w->next = P.waiting;
        P.waiting = w;
        w = NULL;
        WCHAR *path = url + wcslen(P.origin), *end = path + wcscspn(path, L"#");
        *end = 0;
        WCHAR *query = path + wcscspn(path, L"?");
        if (*query) *query++ = 0;
        gestor_add_text(&b, path);
        gestor_add(&b, "", 1);
        gestor_add_text(&b, query);
        gestor_add(&b, "", 1);
        gestor_post(GestorWanted, P.last, b.bytes, b.n);
        gestor_wake();
    }
    // What is not taken goes to the network, where nothing has this name.
    free(b.bytes);
    free(w);
    if (method) CoTaskMemFree(method);
    if (url) CoTaskMemFree(url);
    RELEASE(request);
}

// The page never leaves its own address; other sites open in the browser, through a message. Nor for a
// file of its own: a picture is shown by the page, never opened as a document.
static void on_navigation(void *view, void *args) {
    (void)view;
    WCHAR *url = NULL;
    if (FAILED(Get_Text(args, 3, &url)) || !url || wcscmp(url, P.home)) CALL(args, 8, (void *, BOOL), TRUE);
    if (url) CoTaskMemFree(url);
}
static void on_new_window(void *view, void *args) { (void)view; CALL(args, 6, (void *, BOOL), TRUE); }
static void on_permission(void *view, void *args) { (void)view; CALL(args, 7, (void *, int), 2); }

static void lost(void) { gestor_post(GestorPageLost, 0, NULL, 0); gestor_wake(); }

static void on_failure(void *view, void *args) {
    (void)view;
    int kind = 0;
    CALL(args, 3, (void *, int *), &kind);
    // The browser or the page; the others start again by themselves.
    if (kind <= 1) lost();
}

static void on_loaded(void *view, void *args) {
    (void)view;
    (void)args;
    if (P.shown) return;
    // Shown only now: an empty window would flash.
    P.shown = true;
    ShowWindow(P.window, SW_SHOW);
    SetForegroundWindow(P.window);
    Ctl_MoveFocus(P.controller);
}

static void on_script(void *a, void *b) { (void)a; (void)b; View_Navigate(P.view, P.home); }

static void fit(void) {
    RECT r;
    if (P.controller && GetClientRect(P.window, &r)) Ctl_SetBounds(P.controller, r);
}

static void on_controller(void *hr, void *controller) {
    if ((HRESULT)(intptr_t)hr < 0 || !controller) { lost(); return; }
    void *c2 = NULL, *settings = NULL, *s3 = NULL;
    int64_t token;
    IUnknown_AddRef((IUnknown *)controller);
    P.controller = controller;
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)controller, &IID_Ctl2, &c2))) Ctl2_SetBackground(c2, ((Color){255, GetRValue(GROUND), GetGValue(GROUND), GetBValue(GROUND)}));
    fit();
    Ctl_SetVisible(controller, TRUE);
    if (SUCCEEDED(Ctl_GetView(controller, &P.view))) {
        if (SUCCEEDED(View_GetSettings(P.view, &settings))) {
            // Dialogs, status bar, tools, menus, host objects, zoom and error pages.
            for (int i = 8; i <= 20; i += 2) CALL(settings, i, (void *, BOOL), FALSE);
            // Nor the keys of a browser: find, print, reload.
            if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)settings, &IID_Settings3, &s3))) CALL(s3, 24, (void *, BOOL), FALSE);
        }
        WCHAR filter[256];
        swprintf(filter, ARRAYSIZE(filter), L"%ls*", P.origin);
        View_FilterRequests(P.view, filter);
        WITH(on_request, View_OnRequest(P.view, it, &token));
        WITH(on_navigation, View_OnNavigation(P.view, it, &token));
        WITH(on_new_window, View_OnWindow(P.view, it, &token));
        WITH(on_permission, View_OnPermission(P.view, it, &token));
        WITH(on_failure, View_OnFailure(P.view, it, &token));
        WITH(on_message, View_OnMessage(P.view, it, &token));
        WITH(on_loaded, View_OnLoaded(P.view, it, &token));
        WITH(on_script, View_AddScript(P.view, BRIDGE, it));
    }
    RELEASE(s3);
    RELEASE(settings);
    RELEASE(c2);
}

static void on_environment(void *hr, void *env) {
    if ((HRESULT)(intptr_t)hr < 0 || !env) { lost(); return; }
    IUnknown_AddRef((IUnknown *)env);
    P.env = env;
    void *env10 = NULL, *options = NULL;
    Handler *h = handler(on_controller);
    // The page keeps nothing itself.
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)env, &IID_Env10, &env10)) && SUCCEEDED(Env10_CreateOptions(env10, &options))) {
        Options_SetPrivate(options, TRUE);
        Env10_CreateController(env10, P.window, options, h);
    } else Env_CreateController(env, P.window, h);
    if (h) handler_release(h);
    RELEASE(options);
    RELEASE(env10);
}

// The WebView2 that Windows has, from where its installer says. The loader of Microsoft does the same.
static HMODULE open_runtime(void) {
    static const WCHAR KEY[] = L"SOFTWARE\\Microsoft\\EdgeUpdate\\ClientState\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    static HMODULE m;
    HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
    // An administrator, or a test, may name one folder in its place.
    WCHAR fixed[MAX_PATH] = L"";
    bool is_fixed = GetEnvironmentVariableW(L"WEBVIEW2_BROWSER_EXECUTABLE_FOLDER", fixed, MAX_PATH) - 1 < MAX_PATH - 1;
    for (int i = 0; i < (is_fixed ? 1 : 2) && !m; i++) {
        WCHAR path[MAX_PATH + 64];
        DWORD n = MAX_PATH * sizeof *path;
        if (is_fixed) wcscpy(path, fixed);
        else if (RegGetValueW(roots[i], KEY, L"EBWebView", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, NULL, path, &n)) continue;
        wcscat(path, L"\\EBWebView\\x64\\EmbeddedBrowserWebView.dll");
        m = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    return m;
}

// ---- the window ----------------------------------------------------------------------------------

// Ends the web view with its processes, so that a closed window costs nothing.
void gestor_window_close(void) {
    if (!P.window) return;
    P.turn++;
    for (Waiting *w; (w = P.waiting);) {
        P.waiting = w->next;
        RELEASE(w->deferral);
        RELEASE(w->args);
        free(w);
    }
    if (P.controller) Ctl_Close(P.controller);
    RELEASE(P.view);
    RELEASE(P.controller);
    RELEASE(P.env);
    HWND window = P.window;
    P.window = NULL;
    P.shown = false;
    DestroyWindow(window);
}

// The browser gives back what it can while the user works in another window.
static void save_memory(bool on) {
    void *v19 = NULL;
    if (P.view && SUCCEEDED(IUnknown_QueryInterface((IUnknown *)P.view, &IID_View19, &v19))) View19_SetSaving(v19, on);
    RELEASE(v19);
}

static LRESULT CALLBACK on_window(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (window != P.window) return DefWindowProcW(window, message, w, l);
    switch (message) {
    case WM_CLOSE:
        gestor_window_close();
        gestor_post(GestorClosed, 0, NULL, 0);
        return 0;
    case WM_SIZE:
        if (P.controller) Ctl_SetVisible(P.controller, w != SIZE_MINIMIZED);
        if (w != SIZE_MINIMIZED) fit();
        return 0;
    case WM_MOVE:
        if (P.controller) Ctl_ParentMoved(P.controller);
        return 0;
    case WM_ACTIVATE:
        save_memory(LOWORD(w) == WA_INACTIVE);
        return DefWindowProcW(window, message, w, l);
    case WM_SETFOCUS:
        if (P.controller) Ctl_MoveFocus(P.controller);
        return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)l;
        SetWindowPos(window, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        UINT dpi = GetDpiForWindow(window);
        RECT r = {0, 0, MulDiv(MIN_WIDTH, (int)dpi, 96), MulDiv(MIN_HEIGHT, (int)dpi, 96)};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        // A small display with a large scale has less room than that.
        MONITORINFO m = {.cbSize = sizeof m};
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &m);
        ((MINMAXINFO *)l)->ptMinTrackSize = (POINT){MIN(r.right - r.left, m.rcWork.right - m.rcWork.left), MIN(r.bottom - r.top, m.rcWork.bottom - m.rcWork.top)};
        return 0;
    }
    default: return DefWindowProcW(window, message, w, l);
    }
}

// The size in the pixels of the display where the pointer is, in the middle of it.
static RECT first_place(void) {
    POINT at;
    MONITORINFO m = {.cbSize = sizeof m};
    GetCursorPos(&at);
    GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTOPRIMARY), &m);
    RECT work = m.rcWork, r = {0, 0, 0, 0};
    HWND probe = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, work.left, work.top, 0, 0, NULL, NULL, NULL, NULL);
    UINT dpi = probe ? GetDpiForWindow(probe) : 96;
    if (probe) DestroyWindow(probe);
    r.right = MulDiv(WIDTH, (int)dpi, 96);
    r.bottom = MulDiv(HEIGHT, (int)dpi, 96);
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    LONG w = MIN(r.right - r.left, work.right - work.left), h = MIN(r.bottom - r.top, work.bottom - work.top);
    LONG x = work.left + (work.right - work.left - w) / 2, y = work.top + (work.bottom - work.top - h) / 2;
    return (RECT){x, y, x + w, y + h};
}

void gestor_window_open(const uint8_t *url, size_t urlLen, const uint8_t *title, size_t titleLen) {
    static const WCHAR CLASS[] = L"SanguinaWindow";
    static bool registered;
    if (P.window) {
        // Before the first page there is nothing to show yet.
        if (!P.shown) return;
        ShowWindow(P.window, IsIconic(P.window) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(P.window);
        return;
    }
    HINSTANCE me = GetModuleHandleW(NULL);
    if (!registered) {
        registered = RegisterClassW(&(WNDCLASSW){.lpfnWndProc = on_window, .hInstance = me, .lpszClassName = CLASS, .hCursor = LoadCursorW(NULL, IDC_ARROW),
            .hIcon = gestor_icon(GetSystemMetrics(SM_CXICON)), .hbrBackground = CreateSolidBrush(GROUND)});
    }
    free(P.home);
    free(P.origin);
    P.home = gestor_wide(url, urlLen);
    P.origin = gestor_wide(url, urlLen);
    WCHAR *text = gestor_wide(title, titleLen), data[1024];
    if (!P.home || !P.origin || !text) { free(text); return; }
    WCHAR *slash = wcsrchr(P.origin, '/');
    if (slash) slash[1] = 0;
    RECT r = first_place();
    P.window = CreateWindowExW(0, CLASS, text, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, r.left, r.top, r.right - r.left, r.bottom - r.top, NULL, NULL, me, NULL);
    free(text);
    if (!P.window) return;
    // The interface has one look, dark on flat black, and the title bar belongs to it.
    BOOL dark = TRUE;
    COLORREF ground = GROUND;
    DwmSetWindowAttribute(P.window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    DwmSetWindowAttribute(P.window, DWMWA_CAPTION_COLOR, &ground, sizeof ground);
    HMODULE m = open_runtime();
    HRESULT(STDAPICALLTYPE *create)(bool, int, PCWSTR, void *, void *) = m ? (void *)GetProcAddress(m, "CreateWebViewEnvironmentWithOptionsInternal") : NULL;
    swprintf(data, ARRAYSIZE(data), L"%ls\\webview", gestor_root());
    HRESULT hr = E_FAIL;
    if (create) WITH(on_environment, hr = create(true, 0, data, &G_options, it));
    if (SUCCEEDED(hr)) return;
    // Windows 11 has it, and Windows 10 gets it with Edge. Without it there is only the icon of the taskbar.
    gestor_window_close();
    static const WCHAR *const WHY[LANGUAGES] = {
        L"Sanguina needs WebView2, a part of Windows made by Microsoft, and it is not installed.\n\nOpen its download page?",
        L"Sanguina necesita WebView2, un componente de Windows que hace Microsoft, y no está instalado.\n\n¿Abrir su página de descarga?",
        L"Sanguina benötigt WebView2, einen Bestandteil von Windows von Microsoft, der nicht installiert ist.\n\nDownloadseite öffnen?",
        L"Sanguina a besoin de WebView2, un composant de Windows conçu par Microsoft, qui n’est pas installé.\n\nOuvrir sa page de téléchargement ?",
        L"SanguinaにはMicrosoft製のWindowsコンポーネントであるWebView2が必要ですが、インストールされていません。\n\nダウンロードページを開きますか?",
        L"O Sanguina precisa do WebView2, um componente do Windows feito pela Microsoft, e ele não está instalado.\n\nAbrir a página de download?",
        L"Для работы Sanguina нужен WebView2 — компонент Windows от Microsoft, а он не установлен.\n\nОткрыть страницу загрузки?",
        L"Sanguina 需要 WebView2（Microsoft 提供的 Windows 组件），但尚未安装。\n\n要打开它的下载页面吗？",
    };
    if (MessageBoxW(NULL, WHY[gestor_language()], L"Sanguina", MB_OKCANCEL | MB_ICONWARNING | MB_SETFOREGROUND) == IDOK) {
        static const char PAGE[] = "https://developer.microsoft.com/microsoft-edge/webview2/consumer/";
        extern int32_t gestor_open_url(const uint8_t *, size_t);
        gestor_open_url((const uint8_t *)PAGE, sizeof PAGE - 1);
    }
}

// 0 without a window, 1 when nobody can see it, 2 when somebody can.
int32_t gestor_window_state(void) {
    DWORD cloaked = 0;
    if (!P.window) return 0;
    if (!P.shown || IsIconic(P.window)) return 1;
    return SUCCEEDED(DwmGetWindowAttribute(P.window, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked ? 1 : 2;
}

int64_t gestor_window_number(void) { return (int64_t)(intptr_t)P.window; }

void gestor_run_script(const uint8_t *js, size_t len) {
    WCHAR *text = P.view ? gestor_wide(js, len) : NULL;
    if (text) View_Run(P.view, text);
    free(text);
}

// ---- answers -----------------------------------------------------------------------------------------

static void answer(uint64_t request, int status, const WCHAR *mime, const WCHAR *cache, const WCHAR *policy, IStream *body) {
    Waiting **at = &P.waiting;
    while (*at && (*at)->request != request) at = &(*at)->next;
    Waiting *w = *at;
    // The page no longer wants it.
    if (!w) return;
    *at = w->next;
    WCHAR headers[1024];
    void *response = NULL;
    STATSTG stat = {0};
    if (body) IStream_Stat(body, &stat, STATFLAG_NONAME);
    int n = swprintf(headers, ARRAYSIZE(headers), L"Content-Type: %ls\r\nCache-Control: %ls\r\nContent-Length: %llu\r\nX-Content-Type-Options: nosniff%ls%ls", mime, cache, stat.cbSize.QuadPart,
        policy && *policy ? L"\r\nContent-Security-Policy: " : L"", policy && *policy ? policy : L"");
    if (n > 0 && SUCCEEDED(Env_CreateResponse(P.env, body, status, status == 200 ? L"OK" : L"Not available", headers, &response))) Args_SetResponse(w->args, response);
    Deferral_Complete(w->deferral);
    RELEASE(response);
    RELEASE(w->deferral);
    RELEASE(w->args);
    free(w);
}

void gestor_answer_error(uint64_t request, int32_t status) {
    IStream *body = SHCreateMemStream((const BYTE *)"Not available", 13);
    answer(request, status, L"text/plain; charset=utf-8", L"no-store", NULL, body);
    RELEASE(body);
}

// WebView2 reads the stream piece by piece, so no file has to fit in memory.
static IStream *file_stream(const WCHAR *path, uint64_t max) {
    IStream *out = NULL;
    STATSTG stat = {0};
    if (FAILED(SHCreateStreamOnFileEx(path, STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE, NULL, &out))) return NULL;
    if (FAILED(IStream_Stat(out, &stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart > max) RELEASE(out);
    return out;
}

void gestor_answer_file(uint64_t request, const uint8_t *path, size_t pathLen, const uint8_t *mime, size_t mimeLen, const uint8_t *cache, size_t cacheLen, const uint8_t *policy, size_t policyLen, uint64_t max) {
    WCHAR *p = gestor_path(path, pathLen), *m = gestor_wide(mime, mimeLen), *c = gestor_wide(cache, cacheLen), *rules = gestor_wide(policy, policyLen);
    IStream *body = p && m && c && rules ? file_stream(p, max) : NULL;
    if (body) answer(request, 200, m, c, rules, body);
    else gestor_answer_error(request, 404);
    RELEASE(body);
    free(p);
    free(m);
    free(c);
    free(rules);
}

typedef struct { uint64_t request; WCHAR *path, *kept, *cache; int side; } Thumb;

static void thumb_done(void *data) {
    Thumb *t = data;
    IStream *body = file_stream(t->kept, UINT64_MAX);
    if (body) answer(t->request, 200, L"image/jpeg", t->cache, NULL, body);
    else gestor_answer_error(t->request, 404);
    RELEASE(body);
    free(t->path);
    free(t->kept);
    free(t->cache);
    free(t);
}

// Writes the picture as a JPEG.
static HRESULT save_jpeg(HBITMAP picture, const WCHAR *path) {
    IWICImagingFactory *factory = NULL;
    IWICBitmap *bitmap = NULL;
    IWICBitmapSource *source = NULL;
    IWICStream *stream = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    IPropertyBag2 *options = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&factory);
#define THEN(call) if (SUCCEEDED(hr)) hr = call
    THEN(IWICImagingFactory_CreateBitmapFromHBITMAP(factory, picture, NULL, WICBitmapIgnoreAlpha, &bitmap));
    THEN(WICConvertBitmapSource(&GUID_WICPixelFormat24bppBGR, (IWICBitmapSource *)bitmap, &source));
    THEN(IWICImagingFactory_CreateStream(factory, &stream));
    THEN(IWICStream_InitializeFromFilename(stream, path, GENERIC_WRITE));
    THEN(IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatJpeg, NULL, &encoder));
    THEN(IWICBitmapEncoder_Initialize(encoder, (IStream *)stream, WICBitmapEncoderNoCache));
    THEN(IWICBitmapEncoder_CreateNewFrame(encoder, &frame, &options));
    THEN(IPropertyBag2_Write(options, 1, (&(PROPBAG2){.pstrName = (WCHAR *)L"ImageQuality"}), (&(VARIANT){.vt = VT_R4, .fltVal = 0.84f})));
    THEN(IWICBitmapFrameEncode_Initialize(frame, options));
    THEN(IWICBitmapFrameEncode_WriteSource(frame, source, NULL));
    THEN(IWICBitmapFrameEncode_Commit(frame));
    THEN(IWICBitmapEncoder_Commit(encoder));
#undef THEN
    RELEASE(options);
    RELEASE(frame);
    RELEASE(encoder);
    RELEASE(stream);
    RELEASE(source);
    RELEASE(bitmap);
    RELEASE(factory);
    return hr;
}

// Makes the small picture as the Explorer does, which knows every kind of picture and video that Windows
// plays. On a thread of the pool.
static DWORD WINAPI make_thumb(void *data) {
    Thumb *t = data;
    if (GetFileAttributesW(t->kept) == INVALID_FILE_ATTRIBUTES) {
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        IShellItemImageFactory *item = NULL;
        HBITMAP picture = NULL;
        WCHAR part[1024];
        swprintf(part, ARRAYSIZE(part), L"%ls.%lu", t->kept, GetCurrentThreadId());
        if (SUCCEEDED(SHCreateItemFromParsingName(t->path, NULL, &IID_IShellItemImageFactory, (void **)&item)) &&
            SUCCEEDED(IShellItemImageFactory_GetImage(item, ((SIZE){t->side, t->side}), SIIGBF_THUMBNAILONLY, &picture)) &&
            (FAILED(save_jpeg(picture, part)) || !MoveFileExW(part, t->kept, MOVEFILE_REPLACE_EXISTING))) DeleteFileW(part);
        if (picture) DeleteObject(picture);
        RELEASE(item);
        CoUninitialize();
    }
    gestor_on_main(thumb_done, t);
    return 0;
}

void gestor_answer_thumb(uint64_t request, const uint8_t *path, size_t pathLen, const uint8_t *cached, size_t cachedLen, const uint8_t *cache, size_t cacheLen) {
    Thumb *t = malloc(sizeof *t);
    if (!t) { gestor_answer_error(request, 404); return; }
    // A card is at most 330 wide: more than one has is memory for nothing. The larger ones have a name of their own.
    bool large = P.window && GetDpiForWindow(P.window) > 120;
    *t = (Thumb){request, gestor_path(path, pathLen), gestor_path(cached, cachedLen), gestor_wide(cache, cacheLen), large ? 640 : 384};
    WCHAR *name = t->kept && !large ? wcsrchr(t->kept, L'\\') : NULL;
    if (name && name[1]) name[1] = L's';
    if (!t->path || !t->kept || !t->cache || !QueueUserWorkItem(make_thumb, t, WT_EXECUTELONGFUNCTION)) thumb_done(t);
}
