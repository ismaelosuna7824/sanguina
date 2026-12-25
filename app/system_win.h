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
    F(RegisterWindowMessageW) F(ReleaseDC) F(SendMessageTimeoutW) F(SetParent) F(SetProcessDpiAwarenessContext) F(SetWinEventHook) F(SetWindowLongPtrW) F(SetWindowPos) \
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
} GraficaLayer;

// What Blood reads as a cause of failure.
enum { E_NO_DISPLAY = 1, E_NO_GPU, E_UNREADABLE, E_BAD_IMAGE, E_BAD_VIDEO, E_BROKEN_VIDEO, E_NO_ENTRY, E_SHADER, E_NO_PAGES };

// A rectangle in the pixels of a display where a picture goes, maybe mirrored.
typedef struct { int32_t x, y; uint32_t w, h; bool flip_x, flip_y; } Place;

void fondo_wake(void);                                    // ends the current wait; from any thread
void fondo_signal(void);                                  // the same, and the signals are read again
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
bool layer_paint(HWND window, const uint8_t *bgra, uint32_t w, uint32_t h);    // straight pixels as large as the window

// Videos (`video_win.c`).
int32_t movie_open(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h);
bool movie_is_ready(void);
bool movie_has_failed(void);
void movie_play(bool on);
void movie_sound(double volume);
void movie_rate(double rate);
ID3D11Device *movie_device(void);
HANDLE movie_surface(uint32_t w, uint32_t h);             // what it is shown through, once it is ready
