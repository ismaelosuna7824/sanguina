// Shared by the `host_*_win.c` files. Everything runs on the main thread unless a comment says otherwise.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define RELEASE(o) do { if (o) { ((IUnknown *)(o))->lpVtbl->Release((IUnknown *)(o)); (o) = NULL; } } while (0)
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

// Kinds of event, as `Desktop.next` in `host.blood` reads them.
enum {
    GestorMessage = 1, GestorWanted, GestorMenu, GestorHotkey, GestorClosed, GestorDropped, GestorDragging,
    GestorActivated, GestorDisplays, GestorQuit, GestorPicked, GestorPageLost,
};

// `APP_ID` of `name.blood`.
#define APP_ID L"org.sanguina.wallpapers"

// Bytes that grow. Without memory they stay as they are.
typedef struct { uint8_t *bytes; size_t n, cap; } Bytes;
bool gestor_add(Bytes *b, const void *more, size_t n);
// Adds a text in UTF-8.
bool gestor_add_text(Bytes *b, const WCHAR *text);
// The same for a path, with `/` between its folders, as everything in Blood has them.
bool gestor_add_path(Bytes *b, const WCHAR *path);

// Queues an event for `gestor_event_next`, with a copy of the payload.
void gestor_post(int kind, uint64_t number, const void *payload, size_t n);
// Ends `gestor_app_wait`. Any thread.
void gestor_wake(void);
// Calls `work` on the main thread. Any thread.
void gestor_on_main(void (*work)(void *), void *data);
// Text as Windows takes it, to `free`; NULL without memory.
WCHAR *gestor_wide(const uint8_t *text, size_t n);
// The same for a path, with `\` between its folders.
WCHAR *gestor_path(const uint8_t *path, size_t n);
// Copies at most `cap` bytes and frees them; returns how many.
uint64_t gestor_hand_over(Bytes *b, uint8_t *out, size_t cap);
// The program's icon, or the one of any program.
HICON gestor_icon(int side);
// The data folder.
const WCHAR *gestor_root(void);
// The few texts that are written in C, in English, Spanish, German, French, Japanese, Portuguese, Russian and Chinese.
enum { LANGUAGES = 8 };
// The place there of a language such as `es-MX`, and of the one that the user chose.
int gestor_language_of(const WCHAR *name);
int gestor_language(void);
// The window that people see, or NULL.
HWND gestor_window(void);
// The one that runs with the data folder `root`, or NULL.
HWND gestor_other(const WCHAR *root);
// Takes the application of this program away.
void gestor_remove(const WCHAR *data, bool quietly);
// Undoes a change of places that a power cut ended, between the application in `one` and the other one in `two`.
void gestor_update_repair(const WCHAR *one, const WCHAR *two);
// Ends the window with its page.
void gestor_window_close(void);
