// WebView2 wallpapers: one page per display in one browser, which reads the folder of the wallpaper by
// itself: no file passes through this process. The header of WebView2 is not part of Windows, so the few
// methods that are used are called by their place in the interface.
#include "system_win.h"
#include <objidl.h>

#define METHOD(o, i) ((*(void ***)(o))[i])
#define CALL(o, i, types, ...) ((HRESULT(STDMETHODCALLTYPE *) types)METHOD(o, i))(o, ##__VA_ARGS__)
// ICoreWebView2Environment, and its version 10
#define Env_CreateController(o, window, handler) CALL(o, 3, (void *, HWND, void *), window, handler)
#define Env_CreateResponse(o, stream, code, why, headers, out) CALL(o, 4, (void *, IStream *, int, LPCWSTR, LPCWSTR, void **), stream, code, why, headers, out)
#define Env10_CreateOptions(o, out) CALL(o, 20, (void *, void **), out)
#define Env10_CreateController(o, window, options, handler) CALL(o, 21, (void *, HWND, void *, void *), window, options, handler)
#define Options_SetPrivate(o, on) CALL(o, 6, (void *, BOOL), on)
// ICoreWebView2Controller, and its versions 2 and 3
#define Ctl_SetVisible(o, on) CALL(o, 4, (void *, BOOL), on)
#define Ctl_SetBounds(o, r) CALL(o, 6, (void *, RECT), r)
#define Ctl_Close(o) CALL(o, 24, (void *))
#define Ctl_GetView(o, out) CALL(o, 25, (void *, void **), out)
#define Ctl2_SetBackground(o, color) CALL(o, 27, (void *, Color), color)
#define Ctl3_SetScale(o, scale) CALL(o, 29, (void *, double), scale)
#define Ctl3_SetDetectsScale(o, on) CALL(o, 31, (void *, BOOL), on)
// ICoreWebView2, and its versions 3 and 19
#define View_GetSettings(o, out) CALL(o, 3, (void *, void **), out)
#define View_Navigate(o, url) CALL(o, 5, (void *, LPCWSTR), url)
#define View_OnNavigation(o, handler, token) CALL(o, 7, (void *, void *, int64_t *), handler, token)
#define View_OnPermission(o, handler, token) CALL(o, 23, (void *, void *, int64_t *), handler, token)
#define View_OnFailure(o, handler, token) CALL(o, 25, (void *, void *, int64_t *), handler, token)
#define View_AddScript(o, js, handler) CALL(o, 27, (void *, LPCWSTR, void *), js, handler)
#define View_Run(o, js) CALL(o, 29, (void *, LPCWSTR, void *), js, NULL)
#define View_Reload(o) CALL(o, 31, (void *))
#define View_OnMessage(o, handler, token) CALL(o, 34, (void *, void *, int64_t *), handler, token)
#define View_OnWindow(o, handler, token) CALL(o, 44, (void *, void *, int64_t *), handler, token)
#define View_OnRequest(o, handler, token) CALL(o, 55, (void *, void *, int64_t *), handler, token)
#define View_FilterRequests(o, url) CALL(o, 57, (void *, LPCWSTR, int), url, 0)
#define View3_MapFolder(o, host, folder) CALL(o, 71, (void *, LPCWSTR, LPCWSTR, int), host, folder, 1)
#define View19_SetMemory(o, low) CALL(o, 120, (void *, int), low)

typedef struct { BYTE a, r, g, b; } Color;
static const GUID IID_Env10 = {0xEE0EB9DF, 0x6F12, 0x46CE, {0xB5, 0x3F, 0x3F, 0x47, 0xB9, 0xC9, 0x28, 0xE0}};
static const GUID IID_Ctl2 = {0xC979903E, 0xD4CA, 0x4228, {0x92, 0xEB, 0x47, 0xEE, 0x3F, 0xA9, 0x6E, 0xAB}};
static const GUID IID_Ctl3 = {0xF9614724, 0x5D2B, 0x41DC, {0xAE, 0xF7, 0x73, 0xD6, 0x2B, 0x51, 0x54, 0x3B}};
static const GUID IID_View3 = {0xA0D6DF20, 0x3B92, 0x416D, {0xAA, 0x0C, 0x43, 0x7A, 0x9C, 0x72, 0x78, 0x57}};
static const GUID IID_View19 = {0x6921F954, 0x79B0, 0x437F, {0xA9, 0x97, 0xC8, 0x58, 0x11, 0x89, 0x7C, 0x68}};
static const GUID IID_Options = {0x2FDE08A8, 0x1E9A, 0x4766, {0x8C, 0x05, 0x95, 0xA9, 0xCE, 0xB9, 0xD1, 0xC5}};

// The folder of the wallpaper is this site for the pages.
#define SITE L"wallpaper.sanguina.example"
#define HOME L"https://" SITE L"/"
enum { MAX_PAGES = 16, MAX_INBOX = 256, MAX_URL = 6144 };

typedef struct { uint32_t ident; void *controller, *view, *view19; HWND window; RECT place; double scale; bool opening, low; } Page;
typedef struct { uint32_t ident; char *text; size_t n; } Message;

static struct {
    void *env;
    WCHAR root[2048], url[MAX_URL];
    WCHAR *preload;
    uint8_t *page;               // served as the entry when the wallpaper has no page of its own
    size_t page_n;
    Page pages[MAX_PAGES];
    uint32_t count;
    Message inbox[MAX_INBOX];
    uint32_t inbox_first, inbox_n;
    bool redirects, was_refused, went_away, has_failed;
} W;

// ---- what WebView2 calls -----------------------------------------------------------------------

// Every handler of WebView2 has one method with two arguments, so one kind of object serves for all.
typedef struct Handler Handler;
struct Handler { void **lpVtbl; _Atomic long refs; void (*heard)(uint32_t ident, void *a, void *b); uint32_t ident; };

static HRESULT STDMETHODCALLTYPE handler_query(Handler *me, REFIID iid, void **out) { (void)iid; atomic_fetch_add(&me->refs, 1); *out = me; return S_OK; }
static ULONG STDMETHODCALLTYPE handler_add(Handler *me) { return (ULONG)atomic_fetch_add(&me->refs, 1) + 1; }
static ULONG STDMETHODCALLTYPE handler_release(Handler *me) {
    long left = atomic_fetch_sub(&me->refs, 1) - 1;
    if (!left) free(me);
    return (ULONG)left;
}
static HRESULT STDMETHODCALLTYPE handler_invoke(Handler *me, void *a, void *b) { me->heard(me->ident, a, b); return S_OK; }
static void *HANDLER[] = {(void *)handler_query, (void *)handler_add, (void *)handler_release, (void *)handler_invoke};

static Handler *handler(void (*heard)(uint32_t, void *, void *), uint32_t ident) {
    Handler *h = calloc(1, sizeof *h);
    if (h) { h->lpVtbl = HANDLER; atomic_store(&h->refs, 1); h->heard = heard; h->ident = ident; }
    return h;
}

// Uses a handler once, and lets go of it.
#define WITH(h, call) do { Handler *it = (h); if (it) { call; handler_release(it); } } while (0)

static WCHAR *for_com(const WCHAR *s) {
    size_t n = (wcslen(s) + 1) * sizeof *s;
    WCHAR *out = ((__typeof__(&CoTaskMemAlloc))(void *)GetProcAddress(GetModuleHandleW(L"combase.dll"), "CoTaskMemAlloc"))(n);
    if (out) memcpy(out, s, n);
    return out;
}

// How the browser starts. The same for every wallpaper: two that share its folder have to agree.
typedef struct { void **lpVtbl; } Settings;
static HRESULT STDMETHODCALLTYPE options_query(Settings *me, REFIID iid, void **out) {
    bool known = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_Options);
    *out = known ? me : NULL;
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE options_count(Settings *me) { (void)me; return 1; }
static HRESULT STDMETHODCALLTYPE options_arguments(Settings *me, WCHAR **out) {
    (void)me;
    *out = for_com(L"--autoplay-policy=no-user-gesture-required --disable-features=msWebOOUI,BackForwardCache,Prerender2,PaintHolding,SpareRendererForSitePerProcess,msEdgeSidebarV2 "
        L"--disable-sync --disable-extensions --renderer-process-limit=1 --num-raster-threads=2 --disk-cache-size=8388608 "
        L"--disable-background-timer-throttling --disable-renderer-backgrounding --disable-backgrounding-occluded-windows");
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE options_none(Settings *me, WCHAR **out) { (void)me; *out = NULL; return S_OK; }
static HRESULT STDMETHODCALLTYPE options_version(Settings *me, WCHAR **out) { (void)me; *out = for_com(L"121.0.2277.83"); return *out ? S_OK : E_OUTOFMEMORY; }
static HRESULT STDMETHODCALLTYPE options_no(Settings *me, BOOL *out) { (void)me; *out = FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE options_set(Settings *me, void *value) { (void)me; (void)value; return S_OK; }
static void *OPTIONS[] = {(void *)options_query, (void *)options_count, (void *)options_count, (void *)options_arguments, (void *)options_set, (void *)options_none, (void *)options_set,
    (void *)options_version, (void *)options_set, (void *)options_no, (void *)options_set};
static Settings G_options = {OPTIONS};

// ---- pages -------------------------------------------------------------------------------------

static Page *page_of(uint32_t ident) {
    for (uint32_t i = 0; i < W.count; i++) if (W.pages[i].ident == ident) return &W.pages[i];
    return NULL;
}

static bool starts_with(const WCHAR *s, const WCHAR *start) { return !_wcsnicmp(s, start, wcslen(start)); }

// The page stays where it is unless the user lets wallpapers go to other sites.
static void on_navigation(uint32_t ident, void *view, void *args) {
    (void)ident; (void)view;
    WCHAR *url = NULL;
    CALL(args, 3, (void *, WCHAR **), &url);
    if (!url) return;
    bool own = starts_with(url, HOME) || starts_with(url, L"about:") || starts_with(url, L"blob:") || starts_with(url, L"data:");
    bool away = !own && starts_with(url, L"https://") && W.redirects;
    if (away) W.went_away = true;
    if (!own && !away) { W.was_refused = true; CALL(args, 8, (void *, BOOL), TRUE); }
    S.CoTaskMemFree(url);
}

static void on_new_window(uint32_t ident, void *view, void *args) { (void)ident; (void)view; CALL(args, 6, (void *, BOOL), TRUE); }

// Nobody can answer a question on the desktop: the camera, the place, notices and the rest are refused.
static void on_permission(uint32_t ident, void *view, void *args) { (void)ident; (void)view; CALL(args, 7, (void *, int), 2); }

// Nothing can be shown any more: the wallpaper ends and says why, and the manager starts it again.
static void fail(const char *why) {
    if (!W.has_failed) fprintf(stderr, "fondo: %s\n", why);
    W.has_failed = true;
    fondo_wake();
}

static void on_failure(uint32_t ident, void *view, void *args) {
    (void)ident;
    int kind = 0;
    CALL(args, 3, (void *, int *), &kind);
    if (kind == 1) { View_Reload(view); return; }
    if (kind == 0) fail("the browser that shows the page has ended");
}

static void on_message(uint32_t ident, void *view, void *args) {
    (void)view;
    WCHAR *text = NULL;
    CALL(args, 5, (void *, WCHAR **), &text);
    // Bounded: a page that floods messages must not grow our memory.
    if (text && W.inbox_n < MAX_INBOX) {
        int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
        char *out = n > 1 ? malloc((size_t)n) : NULL;
        if (out) {
            WideCharToMultiByte(CP_UTF8, 0, text, -1, out, n, NULL, NULL);
            W.inbox[(W.inbox_first + W.inbox_n++) % MAX_INBOX] = (Message){ident, out, (size_t)n - 1};
        }
    }
    if (text) S.CoTaskMemFree(text);
    fondo_signal();
}

// Only the entry of a wallpaper without a page of its own is asked here.
static void on_request(uint32_t ident, void *view, void *args) {
    (void)ident; (void)view;
    // The page of a video asks for the video under the same address, and that comes from the folder.
    int context = 0;
    if (FAILED(CALL(args, 7, (void *, int *), &context)) || context != 1) return;
    __typeof__(&CreateStreamOnHGlobal) new_stream = (void *)GetProcAddress(GetModuleHandleW(L"combase.dll"), "CreateStreamOnHGlobal");
    IStream *stream = NULL;
    void *response = NULL;
    if (FAILED(new_stream(NULL, TRUE, &stream))) return;
    IStream_Write(stream, W.page, (ULONG)W.page_n, NULL);
    IStream_Seek(stream, (LARGE_INTEGER){0}, STREAM_SEEK_SET, NULL);
    if (SUCCEEDED(Env_CreateResponse(W.env, stream, 200, L"OK", L"Content-Type: text/html; charset=utf-8", &response))) CALL(args, 5, (void *, void *), response);
    RELEASE(response);
    RELEASE(stream);
}

static void close_page(Page *p) {
    RELEASE(p->view19);
    RELEASE(p->view);
    if (p->controller) Ctl_Close(p->controller);
    RELEASE(p->controller);
}

static void on_script(uint32_t ident, void *a, void *b) {
    (void)a; (void)b;
    // The script that goes before the page is in place.
    Page *p = page_of(ident);
    if (p && p->view) View_Navigate(p->view, W.url);
}

static void on_controller(uint32_t ident, void *hr, void *controller) {
    Page *p = page_of(ident);
    if ((HRESULT)(intptr_t)hr < 0 || !controller) { fail("the browser did not open the page"); return; }
    IUnknown_AddRef((IUnknown *)controller);
    if (!p) { Ctl_Close(controller); RELEASE(controller); return; }
    p->opening = false;
    p->controller = controller;
    void *c2 = NULL, *c3 = NULL, *v3 = NULL, *settings = NULL;
    int64_t token;
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)controller, &IID_Ctl2, &c2))) Ctl2_SetBackground(c2, ((Color){255, 0, 0, 0}));
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)controller, &IID_Ctl3, &c3))) { Ctl3_SetDetectsScale(c3, FALSE); Ctl3_SetScale(c3, p->scale); }
    Ctl_SetBounds(controller, p->place);
    Ctl_SetVisible(controller, TRUE);
    if (SUCCEEDED(Ctl_GetView(controller, &p->view))) {
        if (SUCCEEDED(View_GetSettings(p->view, &settings))) {
            // Dialogs, status bar, tools, menus, host objects, zoom and error pages.
            for (int i = 8; i <= 20; i += 2) CALL(settings, i, (void *, BOOL), FALSE);
        }
        if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)p->view, &IID_View3, &v3))) View3_MapFolder(v3, SITE, W.root);
        IUnknown_QueryInterface((IUnknown *)p->view, &IID_View19, &p->view19);
        WITH(handler(on_navigation, ident), View_OnNavigation(p->view, it, &token));
        WITH(handler(on_new_window, ident), View_OnWindow(p->view, it, &token));
        WITH(handler(on_permission, ident), View_OnPermission(p->view, it, &token));
        WITH(handler(on_failure, ident), View_OnFailure(p->view, it, &token));
        WITH(handler(on_message, ident), View_OnMessage(p->view, it, &token));
        if (W.page_n) {
            View_FilterRequests(p->view, W.url);
            WITH(handler(on_request, ident), View_OnRequest(p->view, it, &token));
        }
        WITH(handler(on_script, ident), View_AddScript(p->view, W.preload, it));
    }
    RELEASE(settings); RELEASE(v3); RELEASE(c3); RELEASE(c2);
}

static void open_page(Page *p) {
    if (!W.env || p->opening || p->controller) return;
    void *env10 = NULL, *options = NULL;
    p->opening = true;
    Handler *h = handler(on_controller, p->ident);
    // Nothing of a page stays on the disk.
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)W.env, &IID_Env10, &env10)) && SUCCEEDED(Env10_CreateOptions(env10, &options))) {
        Options_SetPrivate(options, TRUE);
        Env10_CreateController(env10, p->window, options, h);
    } else Env_CreateController(W.env, p->window, h);
    if (h) handler_release(h);
    RELEASE(options);
    RELEASE(env10);
}

static void on_environment(uint32_t ident, void *hr, void *env) {
    (void)ident;
    if ((HRESULT)(intptr_t)hr < 0 || !env) { fail("WebView2 did not start"); return; }
    IUnknown_AddRef((IUnknown *)env);
    W.env = env;
    for (uint32_t i = 0; i < W.count; i++) open_page(&W.pages[i]);
}

void web_page(uint32_t ident, HWND window, double scale, const RECT *place) {
    Page *p = page_of(ident);
    if (!p) {
        if (W.count == MAX_PAGES) return;
        p = &W.pages[W.count++];
        *p = (Page){.ident = ident};
    }
    if (p->window != window) { close_page(p); p->opening = false; p->window = window; }
    p->scale = scale;
    p->place = *place;
    if (p->controller) Ctl_SetBounds(p->controller, *place);
    open_page(p);
}

void web_close(uint32_t ident) {
    Page *p = page_of(ident);
    if (!p) return;
    close_page(p);
    *p = W.pages[--W.count];
}

// A page that is paused gives back what it can.
void web_pause(uint32_t ident, bool paused) {
    Page *p = page_of(ident);
    if (!p || !p->view19 || p->low == paused) return;
    p->low = paused;
    View19_SetMemory(p->view19, paused);
}

bool web_has_failed(void) { return W.has_failed; }

// ---- the environment ---------------------------------------------------------------------------

// The WebView2 that Windows has, from where its installer says. The loader of Microsoft does the same.
static HMODULE open_runtime(void) {
    static const WCHAR KEY[] = L"SOFTWARE\\Microsoft\\EdgeUpdate\\ClientState\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
    for (int i = 0; i < 2; i++) {
        WCHAR path[MAX_PATH + 64];
        DWORD n = MAX_PATH * sizeof *path;
        if (RegGetValueW(roots[i], KEY, L"EBWebView", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, NULL, path, &n)) continue;
        wcscat(path, L"\\EBWebView\\x64\\EmbeddedBrowserWebView.dll");
        HMODULE m = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (m) return m;
    }
    return NULL;
}

// The folder of the browser. Two processes that share one share the browser too, and it ends with the
// first of them: so each takes the first folder that nobody has locked.
static bool take_folder(WCHAR *path) {
    size_t base = wcslen(path);
    for (int i = 0; i < 64; i++) {
        WCHAR lock[MAX_PATH + 96];
        swprintf(path + base, 8, L"\\%d", i);
        CreateDirectoryW(path, NULL);
        swprintf(lock, MAX_PATH + 96, L"%ls\\lock", path);
        // Windows lets go of it when this process ends, however it ends.
        if (CreateFileW(lock, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, NULL) != INVALID_HANDLE_VALUE) return true;
    }
    return false;
}

static WCHAR *wide(const uint8_t *s, size_t n, const WCHAR *before) {
    size_t head = wcslen(before);
    WCHAR *out = malloc((head + n + 1) * sizeof *out);
    if (!out) return NULL;
    memcpy(out, before, head * sizeof *out);
    int len = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, out + head, (int)n) : 0;
    out[head + (size_t)MAX(len, 0)] = 0;
    return out;
}

// The address of a file of the wallpaper: everything but letters, digits and a few signs is escaped.
static bool address(const uint8_t *entry, size_t n) {
    size_t at = wcslen(HOME);
    wcscpy(W.url, HOME);
    for (size_t i = 0; i < n; i++) {
        uint8_t c = entry[i] == '\\' ? '/' : entry[i];
        if (at + 4 > MAX_URL) return false;
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("/-_.~", c);
        if (plain && c) W.url[at++] = c;
        else at += (size_t)swprintf(W.url + at, 4, L"%%%02X", c);
    }
    W.url[at] = 0;
    return true;
}

// Whether pages may go to other sites. 1 if the pages already went, or tried to, the other way.
int32_t fondo_web_redirects(int32_t on) {
    W.redirects = on != 0;
    return on ? W.was_refused : W.went_away;
}

// `page`, when not empty, is served as the entry instead of a file.
int32_t fondo_web(const uint8_t *root, size_t nr, const uint8_t *entry, size_t ne, const uint8_t *page, size_t np, const uint8_t *preload, size_t nj) {
    WCHAR given[2048], file[4096], data[MAX_PATH + 80];
    if (!fondo_text(root, nr, given, 2048) || !GetFullPathNameW(given, 2048, W.root, NULL) || !address(entry, ne)) return E_NO_ENTRY;
    if (!np) {
        WCHAR *name = wide(entry, ne, L"");
        swprintf(file, 4096, L"%ls\\%ls", W.root, name ? name : L"");
        free(name);
        DWORD kind = GetFileAttributesW(file);
        if (kind == INVALID_FILE_ATTRIBUTES || kind & FILE_ATTRIBUTE_DIRECTORY) return E_NO_ENTRY;
    }
    W.page = np ? malloc(np) : NULL;
    if (np && !W.page) return E_NO_ENTRY;
    if (np) memcpy(W.page, page, np);
    W.page_n = np;
    W.preload = wide(preload, nj, L"window.ipc={postMessage:function(s){window.chrome.webview.postMessage(String(s));}};\n");
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", data, MAX_PATH);
    HMODULE m = n && n < MAX_PATH ? open_runtime() : NULL;
    HRESULT(STDAPICALLTYPE *create)(bool, int, PCWSTR, void *, void *) = m ? (void *)GetProcAddress(m, "CreateWebViewEnvironmentWithOptionsInternal") : NULL;
    if (!create || !W.preload) return E_NO_PAGES;
    wcscat(data, L"\\Sanguina");
    CreateDirectoryW(data, NULL);
    wcscat(data, L"\\pages");
    CreateDirectoryW(data, NULL);
    if (!take_folder(data)) return E_NO_PAGES;
    fondo_show_web();
    HRESULT hr = E_FAIL;
    WITH(handler(on_environment, 0), hr = create(true, 0, data, &G_options, it));
    return SUCCEEDED(hr) ? 0 : E_NO_PAGES;
}

// Copies the next page message, tells whose it is, and returns its length; 0 when there is none.
size_t fondo_web_message(uint32_t *ident, uint8_t *out, size_t cap) {
    while (W.inbox_n) {
        Message m = W.inbox[W.inbox_first];
        W.inbox_first = (W.inbox_first + 1) % MAX_INBOX;
        W.inbox_n--;
        bool fits = m.n && m.n <= cap;
        if (fits) { *ident = m.ident; memcpy(out, m.text, m.n); }
        free(m.text);
        if (fits) return m.n;
    }
    return 0;
}

void fondo_web_run(uint32_t ident, const uint8_t *js, size_t n) {
    Page *p = page_of(ident);
    if (!p || !p->view) return;
    WCHAR *text = wide(js, n, L"");
    if (text) View_Run(p->view, text);
    free(text);
}
