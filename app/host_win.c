// Windows bridge. It owns one window per display behind the icons of the desktop, with a visual of
// DirectComposition where renderers, videos and animated images are shown, and reports raw signals;
// every decision (what to pause, where to place the picture) is made in Blood.
#include "system_win.h"
#include <ctype.h>
#include <math.h>

enum { S_QUIT = 1, S_TICK = 2, S_CHANGED = 4, S_DISPLAYS = 8, S_INPUT = 16 };
enum { D_ASLEEP = 1, D_OCCLUDED = 2, D_PRIMARY = 4 };
enum { SYS_LOCKED = 1, SYS_LOW_POWER = 2, SYS_BATTERY = 4 };
enum { K_NONE, K_IMAGE, K_VIDEO, K_WEB, K_CANVAS, K_SHADER };
enum { MAX_DISPLAYS = 16, MAX_PARTS = 8 };

typedef struct { double now; uint32_t flags; uint32_t displays; } FondoState;
// Rectangles are pixels of the virtual screen, the space of the windows.
typedef struct {
    uint32_t id, flags;
    int32_t left, top, right, bottom;
    int32_t work_left, work_top, work_right, work_bottom;
    int32_t safe_top;
    uint32_t px_width, px_height;
    float scale;
} FondoDisplayInfo;
typedef struct { int32_t pid, left, top, right, bottom, is_opaque; } FondoWindowInfo;
// kind: 0 move, 1 press, 2 release.
typedef struct { double x, y; uint32_t kind, pad; } FondoMouse;
typedef struct { double gpu_seconds; uint64_t gpu_frames; } FondoStats;

System S;

// ---- DirectComposition -------------------------------------------------------------------------

// Its headers are only for C++, so the few methods that are used are called by their place in the
// interface. Of two with the same name, the one that was declared last goes first.
#define METHOD(o, i) ((*(void ***)(o))[i])
#define CALL(o, i, types, ...) ((HRESULT(STDMETHODCALLTYPE *) types)METHOD(o, i))(o, ##__VA_ARGS__)
// IDCompositionDesktopDevice and IDCompositionDevice3
#define Device_Commit(o) CALL(o, 3, (void *))
#define Device_CreateVisual(o, out) CALL(o, 6, (void *, void **), out)
#define Device_CreateTargetForHwnd(o, hwnd, out) CALL(o, 24, (void *, HWND, BOOL, void **), hwnd, FALSE, out)
#define Device_CreateSurfaceFromHandle(o, handle, out) CALL(o, 25, (void *, HANDLE, IUnknown **), handle, out)
#define Device3_CreateColorMatrixEffect(o, out) CALL(o, 26, (void *, void **), out)
#define Device3_CreateTableTransferEffect(o, out) CALL(o, 32, (void *, void **), out)
// IDCompositionTarget and IDCompositionVisual
#define Target_SetRoot(o, visual) CALL(o, 3, (void *, void *), visual)
#define Visual_SetTransform(o, matrix) CALL(o, 8, (void *, const Matrix *), matrix)
#define Visual_SetEffect(o, effect) CALL(o, 10, (void *, void *), effect)
#define Visual_SetInterpolation(o, mode) CALL(o, 11, (void *, int), mode)
#define Visual_SetContent(o, content) CALL(o, 15, (void *, IUnknown *), content)
#define Visual_AddAbove(o, visual, other) CALL(o, 16, (void *, void *, BOOL, void *), visual, TRUE, other)
// IDCompositionFilterEffect and the ones that come from it
#define Effect_SetInput(o, input) CALL(o, 3, (void *, UINT, void *, UINT), 0, input, 0)
#define ColorMatrix_SetMatrix(o, m) CALL(o, 4, (void *, const float *), m)
#define ColorMatrix_SetClamp(o, on) CALL(o, 8, (void *, BOOL), on)
#define Table_SetRed(o, values, n) CALL(o, 4, (void *, const float *, UINT), values, n)
#define Table_SetGreen(o, values, n) CALL(o, 5, (void *, const float *, UINT), values, n)
#define Table_SetBlue(o, values, n) CALL(o, 6, (void *, const float *, UINT), values, n)

typedef struct { float m11, m12, m21, m22, dx, dy; } Matrix;
static const GUID IID_DesktopDevice = {0x5F4633FE, 0x1E08, 0x4CB8, {0x8C, 0x75, 0xCE, 0x24, 0x33, 0x3F, 0x56, 0x02}};
static const GUID IID_Device3 = {0x0987CB06, 0xF916, 0x48BF, {0x8D, 0x35, 0xCE, 0x76, 0x41, 0x78, 0x1B, 0xD9}};
enum { INTERPOLATION_LINEAR = 1 };

// ---- state -------------------------------------------------------------------------------------

typedef struct {
    uint32_t ident;
    HMONITOR monitor;
    RECT area, work;             // the monitor, or a column of it in a simulation
    float scale;
    bool is_primary;
    HWND window;
    void *target, *root, *black, *visual;   // DirectComposition: the window, and what goes from back to front
    GraficaLayer *layer;         // what a renderer draws into; its address stays
    IUnknown *shown;             // the content of the visual, with a reference of ours: the visual may have none
    bool is_layered;             // the window has its pixels in GDI: it is a still picture
    bool paused, painted, revealed, fresh;
    Place place, put;            // what Blood asked for, and where the video is now
} Display;

static struct {
    Display all[MAX_DISPLAYS];
    uint32_t count, only, parts;
    bool is_split;
    int kind;
    HWND observer;               // hears what Windows tells of the session, the displays and the power
    UINT taskbar_created;
    HWND parent, below;          // the window of Explorer that holds ours, and the one they stay under
    bool explorer_is_new;
    void *device, *device3;      // DirectComposition
    void *effect;                // the user's colors, or NULL
    HWINEVENTHOOK hooks[2];
    // Signals.
    bool tick, changed, displays_changed, sleeps, locked;
    _Atomic bool quit;
    HANDLE woken, timer;
    // Frames.
    double fps, next, vblank, refresh, asked_dwm;
    bool ticks, still;
    double picture_at;           // when the next frame of an animated image is due, or 0
    double rate, volume;
    bool video_shown;
    bool covers_icons;
    // Mouse.
    bool tracks, was_down;
    double mouse_at;
    POINT cursor;
} H = {.rate = 1, .parts = 1};

static GraficaLayer *G_retired[MAX_DISPLAYS * 4];
static uint32_t G_retired_count;

void fondo_wake(void) { SetEvent(H.woken); }
void fondo_signal(void) { H.changed = true; fondo_wake(); }

HMODULE fondo_library(const WCHAR *name) { return LoadLibraryExW(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32); }

static bool load_system(void) {
    if (S.CoTaskMemFree) return true;
    bool ok = true;
    HMODULE m;
#define LOAD(name) ok = (S.name = m ? (void *)GetProcAddress(m, #name) : NULL) && ok;
    m = fondo_library(L"user32.dll"); USER32(LOAD)
    m = fondo_library(L"gdi32.dll"); GDI32(LOAD)
    m = fondo_library(L"dwmapi.dll"); DWM(LOAD)
    m = fondo_library(L"shcore.dll"); SHCORE(LOAD)
    m = fondo_library(L"wtsapi32.dll"); WTSAPI32(LOAD)
    m = fondo_library(L"combase.dll"); COMBASE(LOAD)
#undef LOAD
    return ok;
}

bool fondo_text(const uint8_t *s, size_t n, WCHAR *out, size_t cap) {
    int len = n && n < cap ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)s, (int)n, out, (int)cap - 1) : 0;
    out[len > 0 ? len : 0] = 0;
    return len > 0;
}

double fondo_clock(void) {
    static double rate;
    LARGE_INTEGER t;
    if (!rate) { QueryPerformanceFrequency(&t); rate = (double)t.QuadPart; }
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / rate;
}

// The heap of Windows gives back what is freed, so there is nothing to ask for.
void fondo_lean(void) {}

// ---- standard input ----------------------------------------------------------------------------

// Windows cannot wait for a pipe and for messages at once, so a thread reads it.
static struct { SRWLOCK lock; HANDLE arrived; uint8_t *bytes; size_t n, cap; bool started, ended; } I = {.lock = SRWLOCK_INIT};

static DWORD WINAPI read_input(void *in) {
    for (uint8_t chunk[4096];;) {
        DWORD n = 0;
        bool ok = ReadFile(in, chunk, sizeof chunk, &n, NULL) && n;
        AcquireSRWLockExclusive(&I.lock);
        if (ok && I.n + n > I.cap) {
            size_t cap = MAX(I.cap * 2, I.n + n);
            uint8_t *grown = realloc(I.bytes, cap);
            if (grown) { I.bytes = grown; I.cap = cap; } else ok = false;
        }
        if (ok) { memcpy(I.bytes + I.n, chunk, n); I.n += n; } else I.ended = true;
        ReleaseSRWLockExclusive(&I.lock);
        SetEvent(I.arrived);
        fondo_wake();
        if (!ok) return 0;
    }
}

static bool input_is_waiting(void) {
    AcquireSRWLockShared(&I.lock);
    bool some = I.started && (I.n || I.ended);
    ReleaseSRWLockShared(&I.lock);
    return some;
}

// Bytes of standard input: their count, 0 for none yet, -1 at the end, -2 if it is no pipe.
int64_t fondo_input(double timeout, uint8_t *out, size_t cap) {
    if (!I.started) {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (!in || in == INVALID_HANDLE_VALUE || GetFileType(in) != FILE_TYPE_PIPE) return -2;
        if (!H.woken) H.woken = CreateEventW(NULL, FALSE, FALSE, NULL);
        I.arrived = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE thread = I.arrived ? CreateThread(NULL, 64 * 1024, read_input, in, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
        if (!thread) return -1;
        CloseHandle(thread);
        I.started = true;
    }
    for (double end = fondo_clock() + timeout;;) {
        AcquireSRWLockExclusive(&I.lock);
        size_t n = MIN(I.n, cap);
        if (n) { memcpy(out, I.bytes, n); I.n -= n; memmove(I.bytes, I.bytes + n, I.n); }
        bool ended = I.ended;
        ReleaseSRWLockExclusive(&I.lock);
        double left = end - fondo_clock();
        if (n) return (int64_t)n;
        if (ended) return -1;
        if (left <= 0) return 0;
        WaitForSingleObject(I.arrived, (DWORD)ceil(left * 1000));
    }
}

// ---- the desktop -------------------------------------------------------------------------------

static HWND icons_in(HWND window) { return S.FindWindowExW(window, NULL, L"SHELLDLL_DefView", NULL); }

static BOOL CALLBACK find_icons(HWND window, LPARAM out) {
    if (!icons_in(window)) return TRUE;
    *(HWND *)out = window;
    return FALSE;
}

// Asks Explorer to split the desktop, and finds where a wallpaper goes. Since Windows 11 24H2 the icons
// are a child of Progman, and ours goes right below them; before, it goes in the window that Explorer
// makes behind the one of the icons.
static bool find_desktop(void) {
    HWND progman = S.FindWindowW(L"Progman", NULL);
    H.parent = H.below = NULL;
    if (!progman) return false;
    DWORD_PTR result;
    S.SendMessageTimeoutW(progman, 0x052C, 0xD, 1, SMTO_NORMAL | SMTO_ABORTIFHUNG, 1000, &result);
    for (int tries = 0; tries < 5; tries++) {
        HWND icons = icons_in(progman);
        bool raised = S.GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP;
        if (icons && (raised || S.FindWindowExW(progman, NULL, L"WorkerW", NULL))) { H.parent = progman; H.below = icons; return true; }
        HWND top = NULL;
        S.EnumWindows(find_icons, (LPARAM)&top);
        HWND worker = top && top != progman ? S.FindWindowExW(NULL, top, L"WorkerW", NULL) : NULL;
        if (worker) { H.parent = worker; return true; }
        if (!tries) S.SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_NORMAL | SMTO_ABORTIFHUNG, 1000, &result);
        Sleep(40);
    }
    // Without animations Explorer may not split it. Below the icons is still right.
    H.parent = progman;
    H.below = icons_in(progman);
    return true;
}

static LRESULT CALLBACK on_wallpaper(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    default: return S.DefWindowProcW(window, message, w, l);
    }
}

// Where a window goes among its siblings: right below the icons, or above everything to cover them.
static HWND after(void) { return H.covers_icons ? HWND_TOP : H.below ? H.below : HWND_TOP; }

static void put_window(Display *d) {
    POINT at = {d->area.left, d->area.top};
    S.MapWindowPoints(NULL, H.parent, &at, 1);
    S.SetWindowPos(d->window, after(), at.x, at.y, d->area.right - d->area.left, d->area.bottom - d->area.top, SWP_NOACTIVATE | (d->revealed ? SWP_SHOWWINDOW : 0));
}

static void close_window(Display *d) {
    RELEASE(d->visual);
    RELEASE(d->black);
    RELEASE(d->root);
    RELEASE(d->target);
    RELEASE(d->shown);
    if (d->window && S.IsWindow(d->window)) S.DestroyWindow(d->window);
    d->window = NULL;
}

// What was there stays visible until the first frame, so the window is made hidden.
static bool open_window(Display *d, bool layered) {
    close_window(d);
    d->is_layered = layered;
    // Since Windows 11 24H2 a layered window that has a redirection bitmap shows nothing here, and no call fails.
    DWORD style = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_NOPARENTNOTIFY | WS_EX_NOREDIRECTIONBITMAP | (layered ? WS_EX_LAYERED : 0);
    d->window = S.CreateWindowExW(style, L"SanguinaWallpaper", L"", WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 16, 16, H.parent, NULL, GetModuleHandleW(NULL), NULL);
    if (!d->window) return false;
    if (!layered && H.kind != K_WEB) {
        if (FAILED(Device_CreateTargetForHwnd(H.device, d->window, &d->target)) || FAILED(Device_CreateVisual(H.device, &d->root)) ||
            FAILED(Device_CreateVisual(H.device, &d->black)) || FAILED(Device_CreateVisual(H.device, &d->visual))) return false;
        Visual_SetInterpolation(d->visual, INTERPOLATION_LINEAR);
        if (H.effect) Visual_SetEffect(d->visual, H.effect);
        Visual_AddAbove(d->root, d->black, NULL);
        Visual_AddAbove(d->root, d->visual, d->black);
        Target_SetRoot(d->target, d->root);
        Device_Commit(H.device);
    }
    put_window(d);
    return true;
}

// Explorer puts its own window above ours when it draws the desktop again.
static void keep_places(void) {
    for (uint32_t i = 0; i < H.count; i++) {
        Display *d = &H.all[i];
        if (!d->window || !d->revealed || !S.IsWindow(d->window)) continue;
        bool is_out = false, below_icons = false;
        for (HWND w = S.GetWindow(d->window, GW_HWNDPREV); w; w = S.GetWindow(w, GW_HWNDPREV)) {
            WCHAR name[32] = L"";
            S.GetClassNameW(w, name, 32);
            if (w == H.below) below_icons = true;
            else if (!wcscmp(name, L"WorkerW")) is_out = true;
        }
        if (is_out || (H.below && below_icons == H.covers_icons)) put_window(d);
    }
}

// ---- content -----------------------------------------------------------------------------------

static uint32_t width_of(const Display *d) { return (uint32_t)(d->area.right - d->area.left); }
static uint32_t height_of(const Display *d) { return (uint32_t)(d->area.bottom - d->area.top); }

// Black behind a picture that leaves part of the display free, where the picture of Windows would show.
static void show_black(Display *d, const Place *p) {
    static IDXGISwapChain1 *chain;
    enum { SIDE = 8 };
    bool covers = p->x <= 0 && p->y <= 0 && p->x + (int64_t)p->w >= width_of(d) && p->y + (int64_t)p->h >= height_of(d);
    ID3D11Device *device = H.kind == K_IMAGE ? picture_device() : H.kind == K_VIDEO ? movie_device() : NULL;
    if (!covers && !chain && device && (chain = new_chain(device, SIDE, SIDE))) IDXGISwapChain1_Present(chain, 0, 0);
    Visual_SetContent(d->black, covers ? NULL : (IUnknown *)chain);
    Visual_SetTransform(d->black, (&(Matrix){(float)width_of(d) / SIDE, 0, 0, (float)height_of(d) / SIDE, 0, 0}));
}

static Place whole(const Display *d) { return (Place){0, 0, width_of(d), height_of(d), false, false}; }

static void set_content(Display *d, IUnknown *content) {
    if (content == d->shown) return;
    Visual_SetContent(d->visual, content);
    IUnknown_AddRef(content);
    RELEASE(d->shown);
    d->shown = content;
}

// Puts content of `w` x `h` pixels in a place of the display.
static void put_content(Display *d, IUnknown *content, uint32_t w, uint32_t h, Place p) {
    if (!d->visual || !content || !w || !h) return;
    set_content(d, content);
    Matrix m = {(float)p.w / (float)w, 0, 0, (float)p.h / (float)h, (float)p.x, (float)p.y};
    if (p.flip_x) { m.m11 = -m.m11; m.dx += (float)p.w; }
    if (p.flip_y) { m.m22 = -m.m22; m.dy += (float)p.h; }
    Visual_SetTransform(d->visual, &m);
    show_black(d, &p);
    Device_Commit(H.device);
}

static void show_content(Display *d, IUnknown *content, uint32_t w, uint32_t h) { put_content(d, content, w, h, d->place.w ? d->place : whole(d)); }

IUnknown *content_of(HANDLE surface) {
    IUnknown *out = NULL;
    return SUCCEEDED(Device_CreateSurfaceFromHandle(H.device, surface, &out)) ? out : NULL;
}

// Where the canvas of a shader goes, which has only the part of the picture that the display shows.
static Place place_of_shader(const Display *d) {
    uint32_t w, h;
    RECT part;
    const Place *p = &d->place;
    if (!p->w || !shader_part(d->ident, &w, &h, &part)) return whole(d);
    double kx = (double)p->w / w, ky = (double)p->h / h;
    double x = (p->flip_x ? (LONG)w - part.right : part.left) * kx, y = (p->flip_y ? (LONG)h - part.bottom : part.top) * ky;
    return (Place){p->x + (int32_t)lround(x), p->y + (int32_t)lround(y), (uint32_t)lround((part.right - part.left) * kx), (uint32_t)lround((part.bottom - part.top) * ky), p->flip_x, p->flip_y};
}

static void show_shader(Display *d) {
    uint32_t w, h;
    RECT part;
    IUnknown *content = shader_content(d->ident);
    if (!d->visual || !d->place.w || !content || !shader_part(d->ident, &w, &h, &part)) return;
    set_content(d, content);
    const Place *p = &d->place;
    float kx = (float)p->w / (float)w, ky = (float)p->h / (float)h;
    Matrix m = {kx, 0, 0, ky, (float)p->x + (float)part.left * kx, (float)p->y + (float)part.top * ky};
    if (p->flip_x) { m.m11 = -m.m11; m.dx = (float)p->x + (float)p->w - (float)part.left * kx; }
    if (p->flip_y) { m.m22 = -m.m22; m.dy = (float)p->y + (float)p->h - (float)part.top * ky; }
    Visual_SetTransform(d->visual, &m);
    Device_Commit(H.device);
}

static void refresh(Display *d) {
    if (H.kind == K_WEB && d->window) {
        Place p = d->place.w ? d->place : (Place){0, 0, width_of(d), height_of(d), false, false};
        web_page(d->ident, d->window, d->scale, &(RECT){p.x, p.y, p.x + (LONG)p.w, p.y + (LONG)p.h});
    }
    if (H.kind == K_CANVAS && d->layer && d->layer->content) show_content(d, d->layer->content, width_of(d), height_of(d));
    if (H.kind == K_SHADER) show_shader(d);
    if (H.kind == K_IMAGE) {
        uint32_t w = 0, h = 0;
        IUnknown *moving = picture_content(&w, &h);
        if (moving) show_content(d, moving, w, h);
        else if (d->is_layered && d->place.w && picture_paint(d->window, width_of(d), height_of(d), &d->place)) d->painted = true;
    }
}

static void refresh_video(void) {
    MovieScreen all[MAX_DISPLAYS];
    MovieContent contents[MAX_DISPLAYS] = {0};
    if (H.kind != K_VIDEO) return;
    for (uint32_t i = 0; i < H.count; i++) {
        const Display *d = &H.all[i];
        // Nothing is known of its place until Blood has seen it.
        if (!d->place.w) return;
        all[i] = (MovieScreen){width_of(d), height_of(d), d->place, !d->paused};
    }
    movie_show(all, H.count, contents);
    for (uint32_t i = 0; i < H.count; i++) {
        Display *d = &H.all[i];
        const MovieContent *c = &contents[i];
        Place p = c->is_placed ? whole(d) : d->place;
        if (!c->what || (c->what == d->shown && !memcmp(&p, &d->put, sizeof p))) continue;
        d->put = p;
        put_content(d, c->what, c->w, c->h, p);
    }
}

// Shows what the renderer drew since the last time, on all displays at once.
static void present_layers(void) {
    for (uint32_t i = 0; i < H.count; i++) {
        GraficaLayer *l = H.all[i].layer;
        if (!l || !l->is_due || !l->content) continue;
        l->is_due = false;
        if (SUCCEEDED(IDXGISwapChain1_Present((IDXGISwapChain1 *)l->content, 1, 0))) atomic_fetch_add(&l->frames, 1);
    }
}

// Renderers make their swap chains and drop them when they like.
static void bind_layers(void) {
    if (H.kind == K_VIDEO) refresh_video();
    if (H.kind != K_CANVAS) return;
    for (uint32_t i = 0; i < H.count; i++) if (H.all[i].layer && H.all[i].layer->content && H.all[i].layer->content != H.all[i].shown) refresh(&H.all[i]);
}

static bool all_paused(void) {
    for (uint32_t i = 0; i < H.count; i++) if (!H.all[i].paused) return false;
    return true;
}

// ---- frames ------------------------------------------------------------------------------------

// Asks for the next frame right after a refresh of the display: a timer that drifts across them shows
// some frames twice and others never.
static void arm(void) {
    double now = fondo_clock(), step = 1 / MAX(H.fps, 1);
    if (now - H.asked_dwm > 1) {
        DWM_TIMING_INFO t = {.cbSize = sizeof t};
        LARGE_INTEGER rate;
        QueryPerformanceFrequency(&rate);
        H.asked_dwm = now;
        H.refresh = 0;
        if (SUCCEEDED(S.DwmGetCompositionTimingInfo(NULL, &t)) && t.qpcRefreshPeriod) {
            H.refresh = (double)t.qpcRefreshPeriod / (double)rate.QuadPart;
            H.vblank = (double)t.qpcVBlank / (double)rate.QuadPart;
        }
    }
    H.next += step;
    if (H.next < now || H.next > now + 2 * step) H.next = now + step;
    double at = H.next;
    if (H.refresh > 0.001) at = H.vblank + round((H.next - H.vblank) / H.refresh) * H.refresh + 0.0005;
    LARGE_INTEGER wait = {.QuadPart = -(LONGLONG)(MAX(at - now, 0.0001) * 1e7)};
    SetWaitableTimerEx(H.timer, &wait, 0, NULL, NULL, NULL, 0);
}

static void update_playback(void) {
    bool runs = !all_paused(), ticks = runs && !H.still && (H.kind == K_CANVAS || H.kind == K_SHADER);
    if (ticks && !H.ticks) { H.next = 0; H.ticks = true; arm(); }
    if (!ticks && H.ticks) { H.ticks = false; CancelWaitableTimer(H.timer); }
    if (H.kind == K_VIDEO) movie_play(runs);
    if (H.kind == K_IMAGE) {
        uint32_t w, h;
        bool moves = runs && picture_content(&w, &h);
        if (moves && !H.picture_at) H.picture_at = fondo_clock();
        if (!moves) H.picture_at = 0;
    }
}

// ---- displays ----------------------------------------------------------------------------------

typedef struct { Display all[MAX_DISPLAYS]; uint32_t count; } Found;

// The same number for the same display, also after it was unplugged. The application has a copy.
static uint32_t display_id(const WCHAR *device) {
    DISPLAY_DEVICEW d = {.cb = sizeof d};
    const WCHAR *name = S.EnumDisplayDevicesW(device, 0, &d, EDD_GET_DEVICE_INTERFACE_NAME) && d.DeviceID[0] ? d.DeviceID : device;
    uint32_t hash = 2166136261u;
    for (const WCHAR *c = name; *c; c++) hash = (hash ^ *c) * 16777619u;
    hash = (hash ^ hash >> 24) & 0xFFFFFF;
    return hash ? hash : 1;
}

static BOOL CALLBACK add_monitor(HMONITOR monitor, HDC dc, RECT *rect, LPARAM out) {
    (void)dc; (void)rect;
    Found *f = (Found *)out;
    MONITORINFOEXW m = {.cbSize = sizeof m};
    if (!S.GetMonitorInfoW(monitor, (MONITORINFO *)&m)) return TRUE;
    UINT x = 96, y = 96;
    S.GetDpiForMonitor(monitor, MONITOR_DPI, &x, &y);
    LONG w = (m.rcMonitor.right - m.rcMonitor.left) / (LONG)H.parts;
    for (uint32_t k = 0; k < H.parts && f->count < MAX_DISPLAYS; k++) {
        Display d = {.ident = display_id(m.szDevice) ^ k << 24, .monitor = monitor, .area = m.rcMonitor, .work = m.rcWork, .scale = (float)x / 96,
            .is_primary = m.dwFlags & MONITORINFOF_PRIMARY && !k};
        d.area.left += w * (LONG)k;
        d.area.right = d.area.left + w;
        d.work.left = MAX(d.work.left, d.area.left);
        d.work.right = MIN(d.work.right, d.area.right);
        if (H.only && d.ident != H.only) continue;
        // The main one goes first.
        uint32_t at = f->count++;
        if (d.is_primary && at) { f->all[at] = f->all[0]; at = 0; }
        f->all[at] = d;
    }
    return TRUE;
}

static void sync_displays(void) {
    if (H.kind == K_NONE) return;
    Found f = {.count = 0};
    S.EnumDisplayMonitors(NULL, NULL, add_monitor, (LPARAM)&f);
    bool layered = H.kind == K_IMAGE && !picture_moves();
    for (uint32_t i = 0; i < f.count; i++) {
        Display *d = &f.all[i];
        for (uint32_t k = 0; k < H.count; k++) if (H.all[k].ident == d->ident) {
            Display *old = &H.all[k];
            d->window = old->window; d->target = old->target; d->root = old->root; d->black = old->black; d->visual = old->visual; d->layer = old->layer; d->shown = old->shown; d->is_layered = old->is_layered;
            d->paused = old->paused; d->painted = old->painted; d->revealed = old->revealed; d->place = old->place; d->put = old->put;
            old->window = NULL; old->target = old->root = old->black = old->visual = NULL; old->layer = NULL; old->shown = NULL;
        }
        if (!d->layer && (d->layer = calloc(1, sizeof *d->layer))) d->layer->is_held = true;
    }
    for (uint32_t k = 0; k < H.count; k++) {
        if (H.kind == K_WEB && H.all[k].window) web_close(H.all[k].ident);
        if (H.kind == K_SHADER) shader_forget(H.all[k].ident);
        close_window(&H.all[k]);
        // The renderer may still hold it.
        if (H.all[k].layer && G_retired_count < MAX_DISPLAYS * 4) G_retired[G_retired_count++] = H.all[k].layer;
    }
    memcpy(H.all, f.all, sizeof H.all);
    H.count = f.count;
    for (uint32_t i = 0; i < H.count; i++) {
        Display *d = &H.all[i];
        if (!d->window || !S.IsWindow(d->window) || S.GetParent(d->window) != H.parent || d->is_layered != layered) { open_window(d, layered); refresh(d); }
        else put_window(d);
    }
    update_playback();
}

// Which display to use, 0 for all of them.
void fondo_target(uint32_t ident) { H.only = ident; sync_displays(); }

static LRESULT CALLBACK on_observer(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == H.taskbar_created && message) {
        // Explorer started again, and took our windows with it.
        H.explorer_is_new = true;
        return 0;
    }
    switch (message) {
    case WM_DISPLAYCHANGE: case WM_DPICHANGED: H.displays_changed = true; return 0;
    case WM_SETTINGCHANGE: if (w == SPI_SETWORKAREA) H.displays_changed = true; return 0;
    case WM_WTSSESSION_CHANGE:
        if (w == WTS_SESSION_LOCK) H.locked = true;
        if (w == WTS_SESSION_UNLOCK) H.locked = false;
        H.changed = true;
        return 0;
    case WM_POWERBROADCAST:
        if (w == PBT_POWERSETTINGCHANGE) {
            const POWERBROADCAST_SETTING *p = (const void *)l;
            if (IsEqualGUID(&p->PowerSetting, &GUID_CONSOLE_DISPLAY_STATE)) H.sleeps = p->Data[0] == 0;
        }
        H.changed = true;
        return TRUE;
    case WM_CLOSE: case WM_ENDSESSION: atomic_store(&H.quit, true); return 0;
    // One display more, and one less.
    case WM_USER + 1: case WM_USER + 2:
        if (H.is_split) { H.parts = message == WM_USER + 1 ? MIN(H.parts + 1, MAX_PARTS) : MAX(H.parts - 1, 1); H.displays_changed = true; }
        return 0;
    default: return S.DefWindowProcW(window, message, w, l);
    }
}

// Another window came to the front, or one was minimized or restored.
static void CALLBACK on_window(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object, LONG child, DWORD thread, DWORD time) {
    (void)hook; (void)event; (void)window; (void)object; (void)child; (void)thread; (void)time;
    H.changed = true;
}

static BOOL WINAPI on_console(DWORD event) {
    (void)event;
    atomic_store(&H.quit, true);
    fondo_wake();
    // Windows ends the process when this returns for some of the events.
    Sleep(3000);
    return TRUE;
}

int32_t fondo_init(void) {
    if (!load_system()) return E_NO_GPU;
    S.SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // WebView2 only works in an apartment of one thread.
    S.CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!H.woken) H.woken = CreateEventW(NULL, FALSE, FALSE, NULL);
    H.timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    // For trying several displays with one: every screen is split into this many, and messages change it.
    char split[8];
    H.is_split = GetEnvironmentVariableA("FONDO_DIVIDIR", split, sizeof split) > 0;
    if (H.is_split) H.parts = (uint32_t)MIN(MAX(atoi(split), 1), MAX_PARTS);

    HMODULE m = fondo_library(L"dcomp.dll");
    HRESULT(WINAPI *create)(IUnknown *, REFIID, void **) = m ? (void *)GetProcAddress(m, "DCompositionCreateDevice3") : NULL;
    if (!create || FAILED(create(NULL, &IID_DesktopDevice, &H.device))) return E_NO_GPU;
    IUnknown_QueryInterface((IUnknown *)H.device, &IID_Device3, &H.device3);

    HINSTANCE self = GetModuleHandleW(NULL);
    WNDCLASSW ours = {.lpfnWndProc = on_wallpaper, .hInstance = self, .lpszClassName = L"SanguinaWallpaper"};
    WNDCLASSW observer = {.lpfnWndProc = on_observer, .hInstance = self, .lpszClassName = L"SanguinaObserver"};
    S.RegisterClassW(&ours);
    S.RegisterClassW(&observer);
    H.taskbar_created = S.RegisterWindowMessageW(L"TaskbarCreated");
    // Not a window only for messages: those get no broadcasts.
    H.observer = S.CreateWindowExW(WS_EX_TOOLWINDOW, L"SanguinaObserver", L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, self, NULL);
    if (!H.observer || !H.woken || !H.timer || !find_desktop()) return E_NO_DISPLAY;
    S.WTSRegisterSessionNotification(H.observer, NOTIFY_FOR_THIS_SESSION);
    S.RegisterPowerSettingNotification(H.observer, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
    S.RegisterPowerSettingNotification(H.observer, &GUID_POWER_SAVING_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
    S.RegisterPowerSettingNotification(H.observer, &GUID_ACDC_POWER_SOURCE, DEVICE_NOTIFY_WINDOW_HANDLE);
    H.hooks[0] = S.SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, on_window, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    H.hooks[1] = S.SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, NULL, on_window, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    SetConsoleCtrlHandler(on_console, TRUE);
    Found f = {.count = 0};
    S.EnumDisplayMonitors(NULL, NULL, add_monitor, (LPARAM)&f);
    return f.count ? 0 : E_NO_DISPLAY;
}

// Gives every display a layer for a renderer in Blood, ticking at `fps`.
void fondo_canvas(double fps) {
    H.fps = fps;
    H.kind = K_CANVAS;
    sync_displays();
}

static Display *display(uint32_t ident) {
    for (uint32_t i = 0; i < H.count; i++) if (H.all[i].ident == ident) return &H.all[i];
    return NULL;
}

uint64_t fondo_layer(uint32_t ident) {
    Display *d = display(ident);
    return d ? (uint64_t)(uintptr_t)d->layer : 0;
}

// The renderer let go of the layers of removed displays.
void fondo_release_layers(void) {
    while (G_retired_count) free(G_retired[--G_retired_count]);
}

// A still picture needs no more frames until something changes.
void fondo_still(int32_t on) { H.still = on != 0; update_playback(); }

void fondo_fps(double fps) { H.fps = fps; }

// The last picture of a swap chain, as pixels. The swap chain keeps its GPU open, so this is what lets
// go of both.
static uint8_t *last_picture(IUnknown *chain, uint32_t *w, uint32_t *h) {
    IDXGISwapChain1 *c = NULL;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11Texture2D *shown = NULL, *copy = NULL;
    uint8_t *out = NULL;
    DXGI_SWAP_CHAIN_DESC1 d;
    HRESULT hr = IUnknown_QueryInterface(chain, &IID_IDXGISwapChain1, (void **)&c);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain1_GetDesc1(c, &d);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain1_GetDevice(c, &IID_ID3D11Device, (void **)&device);
    // The next one to be drawn is buffer 0, and the one that was shown is the last.
    if (SUCCEEDED(hr)) hr = IDXGISwapChain1_GetBuffer(c, d.BufferCount - 1, &IID_ID3D11Texture2D, (void **)&shown);
    D3D11_TEXTURE2D_DESC t = {.Width = d.Width, .Height = d.Height, .MipLevels = 1, .ArraySize = 1, .Format = d.Format, .SampleDesc = {1, 0}, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateTexture2D(device, &t, NULL, &copy);
    if (SUCCEEDED(hr)) {
        D3D11_MAPPED_SUBRESOURCE m;
        ID3D11Device_GetImmediateContext(device, &ctx);
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)copy, (ID3D11Resource *)shown);
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &m))) {
            if ((out = malloc((size_t)d.Width * d.Height * 4)))
                for (UINT y = 0; y < d.Height; y++) memcpy(out + (size_t)y * d.Width * 4, (uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)d.Width * 4);
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)copy, 0);
        }
    }
    *w = d.Width; *h = d.Height;
    RELEASE(copy); RELEASE(shown); RELEASE(ctx); RELEASE(device); RELEASE(c);
    return out;
}

// The renderer is gone. Its last picture goes to a window that Windows keeps by itself, so that nothing
// of the GPU is left here; the next renderer gets a window for it again.
void fondo_trim_layers(void) {
    for (uint32_t i = 0; i < H.count; i++) {
        Display *d = &H.all[i];
        if (!d->shown || d->is_layered) continue;
        uint32_t w, h;
        uint8_t *px = last_picture(d->shown, &w, &h);
        Place p = H.kind == K_SHADER ? place_of_shader(d) : d->place.w ? d->place : whole(d);
        Display old = *d;
        d->window = NULL; d->target = d->root = d->black = d->visual = NULL; d->shown = NULL;
        d->revealed = false;
        bool painted = px && open_window(d, true) && layer_paint(d->window, width_of(d), height_of(d), px, w, h, &p);
        free(px);
        d->revealed = old.revealed;
        if (painted && d->revealed) put_window(d);
        close_window(&old);
        Device_Commit(H.device);
        if (!painted) open_window(d, false);
    }
}

// A renderer that starts again after `fondo_trim_layers` needs windows that show what it draws.
static void restore_layers(void) {
    for (uint32_t i = 0; i < H.count; i++) {
        Display *d = &H.all[i];
        if (H.kind != K_CANVAS || !d->is_layered || !d->layer || !d->layer->content || !atomic_load(&d->layer->frames)) continue;
        HWND old = d->window;
        d->window = NULL;
        if (open_window(d, false)) refresh(d);
        S.DestroyWindow(old);
    }
}

// The user's colors: exponent of the curve, a 3x3 matrix by rows and what is added at the end; none
// when nothing changes. It works on sRGB values as stored.
void fondo_colors(const float *m, size_t n) {
    picture_colors(m, n);
    void *curve = NULL, *matrix = NULL;
    if (n == 11 && H.device3 && SUCCEEDED(Device3_CreateTableTransferEffect(H.device3, &curve)) && SUCCEEDED(Device3_CreateColorMatrixEffect(H.device3, &matrix))) {
        float table[256];
        for (int i = 0; i < 256; i++) table[i] = powf((float)i / 255, m[0]);
        Table_SetRed(curve, table, 256);
        Table_SetGreen(curve, table, 256);
        Table_SetBlue(curve, table, 256);
        // Its rows are the inputs and its columns the outputs.
        float by_input[20] = {m[1], m[4], m[7], 0, m[2], m[5], m[8], 0, m[3], m[6], m[9], 0, 0, 0, 0, 1, m[10], m[10], m[10], 0};
        ColorMatrix_SetMatrix(matrix, by_input);
        ColorMatrix_SetClamp(matrix, TRUE);
        Effect_SetInput(matrix, curve);
    }
    RELEASE(curve);
    RELEASE(H.effect);
    H.effect = matrix;
    for (uint32_t i = 0; i < H.count; i++) if (H.all[i].visual) Visual_SetEffect(H.all[i].visual, H.effect);
    if (H.device) Device_Commit(H.device);
}

// ---- pictures and videos -----------------------------------------------------------------------

int32_t fondo_image(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h, uint32_t *frames) {
    int32_t status = picture_open(path, n, w, h, frames);
    if (status) return status;
    H.kind = K_IMAGE;
    sync_displays();
    return 0;
}

// Decodes the image with its longer side at `side` and keeps `w` x `h` pixels around its center.
int32_t fondo_image_show(uint32_t side, uint32_t w, uint32_t h) {
    int32_t status = picture_show(side, w, h);
    if (status) return status;
    for (uint32_t i = 0; i < H.count; i++) {
        refresh(&H.all[i]);
        if (picture_content(&w, &h)) H.all[i].painted = true;
    }
    update_playback();
    return 0;
}

void fondo_show_web(void) {
    H.kind = K_WEB;
    sync_displays();
}

int32_t fondo_video(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h) {
    int32_t status = movie_open(path, n, w, h);
    if (status) return status;
    H.kind = K_VIDEO;
    sync_displays();
    return 0;
}

// A video can turn out to be broken while it plays.
int32_t fondo_video_state(void) { return movie_has_failed() ? E_BROKEN_VIDEO : 0; }

void fondo_sound(double volume) { movie_sound(volume); }

// Speed of a video or of an animated image.
void fondo_rate(double rate) { H.rate = rate; movie_rate(rate); }

// ---- signals -----------------------------------------------------------------------------------

// The cursor is looked at 30 times per second while a wallpaper follows it. Hearing its events would
// wake this process up to a thousand times.
static FondoMouse M_queue[64];
static size_t M_count;
static const double MOUSE_STEP = 0.033;

static void push_mouse(POINT p, uint32_t kind) {
    if (M_count < 64) M_queue[M_count++] = (FondoMouse){p.x, p.y, kind, 0};
    H.changed = true;
}

static void look_at_mouse(double now) {
    if (!H.tracks || now - H.mouse_at < MOUSE_STEP * 0.8) return;
    H.mouse_at = now;
    POINT p;
    if (!S.GetCursorPos(&p)) return;
    SHORT key = S.GetAsyncKeyState(VK_LBUTTON);
    bool down = key < 0;
    if (p.x != H.cursor.x || p.y != H.cursor.y) push_mouse(p, 0);
    H.cursor = p;
    // The lowest bit tells of a click that fits between two looks.
    if (down != H.was_down) push_mouse(p, down ? 1 : 2);
    else if (!down && key & 1) { push_mouse(p, 1); push_mouse(p, 2); }
    H.was_down = down;
}

void fondo_track_mouse(int32_t on) {
    H.tracks = on != 0;
    M_count = 0;
    if (!on) return;
    S.GetCursorPos(&H.cursor);
    H.was_down = S.GetAsyncKeyState(VK_LBUTTON) < 0;
}

size_t fondo_mouse(FondoMouse *out, size_t cap) {
    size_t n = MIN(M_count, cap);
    memcpy(out, M_queue, n * sizeof *out);
    M_count = 0;
    return n;
}

static void pump(void) {
    for (MSG m; S.PeekMessageW(&m, NULL, 0, 0, PM_REMOVE);) {
        if (m.message == WM_QUIT) atomic_store(&H.quit, true);
        S.TranslateMessage(&m);
        S.DispatchMessageW(&m);
    }
    if (H.explorer_is_new && find_desktop()) {
        H.explorer_is_new = false;
        H.displays_changed = true;
    }
}

// Waits for a frame, a signal or `timeout` seconds, which may be infinite.
void fondo_wait(double timeout, FondoState *out) {
    double end = fondo_clock() + timeout;
    present_layers();
    shader_present();
    bind_layers();
    restore_layers();
    if (H.kind == K_IMAGE) picture_let_go();
    bool input = false;
    for (;;) {
        pump();
        double now = fondo_clock();
        look_at_mouse(now);
        if (H.picture_at && now >= H.picture_at) H.picture_at = now + picture_next() / MAX(H.rate, 0.01);
        input = input_is_waiting();
        if (H.tick || H.changed || H.displays_changed || input || atomic_load(&H.quit) || now >= end) break;
        double until = end;
        if (H.tracks) until = MIN(until, H.mouse_at + MOUSE_STEP);
        if (H.picture_at) until = MIN(until, H.picture_at);
        HANDLE all[2] = {H.woken, H.timer};
        DWORD ms = isinf(until) ? INFINITE : (DWORD)MIN(ceil(MAX(until - now, 0) * 1000), 1e9);
        DWORD what = S.MsgWaitForMultipleObjectsEx(H.ticks ? 2 : 1, all, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (what == WAIT_OBJECT_0 && H.kind == K_VIDEO) { H.changed = true; refresh_video(); }
        if (what == WAIT_OBJECT_0 + 1 && H.ticks) { H.tick = true; arm(); }
        if (what == WAIT_FAILED) break;
    }
    if (H.displays_changed) sync_displays();
    if (H.kind == K_WEB && web_has_failed()) atomic_store(&H.quit, true);
    out->now = fondo_clock();
    out->displays = H.count;
    out->flags = (atomic_load(&H.quit) ? S_QUIT : 0) | (H.tick ? S_TICK : 0) | (H.changed ? S_CHANGED : 0) | (H.displays_changed ? S_DISPLAYS : 0) | (input ? S_INPUT : 0);
    H.tick = H.changed = H.displays_changed = false;
}

size_t fondo_displays(FondoDisplayInfo *out, size_t cap) {
    size_t n = MIN(H.count, cap);
    for (size_t i = 0; i < n; i++) {
        const Display *d = &H.all[i];
        // Windows tells of no window that is covered whole: Blood works it out from the list of them.
        out[i] = (FondoDisplayInfo){.id = d->ident, .flags = (H.sleeps ? D_ASLEEP : 0) | (!i ? D_PRIMARY : 0),
            .left = d->area.left, .top = d->area.top, .right = d->area.right, .bottom = d->area.bottom,
            .work_left = d->work.left, .work_top = d->work.top, .work_right = d->work.right, .work_bottom = d->work.bottom,
            // Everything is in pixels already.
            .px_width = width_of(d), .px_height = height_of(d), .scale = 1};
    }
    return n;
}

typedef struct { FondoWindowInfo *out; size_t n, cap; } Listing;

static bool is_shell(HWND w) {
    static const WCHAR *const NAMES[] = {L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"XamlExplorerHostIslandWindow", L"Windows.UI.Core.CoreWindow",
        L"SanguinaObserver", L"TopLevelWindowForOverflowXamlIsland", L"MultitaskingViewFrame", L"ForegroundStaging"};
    WCHAR name[64] = L"";
    S.GetClassNameW(w, name, 64);
    for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++) if (!wcscmp(name, NAMES[i])) return true;
    return false;
}

static BOOL CALLBACK add_window(HWND w, LPARAM l) {
    Listing *all = (Listing *)l;
    if (all->n == all->cap) return FALSE;
    if (!S.IsWindowVisible(w) || S.IsIconic(w)) return TRUE;
    LONG_PTR style = S.GetWindowLongPtrW(w, GWL_EXSTYLE);
    // Overlays: badges, magnifiers and the like, which clicks go through.
    if (style & WS_EX_TRANSPARENT || (style & WS_EX_TOOLWINDOW && style & WS_EX_NOACTIVATE)) return TRUE;
    DWORD pid = 0, cloaked = 0;
    S.GetWindowThreadProcessId(w, &pid);
    // One of another virtual desktop, or of a suspended application.
    S.DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked || pid == GetCurrentProcessId() || is_shell(w)) return TRUE;
    RECT r;
    // Without the shadow.
    if (FAILED(S.DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)) && !S.GetWindowRect(w, &r)) return TRUE;
    BYTE alpha = 255;
    DWORD flags = 0;
    bool opaque = !(style & WS_EX_LAYERED) || !S.GetLayeredWindowAttributes(w, NULL, &alpha, &flags) || !(flags & LWA_ALPHA) || alpha > 252;
    if (flags & LWA_ALPHA && alpha < 16) return TRUE;
    all->out[all->n++] = (FondoWindowInfo){(int32_t)pid, r.left, r.top, r.right, r.bottom, opaque};
    return TRUE;
}

// Windows of applications, front to back.
size_t fondo_windows(FondoWindowInfo *out, size_t cap) {
    Listing all = {out, 0, cap};
    S.EnumWindows(add_window, (LPARAM)&all);
    keep_places();
    return all.n;
}

uint32_t fondo_system(void) {
    SYSTEM_POWER_STATUS p = {0};
    GetSystemPowerStatus(&p);
    return (H.locked ? SYS_LOCKED : 0) | (p.SystemStatusFlag == 1 ? SYS_LOW_POWER : 0) | (p.ACLineStatus == 0 ? SYS_BATTERY : 0);
}

// The process in front and the name of its file, in lower case; 0 when it is this one or the desktop.
int32_t fondo_front(uint8_t *name, size_t cap) {
    HWND w = S.GetForegroundWindow();
    DWORD pid = 0, n = 1024;
    if (!w || is_shell(w)) return 0;
    S.GetWindowThreadProcessId(w, &pid);
    HANDLE p = pid && pid != GetCurrentProcessId() ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    WCHAR path[1024];
    bool ok = p && QueryFullProcessImageNameW(p, 0, path, &n);
    if (p) CloseHandle(p);
    WCHAR *file = ok ? wcsrchr(path, L'\\') : NULL;
    if (!file || !cap) return 0;
    for (WCHAR *c = ++file; *c; c++) if (*c < 128) *c = (WCHAR)tolower(*c);
    return WideCharToMultiByte(CP_UTF8, 0, file, -1, (char *)name, (int)cap, NULL, NULL) > 0 ? (int32_t)pid : 0;
}

// Seconds since the last use of the keyboard or the mouse.
double fondo_idle(void) {
    LASTINPUTINFO i = {.cbSize = sizeof i};
    return S.GetLastInputInfo(&i) ? (double)(GetTickCount() - i.dwTime) / 1000 : 0;
}

// The wallpaper goes above the icons. They are back when this process ends, however it ends.
void fondo_cover_icons(int32_t on) {
    H.covers_icons = on != 0;
    // Before Windows 11 24H2 the icons are in another window than the wallpaper.
    HWND home = H.parent;
    if (!H.below && on) S.EnumWindows(find_icons, (LPARAM)&home);
    for (uint32_t i = 0; i < H.count; i++) {
        if (!H.below && H.all[i].window) S.SetParent(H.all[i].window, home);
        if (H.all[i].window) put_window(&H.all[i]);
    }
}

// ---- actions -----------------------------------------------------------------------------------

void fondo_pause(uint32_t ident, int32_t paused) {
    Display *d = display(ident);
    if (!d || d->paused == (paused != 0)) return;
    d->paused = paused != 0;
    if (H.kind == K_WEB) web_pause(ident, d->paused);
    refresh_video();
    update_playback();
}

// Whether the first frame of a display is ready to be seen.
int32_t fondo_shown(uint32_t ident) {
    Display *d = display(ident);
    if (!d) return 0;
    bind_layers();
    if (H.kind == K_CANVAS) return d->layer && atomic_load(&d->layer->frames) > 0 && d->shown;
    if (H.kind == K_VIDEO) return d->shown != NULL;
    return d->painted;
}

// A page has drawn.
void fondo_painted(uint32_t ident) {
    Display *d = display(ident);
    if (d) d->painted = true;
}

// From the first picture on, the wallpaper leaves the processor to whoever needs it.
static void step_back(void) {
    static bool done;
    if (done) return;
    done = true;
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    PROCESS_POWER_THROTTLING_STATE eco = {PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_EXECUTION_SPEED, PROCESS_POWER_THROTTLING_EXECUTION_SPEED};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &eco, sizeof eco);
}

void fondo_reveal(uint32_t ident) {
    Display *d = display(ident);
    if (!d || d->revealed) return;
    d->revealed = true;
    put_window(d);
    step_back();
}

// Places the content at a rectangle in display pixels.
void fondo_place(uint32_t ident, int32_t x, int32_t y, uint32_t w, uint32_t h, int32_t flip_x, int32_t flip_y) {
    Display *d = display(ident);
    if (!d) return;
    d->place = (Place){x, y, w, h, flip_x != 0, flip_y != 0};
    if (H.kind == K_VIDEO) refresh_video(); else refresh(d);
}

// ---- shaders of the user -----------------------------------------------------------------------

int32_t fondo_shader(const uint8_t *text, size_t n, double fps, uint8_t *log, size_t cap) {
    int32_t status = shader_open(text, n, log, cap);
    if (status) return status;
    H.fps = fps;
    H.kind = K_SHADER;
    sync_displays();
    return 0;
}

// Lets go of what draws the shader. The displays keep its last picture.
void fondo_free_shader(void) { fondo_trim_layers(); shader_close(); }

void fondo_surface(uint32_t ident, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t cw, uint32_t ch) { shader_size(ident, w, h, x, y, cw, ch); }

void fondo_draw(uint32_t ident, const uint8_t *frame, size_t nf, const uint8_t *params, size_t np) {
    Display *d = display(ident);
    if (!d || !shader_draw(ident, frame, nf, params, np)) return;
    d->painted = true;
    if (!d->is_layered) { refresh(d); return; }
    // The window that kept the last picture stays until the new one has something to show.
    HWND old = d->window;
    d->window = NULL;
    shader_present();
    if (open_window(d, false)) refresh(d);
    S.DestroyWindow(old);
}

void fondo_stats(FondoStats *out) { shader_stats(&out->gpu_seconds, &out->gpu_frames); }
