// The application's life outside its window: events, the icon of the taskbar, hotkeys, panels and what
// the system knows.
#include "host_win.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellscalingapi.h>
#include <stdio.h>
#include <wchar.h>

enum { WM_TRAY = WM_APP + 1, WM_WORK, WM_SHOW_AGAIN };
enum { MAX_ITEMS = 64 };

typedef struct Event { struct Event *next; int kind; uint64_t number; size_t n; uint8_t payload[]; } Event;

static struct {
    Event *first, **last;
    HANDLE woken;
    HWND window;                 // never shown: it hears the system and the icon of the taskbar
    UINT taskbar_created;
    WCHAR *root, *name;
    int language;                // of the few texts that are written here
    NOTIFYICONDATAW tray;
    HICON icon, dim;
    Bytes menu;                  // the entries as they came: id, title, id, title
    bool has_tray;
} A;

// ---- bytes and texts -------------------------------------------------------------------------------

bool gestor_add(Bytes *b, const void *more, size_t n) {
    if (b->n + n > b->cap) {
        size_t cap = MAX(b->cap * 2, b->n + n + 64);
        uint8_t *grown = realloc(b->bytes, cap);
        if (!grown) return false;
        b->bytes = grown;
        b->cap = cap;
    }
    if (n) memcpy(b->bytes + b->n, more, n);
    b->n += n;
    return true;
}

bool gestor_add_text(Bytes *b, const WCHAR *text) {
    int len = (int)wcslen(text), n = len ? WideCharToMultiByte(CP_UTF8, 0, text, len, NULL, 0, NULL, NULL) : 0;
    if (n <= 0) return len == 0;
    size_t at = b->n;
    uint8_t *room = malloc((size_t)n);
    if (!room) return false;
    WideCharToMultiByte(CP_UTF8, 0, text, len, (char *)room, n, NULL, NULL);
    bool ok = gestor_add(b, room, (size_t)n);
    free(room);
    return ok && b->n > at;
}

bool gestor_add_path(Bytes *b, const WCHAR *path) {
    size_t from = b->n;
    if (!wcsncmp(path, L"\\\\?\\", 4) && path[5] == ':') path += 4;
    if (!gestor_add_text(b, path)) return false;
    for (size_t i = from; i < b->n; i++) if (b->bytes[i] == '\\') b->bytes[i] = '/';
    return true;
}

WCHAR *gestor_wide(const uint8_t *text, size_t n) {
    WCHAR *out = malloc((n + 1) * sizeof *out);
    if (!out) return NULL;
    int len = n && n < INT_MAX ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)n, out, (int)n) : 0;
    out[MAX(len, 0)] = 0;
    return out;
}

WCHAR *gestor_path(const uint8_t *path, size_t n) {
    WCHAR *out = gestor_wide(path, n);
    for (WCHAR *c = out; c && *c; c++) if (*c == '/') *c = '\\';
    return out;
}

uint64_t gestor_hand_over(Bytes *b, uint8_t *out, size_t cap) {
    size_t n = MIN(b->n, cap);
    if (n) memcpy(out, b->bytes, n);
    free(b->bytes);
    *b = (Bytes){0};
    return n;
}

const WCHAR *gestor_root(void) { return A.root ? A.root : L""; }

// ---- events ----------------------------------------------------------------------------------------

void gestor_post(int kind, uint64_t number, const void *payload, size_t n) {
    Event *e = malloc(sizeof *e + n);
    if (!e) return;
    *e = (Event){.kind = kind, .number = number, .n = n};
    if (n) memcpy(e->payload, payload, n);
    if (!A.last) A.last = &A.first;
    *A.last = e;
    A.last = &e->next;
}

void gestor_wake(void) { if (A.woken) SetEvent(A.woken); }

void gestor_on_main(void (*work)(void *), void *data) { PostMessageW(A.window, WM_WORK, (WPARAM)work, (LPARAM)data); }

void gestor_app_wait(double seconds) {
    ULONGLONG end = GetTickCount64() + (ULONGLONG)(MIN(MAX(seconds, 0), 86400) * 1000);
    for (bool woken = false;;) {
        // Everything that the system sent, so that drawing never waits for us.
        for (MSG m; PeekMessageW(&m, NULL, 0, 0, PM_REMOVE);) {
            if (m.message == WM_QUIT) { gestor_post(GestorQuit, 0, NULL, 0); break; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        ULONGLONG now = GetTickCount64();
        if (woken || A.first || now >= end) return;
        DWORD got = MsgWaitForMultipleObjectsEx(A.woken ? 1 : 0, &A.woken, (DWORD)(end - now), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        woken = got == WAIT_OBJECT_0 && A.woken;
        if (got == WAIT_FAILED) return;
    }
}

int64_t gestor_event_next(int32_t *kind, uint64_t *number) {
    if (!A.first) return -1;
    *kind = A.first->kind;
    *number = A.first->number;
    return (int64_t)A.first->n;
}

// Removes the event that `gestor_event_next` described.
void gestor_event_take(uint8_t *out, size_t len) {
    Event *e = A.first;
    if (!e) return;
    if (len) memcpy(out, e->payload, MIN(len, e->n));
    A.first = e->next;
    if (!A.first) A.last = &A.first;
    free(e);
}

// ---- the icon of the taskbar -------------------------------------------------------------------------

HICON gestor_icon(int side) {
    HICON icon = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, side, side, 0);
    return icon ? icon : LoadImageW(NULL, IDI_APPLICATION, IMAGE_ICON, side, side, 0);
}

// The icon at two fifths, for when the wallpapers are paused.
static HICON dimmed(HICON icon, int side) {
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof info.bmiHeader, .biWidth = side, .biHeight = -side, .biPlanes = 1, .biBitCount = 32}};
    uint32_t *pixels = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP color = CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&pixels, NULL, 0), mask = CreateBitmap(side, side, 1, 1, NULL);
    HICON out = NULL;
    if (color && mask) {
        HGDIOBJ before = SelectObject(dc, color);
        DrawIconEx(dc, 0, 0, icon, side, side, 0, NULL, DI_NORMAL);
        GdiFlush();
        SelectObject(dc, before);
        for (int i = 0; i < side * side; i++) pixels[i] = (pixels[i] & 0xFFFFFF) | (uint32_t)((pixels[i] >> 24) * 2 / 5) << 24;
        out = CreateIconIndirect(&(ICONINFO){.fIcon = TRUE, .hbmMask = mask, .hbmColor = color});
    }
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    DeleteDC(dc);
    return out;
}

static void add_tray(void) {
    A.tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    // Explorer may be starting: `TaskbarCreated` comes when it is ready.
    A.has_tray = Shell_NotifyIconW(NIM_ADD, &A.tray);
    if (A.has_tray) Shell_NotifyIconW(NIM_SETVERSION, &A.tray);
    // Or it is there and has no time yet, as when the session starts: then nobody says when.
    if (A.has_tray) KillTimer(A.window, 1);
    else SetTimer(A.window, 1, 3000, NULL);
}

static void remove_tray(void) {
    if (A.has_tray) Shell_NotifyIconW(NIM_DELETE, &A.tray);
    A.has_tray = false;
}

static void show_menu(int x, int y) {
    HMENU menu = CreatePopupMenu();
    const char *ids[MAX_ITEMS];
    int n = 0;
    const char *at = (const char *)A.menu.bytes, *end = at + A.menu.n;
    while (menu && at && at < end && n < MAX_ITEMS) {
        const char *id = at, *title = id + strlen(id) + 1;
        if (title >= end) break;
        at = title + strlen(title) + 1;
        WCHAR *text = gestor_wide((const uint8_t *)title, strlen(title));
        ids[n++] = id;
        if (*id) AppendMenuW(menu, MF_STRING, (UINT_PTR)n, text ? text : L"");
        else AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        free(text);
    }
    if (!menu) return;
    // Otherwise a click somewhere else does not close it.
    SetForegroundWindow(A.window);
    int chosen = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, x, y, A.window, NULL);
    PostMessageW(A.window, WM_NULL, 0, 0);
    if (chosen > 0 && chosen <= n) gestor_post(GestorMenu, 0, ids[chosen - 1], strlen(ids[chosen - 1]));
    DestroyMenu(menu);
}

static LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_TRAY:
        if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT) gestor_post(GestorActivated, 0, NULL, 0);
        if (LOWORD(l) == WM_CONTEXTMENU) show_menu((short)LOWORD(w), (short)HIWORD(w));
        return 0;
    case WM_WORK: ((void (*)(void *))w)((void *)l); return 0;
    case WM_SHOW_AGAIN: gestor_post(GestorActivated, 0, NULL, 0); return 0;
    case WM_HOTKEY: gestor_post(GestorHotkey, (uint64_t)w, NULL, 0); return 0;
    case WM_DISPLAYCHANGE: gestor_post(GestorDisplays, 0, NULL, 0); return 0;
    case WM_TIMER: if (!A.has_tray) add_tray(); return 0;
    case WM_CLOSE: gestor_post(GestorQuit, 0, NULL, 0); return 0;
    case WM_ENDSESSION: if (w) gestor_post(GestorQuit, 0, NULL, 0); return 0;
    default:
        if (message == A.taskbar_created && message) { add_tray(); return 0; }
        return DefWindowProcW(window, message, w, l);
    }
}

// ---- what the registry says ----------------------------------------------------------------------------

// Reads a text; empty when there is none.
static void registry_text(HKEY root, const WCHAR *key, const WCHAR *name, WCHAR *out, DWORD chars) {
    DWORD size = chars * sizeof *out;
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, NULL, out, &size)) *out = 0;
}

// Adds the folders of the Steam client to `STEAM_PATH`, which can name several here.
static void find_steam(void) {
    static const struct { HKEY root; const WCHAR *key, *name; } PLACES[] = {
        {HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"},
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath"},
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath"},
    };
    WCHAR all[8192] = L"", one[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"STEAM_PATH", all, 4096);
    if (n >= 4096) return;
    for (int i = 0; i < 3; i++) {
        registry_text(PLACES[i].root, PLACES[i].key, PLACES[i].name, one, MAX_PATH);
        if (!*one) continue;
        if (*all) wcscat(all, L";");
        wcscat(all, one);
    }
    if (*all) SetEnvironmentVariableW(L"STEAM_PATH", all);
}

// Tells the rest of the program, in the variable that `ventanas_gestor/session.blood` reads, whether the
// session starts it. After the folder of the application moved, the value starts the program that runs now.
static void find_start(void) {
    static const WCHAR RUN[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", APPROVED[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
    WCHAR command[2048], program[1024], self[1024];
    BYTE state[16] = {0};
    DWORD size = sizeof state, n = GetModuleFileNameW(NULL, self, ARRAYSIZE(self));
    registry_text(HKEY_CURRENT_USER, RUN, A.name, command, ARRAYSIZE(command));
    if (*command == '"' && n && n < ARRAYSIZE(self)) {
        wcsncpy(program, command + 1, ARRAYSIZE(program) - 1);
        program[ARRAYSIZE(program) - 1] = 0;
        program[wcscspn(program, L"\"")] = 0;
        // A program that is there, or a run on a data folder of its own, leaves it alone.
        WCHAR usual[MAX_PATH] = L"";
        ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\Sanguina", usual, MAX_PATH);
        if (GetFileAttributesW(program) == INVALID_FILE_ATTRIBUTES && !_wcsicmp(usual, gestor_root())) {
            swprintf(command, ARRAYSIZE(command), L"\"%ls\" --minimizado", self);
            RegSetKeyValueW(HKEY_CURRENT_USER, RUN, A.name, REG_SZ, command, (DWORD)((wcslen(command) + 1) * sizeof *command));
        }
    }
    // The Task Manager turns it off without touching the value: the first byte is odd then.
    bool is_off = !RegGetValueW(HKEY_CURRENT_USER, APPROVED, A.name, RRF_RT_REG_BINARY, NULL, state, &size) && state[0] & 1;
    SetEnvironmentVariableW(L"SANGUINA_STARTS_WITH_SESSION", *command && !is_off ? L"1" : L"0");
}

// The list of programs in the settings of Windows says the version that was installed, also after an update of
// our own. `id` is the one of the installer.
static void tell_version(const WCHAR *id) {
    WCHAR key[256], folder[MAX_PATH], self[1024], known[64], version[64];
    DWORD n = GetModuleFileNameW(NULL, self, ARRAYSIZE(self)), size;
    if (!n || n == ARRAYSIZE(self)) return;
    swprintf(key, ARRAYSIZE(key), L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\%ls", id);
    registry_text(HKEY_CURRENT_USER, key, L"InstallLocation", folder, MAX_PATH);
    if (!*folder || _wcsnicmp(self, folder, wcslen(folder))) return;
    void *info = (size = GetFileVersionInfoSizeW(self, NULL)) ? malloc(size) : NULL;
    VS_FIXEDFILEINFO *v = NULL;
    UINT length = 0;
    if (info && GetFileVersionInfoW(self, 0, size, info) && VerQueryValueW(info, L"\\", (void **)&v, &length) && length >= sizeof *v) {
        swprintf(version, ARRAYSIZE(version), L"%u.%u.%u", HIWORD(v->dwProductVersionMS), LOWORD(v->dwProductVersionMS), HIWORD(v->dwProductVersionLS));
        registry_text(HKEY_CURRENT_USER, key, L"DisplayVersion", known, ARRAYSIZE(known));
        if (wcscmp(known, version)) RegSetKeyValueW(HKEY_CURRENT_USER, key, L"DisplayVersion", REG_SZ, version, (DWORD)((wcslen(version) + 1) * sizeof *version));
    }
    free(info);
}

// ---- start -------------------------------------------------------------------------------------------

#define CLASS_NAME L"SanguinaManager"

// Names the program that runs with a data folder.
static void name_of(const WCHAR *root, WCHAR out[32]) {
    uint64_t hash = 0xcbf29ce484222325u;
    for (const WCHAR *c = root; *c; c++) hash = (hash ^ towlower(*c)) * 0x100000001b3u;
    swprintf(out, 32, L"%016llx", hash);
}

// What Windows calls in a program with a console, and Blood's signals hear. A helper has no console, so it is
// called here. A program that hears no signals, such as the tests, does not have it.
extern int32_t blood_win_console_ctrl_handler(uint32_t event);
int32_t gestor_no_signals(uint32_t event) { (void)event; return 0; }
#pragma comment(linker, "/alternatename:blood_win_console_ctrl_handler=gestor_no_signals")

// The end of its input asks a helper to stop. The task in it is read elsewhere, so this only looks whether
// somebody still holds the other end.
static DWORD WINAPI watch_input(void *input) {
    while (PeekNamedPipe(input, NULL, 0, NULL, NULL, NULL)) Sleep(100);
    if (GetLastError() == ERROR_BROKEN_PIPE) blood_win_console_ctrl_handler(CTRL_C_EVENT);
    return 0;
}

static void become_helper(void) {
    static const WCHAR *const PYTHON[] = {L"PYTHONPATH", L"PYTHONHOME", L"PYTHONSTARTUP"};
    WCHAR folder[MAX_PATH + 1];
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE thread = GetFileType(input) == FILE_TYPE_PIPE ? CreateThread(NULL, 65536, watch_input, input, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
    if (thread) CloseHandle(thread);
    // The tools that it runs start where nobody misses a file, and Python runs no code that these name.
    if (GetTempPathW(ARRAYSIZE(folder), folder)) SetCurrentDirectoryW(folder);
    for (int i = 0; i < 3; i++) SetEnvironmentVariableW(PYTHON[i], NULL);
}

HWND gestor_other(const WCHAR *root) {
    WCHAR title[32];
    name_of(root, title);
    return FindWindowW(CLASS_NAME, title);
}

// Tells the program that runs with the data folder `root` to show its window. With `--salir` for `id` it
// quits instead, and this waits for it. With `--desinstalar` the application goes away. With `--tarea` nobody is told: this one is a helper.
void gestor_app_poke(const uint8_t *id, size_t idLen, const uint8_t *root, size_t len) {
    if (idLen == 7 && !memcmp(id, "--tarea", 7)) { become_helper(); return; }
    bool quits = idLen == 7 && !memcmp(id, "--salir", 7);
    WCHAR *path = gestor_path(root, len);
    if (!path) return;
    if (idLen > 12 && !memcmp(id, "--desinstalar", 13)) {
        gestor_remove(path, idLen > 13);
        free(path);
        return;
    }
    // The other one may be starting.
    for (int i = 0; i < (quits ? 1 : 40); i++, Sleep(50)) {
        HWND window = gestor_other(path);
        if (!window) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        AllowSetForegroundWindow(pid);
        HANDLE process = quits ? OpenProcess(SYNCHRONIZE, FALSE, pid) : NULL;
        PostMessageW(window, quits ? WM_CLOSE : WM_SHOW_AGAIN, 0, 0);
        if (process) {
            WaitForSingleObject(process, 10000);
            CloseHandle(process);
        }
        break;
    }
    free(path);
}

void gestor_app_start(const uint8_t *name, size_t nameLen, const uint8_t *id, size_t idLen, const uint8_t *root, size_t rootLen) {
    WCHAR title[32], *wide_id = gestor_wide(id, idLen);
    HINSTANCE me = GetModuleHandleW(NULL);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    // The taskbar keeps its window apart from others, and under this name.
    if (wide_id) {
        SetCurrentProcessExplicitAppUserModelID(wide_id);
        tell_version(wide_id);
        free(wide_id);
    }
    A.woken = CreateEventW(NULL, FALSE, FALSE, NULL);
    A.root = gestor_path(root, rootLen);
    A.name = gestor_wide(name, nameLen);
    find_steam();
    find_start();
    name_of(gestor_root(), title);
    RegisterClassW(&(WNDCLASSW){.lpfnWndProc = on_message, .hInstance = me, .lpszClassName = CLASS_NAME});
    // A window of the desktop, not one only for messages: those hear nothing of displays, Explorer or the end of the session.
    A.window = CreateWindowExW(WS_EX_TOOLWINDOW, CLASS_NAME, title, WS_POPUP, 0, 0, 0, 0, NULL, NULL, me, NULL);
    A.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    int side = GetSystemMetrics(SM_CXSMICON);
    A.icon = gestor_icon(side);
    A.tray = (NOTIFYICONDATAW){.cbSize = sizeof A.tray, .hWnd = A.window, .uID = 1, .uCallbackMessage = WM_TRAY, .hIcon = A.icon, .uVersion = NOTIFYICON_VERSION_4};
    wcsncpy(A.tray.szTip, A.name ? A.name : L"", ARRAYSIZE(A.tray.szTip) - 1);
    add_tray();
    // An icon of a program that is gone stays until the pointer passes over it.
    atexit(remove_tray);
}

// ---- menus -----------------------------------------------------------------------------------------

void gestor_menu_set(const uint8_t *items, size_t len, const uint8_t *tip, size_t tipLen, int32_t paused) {
    A.menu.n = 0;
    gestor_add(&A.menu, items, len);
    WCHAR *text = gestor_wide(tip, tipLen);
    wcsncpy(A.tray.szTip, text ? text : L"", ARRAYSIZE(A.tray.szTip) - 1);
    free(text);
    if (paused && !A.dim) A.dim = dimmed(A.icon, GetSystemMetrics(SM_CXSMICON));
    A.tray.hIcon = paused && A.dim ? A.dim : A.icon;
    if (A.has_tray) Shell_NotifyIconW(NIM_MODIFY, &A.tray);
}

// Programs of Windows have no menu for the whole application: the page answers the usual keys.
void gestor_main_menu_set(const uint8_t *titles, size_t len) { (void)titles; (void)len; }

// Control and Alt with P, M and N, in the order of `HOTKEYS`. One bit for each that another program has; the
// others work.
int32_t gestor_hotkeys_set(int32_t on) {
    int32_t taken = 0;
    for (int i = 0; i < 3; i++) UnregisterHotKey(A.window, i);
    for (int i = 0; on && i < 3; i++) if (!RegisterHotKey(A.window, i, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, (UINT) "PMN"[i])) taken |= 1 << i;
    return taken;
}

// ---- panels ----------------------------------------------------------------------------------------

typedef struct { uint64_t tag; bool folder; HWND owner; WCHAR *title, *button, *filter, *chosen; } Pick;

static void picked(void *data) {
    Pick *p = data;
    Bytes path = {0};
    if (p->chosen && gestor_add_path(&path, p->chosen)) gestor_add(&path, "", 1);
    gestor_post(GestorPicked, p->tag, path.bytes, path.n);
    free(path.bytes);
    if (p->chosen) CoTaskMemFree(p->chosen);
    free(p->title);
    free(p->button);
    free(p->filter);
    free(p);
}

// On a thread of its own: the wallpapers and the page go on meanwhile.
static DWORD WINAPI pick(void *data) {
    Pick *p = data;
    IFileOpenDialog *dialog = NULL;
    IShellItem *item = NULL;
    FILEOPENDIALOGOPTIONS options = 0;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dialog))) {
        IFileOpenDialog_GetOptions(dialog, &options);
        IFileOpenDialog_SetOptions(dialog, options | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_DONTADDTORECENT | (p->folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
        if (p->title && *p->title) IFileOpenDialog_SetTitle(dialog, p->title);
        if (p->button && *p->button) IFileOpenDialog_SetOkButtonLabel(dialog, p->button);
        if (p->filter && !p->folder) IFileOpenDialog_SetFileTypes(dialog, 1, (&(COMDLG_FILTERSPEC){p->filter, p->filter}));
        if (SUCCEEDED(IFileOpenDialog_Show(dialog, p->owner)) && SUCCEEDED(IFileOpenDialog_GetResult(dialog, &item))) IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &p->chosen);
    }
    RELEASE(item);
    RELEASE(dialog);
    CoUninitialize();
    gestor_on_main(picked, p);
    return 0;
}

// "*.mp4;*.webm" of extensions that each end in a zero byte, or NULL.
static WCHAR *pattern(const uint8_t *extensions, size_t len) {
    Bytes all = {0};
    for (size_t i = 0; i < len; i += strlen((const char *)extensions + i) + 1) {
        const char *e = (const char *)extensions + i;
        if (!*e) continue;
        gestor_add(&all, all.n ? ";*." : "*.", all.n ? 3 : 2);
        gestor_add(&all, e, strlen(e));
    }
    WCHAR *out = all.n ? gestor_wide(all.bytes, all.n) : NULL;
    free(all.bytes);
    return out;
}

void gestor_pick(uint64_t tag, int32_t folder, const uint8_t *title, size_t titleLen, const uint8_t *button, size_t buttonLen, const uint8_t *extensions, size_t extLen) {
    Pick *p = malloc(sizeof *p);
    if (!p) { gestor_post(GestorPicked, tag, NULL, 0); return; }
    *p = (Pick){tag, folder != 0, gestor_window(), gestor_wide(title, titleLen), gestor_wide(button, buttonLen), pattern(extensions, extLen), NULL};
    HANDLE thread = CreateThread(NULL, 0, pick, p, 0, NULL);
    if (thread) CloseHandle(thread);
    else picked(p);
}

// ---- the system --------------------------------------------------------------------------------------

// The number that names a display to `fondo` too, whose `host_win.c` makes the same one: it stays when
// others come and go.
static uint32_t display_id(const WCHAR *device) {
    DISPLAY_DEVICEW d = {.cb = sizeof d};
    const WCHAR *name = EnumDisplayDevicesW(device, 0, &d, EDD_GET_DEVICE_INTERFACE_NAME) && d.DeviceID[0] ? d.DeviceID : device;
    uint32_t hash = 2166136261u;
    for (const WCHAR *c = name; *c; c++) hash = (hash ^ *c) * 16777619u;
    hash = (hash ^ hash >> 24) & 0xFFFFFF;
    return hash ? hash : 1;
}

static BOOL CALLBACK add_display(HMONITOR monitor, HDC dc, RECT *rect, LPARAM data) {
    (void)dc;
    (void)rect;
    MONITORINFOEXW m = {.cbSize = sizeof m};
    UINT x = 96, y = 96;
    if (!GetMonitorInfoW(monitor, (MONITORINFO *)&m)) return TRUE;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y);
    RECT r = m.rcMonitor;
    int w = r.right - r.left, h = r.bottom - r.top;
    char line[160];
    int n = snprintf(line, sizeof line, "%u %d %d %d %d %d %d %d\n", display_id(m.szDevice), MulDiv(r.left, 96, (int)x), MulDiv(r.top, 96, (int)x), MulDiv(w, 96, (int)x), MulDiv(h, 96, (int)x), w, h,
        m.dwFlags & MONITORINFOF_PRIMARY ? 1 : 0);
    gestor_add((Bytes *)data, line, (size_t)n);
    return TRUE;
}

// One display per line: id, x, y, width, height, pixel width, pixel height, main.
uint64_t gestor_displays(uint8_t *out, size_t cap) {
    Bytes text = {0};
    EnumDisplayMonitors(NULL, NULL, add_display, (LPARAM)&text);
    return gestor_hand_over(&text, out, cap);
}

uint64_t gestor_machine(uint8_t *out, size_t cap) {
    Bytes text = {0};
    WCHAR last[128] = L"";
    DISPLAY_DEVICEW d = {.cb = sizeof d};
    // One for each output of a card, one after another.
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &d, 0); i++) {
        if (!(d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) || !wcscmp(d.DeviceString, last)) continue;
        if (*last) gestor_add(&text, " + ", 3);
        gestor_add_text(&text, d.DeviceString);
        wcscpy(last, d.DeviceString);
    }
    return gestor_hand_over(&text, out, cap);
}

// The user's languages, one per line, the preferred one first.
uint64_t gestor_system_languages(uint8_t *out, size_t cap) {
    WCHAR names[512];
    ULONG n = 0, size = ARRAYSIZE(names);
    Bytes text = {0};
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &n, names, &size)) return 0;
    for (const WCHAR *name = names; *name; name += wcslen(name) + 1) {
        if (name != names) gestor_add(&text, "\n", 1);
        gestor_add_text(&text, name);
    }
    return gestor_hand_over(&text, out, cap);
}

int gestor_language_of(const WCHAR *name) {
    static const WCHAR *const CODES[LANGUAGES] = {L"en", L"es", L"de", L"fr", L"ja", L"pt", L"ru", L"zh"};
    // Traditional characters are not the ones that we write.
    if (!_wcsnicmp(name, L"zh-Hant", 7) || !_wcsicmp(name, L"zh-TW") || !_wcsicmp(name, L"zh-HK") || !_wcsicmp(name, L"zh-MO")) return 0;
    for (int i = 0; i < LANGUAGES; i++) if (!_wcsnicmp(name, CODES[i], 2)) return i;
    return 0;
}

int gestor_language(void) { return A.language; }

// For this process only.
void gestor_set_language(const uint8_t *code, size_t len) {
    WCHAR *text = gestor_wide(code, len), list[64] = L"";
    if (text) wcsncpy(list, text, 62);
    A.language = gestor_language_of(list);
    free(text);
    SetProcessPreferredUILanguages(MUI_LANGUAGE_NAME, list, NULL);
}

// What the program says that it is, or its file name.
static void add_name(Bytes *out, const WCHAR *path, const WCHAR *file) {
    DWORD size = GetFileVersionInfoSizeW(path, NULL);
    void *info = size ? malloc(size) : NULL;
    struct { WORD language, page; } *first = NULL;
    WCHAR *name = NULL, key[64];
    UINT n = 0;
    if (info && GetFileVersionInfoW(path, 0, size, info) && VerQueryValueW(info, L"\\VarFileInfo\\Translation", (void **)&first, &n) && n >= sizeof *first) {
        swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\FileDescription", first->language, first->page);
        if (!VerQueryValueW(info, key, (void **)&name, &n) || !n || !*name) name = NULL;
    }
    for (WCHAR *c = name; c && *c; c++) if (*c < 32) *c = ' ';
    gestor_add_text(out, name ? name : file);
    free(info);
}

typedef struct { Bytes text; DWORD seen[256]; int n; } Apps;

static BOOL CALLBACK add_app(HWND window, LPARAM data) {
    Apps *a = (Apps *)data;
    DWORD pid = 0, cloaked = 0;
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) || !GetWindowTextLengthW(window) || GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) return TRUE;
    GetWindowThreadProcessId(window, &pid);
    for (int i = 0; i < a->n; i++) if (a->seen[i] == pid) return TRUE;
    if (pid == GetCurrentProcessId() || a->n == ARRAYSIZE(a->seen)) return TRUE;
    a->seen[a->n++] = pid;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    WCHAR path[1024], id[256];
    DWORD n = ARRAYSIZE(path);
    if (process && QueryFullProcessImageNameW(process, 0, path, &n)) {
        const WCHAR *file = wcsrchr(path, '\\') ? wcsrchr(path, '\\') + 1 : path;
        wcsncpy(id, file, 255);
        id[255] = 0;
        CharLowerW(id);
        gestor_add_text(&a->text, id);
        gestor_add(&a->text, "\t", 1);
        add_name(&a->text, path, file);
        gestor_add(&a->text, "\n", 1);
    }
    if (process) CloseHandle(process);
    return TRUE;
}

// Programs with a window but this one, one per line: file name, tab, name.
uint64_t gestor_running_apps(uint8_t *out, size_t cap) {
    Apps a = {0};
    EnumWindows(add_app, (LPARAM)&a);
    return gestor_hand_over(&a.text, out, cap);
}

// Only addresses that a browser, Steam or the settings open: Windows would also start a program that is named here.
int32_t gestor_open_url(const uint8_t *url, size_t len) {
    static const char *const KNOWN[] = {"https://", "http://", "steam://", "ms-settings:"};
    bool known = false;
    for (int i = 0; i < 4; i++) known |= len > strlen(KNOWN[i]) && !_strnicmp((const char *)url, KNOWN[i], strlen(KNOWN[i]));
    WCHAR *text = known ? gestor_wide(url, len) : NULL;
    bool ok = text && (INT_PTR)ShellExecuteW(NULL, L"open", text, NULL, NULL, SW_SHOWNORMAL) > 32;
    free(text);
    return ok;
}

// Shows the folder in the Explorer.
int32_t gestor_open_folder(const uint8_t *path, size_t len) {
    WCHAR *text = gestor_path(path, len);
    DWORD kind = text ? GetFileAttributesW(text) : INVALID_FILE_ATTRIBUTES;
    PIDLIST_ABSOLUTE item = NULL;
    bool ok = kind != INVALID_FILE_ATTRIBUTES && kind & FILE_ATTRIBUTE_DIRECTORY && SUCCEEDED(SHParseDisplayName(text, NULL, &item, 0, NULL)) &&
              SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, NULL, 0));
    if (item) CoTaskMemFree((void *)item);
    free(text);
    return ok;
}

uint64_t gestor_executable(uint8_t *out, size_t cap) {
    WCHAR path[4096];
    DWORD n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    Bytes text = {0};
    if (n && n < 2048) {
        // The place of an update, as `ventanas_gestor.place` and `Place.staged` have it.
        WCHAR app[2048], other[4096];
        wcscpy(app, path);
        *wcsrchr(app, '\\') = 0;
        WCHAR *parent = wcsrchr(app, '\\');
        if (parent) {
            swprintf(other, ARRAYSIZE(other), L"%.*ls\\." APP_ID L".update\\new\\Sanguina", (int)(parent - app), app);
            gestor_update_repair(app, other);
        }
    }
    if (!n || n == ARRAYSIZE(path) || !gestor_add_path(&text, path) || text.n > cap) { free(text.bytes); return 0; }
    return gestor_hand_over(&text, out, cap);
}
