// What the files of the Windows bridge share.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <objbase.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wtsapi32.h>

#define RELEASE(o) do { if (o) { ((IUnknown *)(o))->lpVtbl->Release((IUnknown *)(o)); (o) = NULL; } } while (0)
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

// The process of the scripts is this same executable, in a container that refuses it a desktop: it does
// not start if the executable imports `user32.dll`, or a library that does. So these are looked up by
// name when a wallpaper opens.
#define USER32(F) \
    F(CreateWindowExW) F(DefWindowProcW) F(DestroyWindow) F(DispatchMessageW) F(EnumDisplayDevicesW) F(EnumDisplayMonitors) F(EnumWindows) F(FindWindowExW) \
    F(FindWindowW) F(GetAsyncKeyState) F(GetClassNameW) F(GetCursorPos) F(GetDC) F(GetForegroundWindow) F(GetLastInputInfo) F(GetMonitorInfoW) F(GetParent) F(GetWindow) \
    F(GetWindowLongPtrW) F(GetWindowRect) F(GetWindowThreadProcessId) F(IsIconic) F(IsWindow) F(IsWindowVisible) F(GetLayeredWindowAttributes) F(LoadCursorW) \
    F(MapWindowPoints) F(MsgWaitForMultipleObjectsEx) F(PeekMessageW) F(PostMessageW) F(RegisterClassW) F(RegisterPowerSettingNotification) \
    F(RegisterWindowMessageW) F(ReleaseDC) F(SendMessageTimeoutW) F(SetParent) F(SetLayeredWindowAttributes) F(SetProcessDpiAwarenessContext) F(SetWinEventHook) F(SetWindowLongPtrW) F(SetWindowPos) \
    F(TranslateMessage) F(UnhookWinEvent) F(UpdateLayeredWindow)
#define GDI32(F) F(CreateCompatibleDC) F(CreateDIBSection) F(DeleteDC) F(DeleteObject) F(SelectObject)
#define DWM(F) F(DwmGetCompositionTimingInfo) F(DwmGetWindowAttribute)
#define SHCORE(F) F(GetDpiForMonitor)
#define WTSAPI32(F) F(WTSRegisterSessionNotification)
#define COMBASE(F) F(CoInitializeEx) F(CoCreateInstance) F(CoTaskMemFree)

typedef enum { MONITOR_DPI = 0 } MonitorDpi;
HRESULT WINAPI GetDpiForMonitor(HMONITOR monitor, MonitorDpi kind, UINT *x, UINT *y);

#define SYSTEM_FIELD(name) __typeof__(&name) name;
typedef struct { USER32(SYSTEM_FIELD) GDI32(SYSTEM_FIELD) DWM(SYSTEM_FIELD) SHCORE(SYSTEM_FIELD) WTSAPI32(SYSTEM_FIELD) COMBASE(SYSTEM_FIELD) } System;
extern System S;

HMODULE fondo_library(const WCHAR *name);

// What a renderer draws into. Mirrors the struct of the same name in `grafica_win.h` of `grafica`.
typedef struct {
    IUnknown *content;           // a swap chain for DirectComposition, or NULL
    _Atomic uint32_t frames;     // presented so far
    bool is_held, is_due;        // this file's side presents it; it has a frame to present
} GraficaLayer;

// What Blood reads as a cause of failure.
enum { E_NO_DISPLAY = 1, E_NO_GPU, E_UNREADABLE, E_BAD_IMAGE, E_BAD_VIDEO, E_BROKEN_VIDEO, E_NO_ENTRY, E_SHADER, E_NO_PAGES };

// A rectangle in the pixels of a display where a picture goes, maybe mirrored.
typedef struct { int32_t x, y; uint32_t w, h; bool flip_x, flip_y; } Place;

void fondo_wake(void);                                    // ends the current wait; from any thread
void fondo_signal(void);                                  // the same, and the signals are read again
double fondo_clock(void);                                 // seconds
IUnknown *content_of(HANDLE surface);                     // the content that a swap chain gives to it
bool fondo_text(const uint8_t *s, size_t n, WCHAR *out, size_t cap);

// Pages (`host_web_win.c`).
void fondo_show_web(void);                                // gives every display a page
void web_page(uint32_t ident, HWND window, double scale, const RECT *place);   // opens it, or moves it
void web_close(uint32_t ident);
void web_pause(uint32_t ident, bool paused);
bool web_has_failed(void);

// Pictures (`image_win.c`).
typedef struct Picture Picture;
int32_t picture_open(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h, uint32_t *frames);
int32_t picture_show(uint32_t side, uint32_t w, uint32_t h);
void picture_colors(const float *m, size_t n);            // before `picture_show`
bool picture_paint(HWND window, uint32_t w, uint32_t h, const Place *place);   // a still one, on a layered window
void picture_let_go(void);                                // of the pixels, until something needs them
bool picture_moves(void);                                 // it is an animated one
IUnknown *picture_content(uint32_t *w, uint32_t *h);      // whose swap chain is this, once it is shown
ID3D11Device *picture_device(void);                       // what draws it
IDXGISwapChain1 *new_chain(ID3D11Device *device, uint32_t w, uint32_t h);      // for DirectComposition
double picture_next(void);                                // shows its next frame and tells how long it lasts
bool layer_paint(HWND window, uint32_t w, uint32_t h, uint8_t *px, uint32_t pw, uint32_t ph, const Place *p);    // pixels of a renderer, which get the user's colors

// Videos (`video_win.c`).
int32_t movie_open(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h);
bool movie_is_ready(void);
bool movie_has_failed(void);
void movie_play(bool on);
void movie_sound(double volume);
void movie_rate(double rate);
// What a display shows of it, and whether it moves there.
typedef struct { uint32_t w, h; Place place; bool runs; } MovieScreen;
// What to put there: a picture as large as the display, or the one of the video to be placed. None yet without `what`.
typedef struct { IUnknown *what; uint32_t w, h; bool is_placed; } MovieContent;
void movie_show(const MovieScreen *all, uint32_t n, MovieContent *contents);
ID3D11Device *movie_device(void);

// Shaders of the user (`shader_win.c`).
int32_t shader_open(const uint8_t *text, size_t n, uint8_t *log, size_t cap);
void shader_close(void);
void shader_size(uint32_t ident, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t cw, uint32_t ch);
bool shader_part(uint32_t ident, uint32_t *w, uint32_t *h, RECT *part);   // false before it is drawn
void shader_forget(uint32_t ident);
bool shader_draw(uint32_t ident, const uint8_t *frame, size_t nf, const uint8_t *params, size_t np);
IUnknown *shader_content(uint32_t ident);                // what it is shown through, or NULL
void shader_present(void);
void shader_stats(double *seconds, uint64_t *frames);
