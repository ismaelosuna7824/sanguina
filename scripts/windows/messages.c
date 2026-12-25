// Starts a wallpaper and sends it what Windows would: displays that change, come and go, a session that
// locks, displays that sleep, windows that Explorer took with it. After each it tells the windows that are
// visible, the memory and the work, so that a loss or a growth is seen.
//
// clang -O2 messages.c -o messages.exe -luser32 && messages.exe fondo.exe "arguments"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wtsapi32.h>

static DWORD pid;
static HWND observer, walls[64];
static int count;

static BOOL CALLBACK visit(HWND w, LPARAM deep) {
    WCHAR name[64] = L"";
    DWORD owner;
    GetWindowThreadProcessId(w, &owner);
    GetClassNameW(w, name, 64);
    if (owner == pid && !wcscmp(name, L"SanguinaObserver")) observer = w;
    if (owner == pid && !wcscmp(name, L"SanguinaWallpaper") && count < 64) walls[count++] = w;
    if (deep && owner != pid) EnumChildWindows(w, visit, 0);
    return TRUE;
}

static void find(void) {
    count = 0;
    EnumWindows(visit, 1);
    for (HWND w = NULL; !observer && (w = FindWindowExW(HWND_MESSAGE, w, NULL, NULL));) visit(w, 0);
}

static void tell(HANDLE p, const char *what) {
    PROCESS_MEMORY_COUNTERS_EX m = {.cb = sizeof m};
    ULONG64 a = 0, b = 0;
    QueryProcessCycleTime(p, &a);
    Sleep(1500);
    QueryProcessCycleTime(p, &b);
    find();
    int shown = 0;
    long long area = 0;
    for (int i = 0; i < count; i++) if (IsWindowVisible(walls[i])) { RECT r; GetWindowRect(walls[i], &r); shown++; area += (long long)(r.right - r.left) * (r.bottom - r.top); }
    GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m);
    DWORD code = 0, handles = 0;
    GetExitCodeProcess(p, &code);
    GetProcessHandleCount(p, &handles);
    printf("%-34s %s windows %d of %d, %.1f Mpx, commit %.1f MB, %4lu handles, %3lu+%lu objects, %.1f Mcycles/s\n", what, code == STILL_ACTIVE ? "runs" : "ENDED", shown, count, area / 1e6,
        m.PrivateUsage / 1048576.0, handles, GetGuiResources(p, GR_USEROBJECTS), GetGuiResources(p, GR_GDIOBJECTS), (b - a) / 1.5e6);
    fflush(stdout);
}

// Windows copies the setting to the process that gets it.
static void display_power(BYTE state) {
    struct { GUID id; DWORD n; BYTE data[4]; } s = {{0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}}, 4, {state}};
    SendMessageW(observer, WM_POWERBROADCAST, PBT_POWERSETTINGCHANGE, (LPARAM)&s);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    char line[4096];
    int times = argc > 3 ? atoi(argv[3]) : 20;
    snprintf(line, sizeof line, "\"%s\" %s", argv[1], argv[2]);
    STARTUPINFOA start = {.cb = sizeof start};
    PROCESS_INFORMATION p;
    SetEnvironmentVariableA("FONDO_DIVIDIR", "1");
    if (!CreateProcessA(NULL, line, NULL, NULL, TRUE, 0, NULL, NULL, &start, &p)) { printf("cannot start\n"); return 1; }
    pid = p.dwProcessId;
    Sleep(6000);
    find();
    if (!observer) { printf("no observer\n"); TerminateProcess(p.hProcess, 1); return 1; }
    UINT taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    tell(p.hProcess, "started");
    PostMessageW(observer, WM_USER + 1, 0, 0);
    Sleep(1500);
    tell(p.hProcess, "a display more");
    PostMessageW(observer, WM_USER + 2, 0, 0);
    Sleep(1500);
    tell(p.hProcess, "a display less");
    for (int i = 0; i < times; i++) { PostMessageW(observer, WM_USER + 1 + i % 2, 0, 0); Sleep(150); }
    Sleep(1500);
    tell(p.hProcess, "displays that come and go");
    for (int i = 0; i < times; i++) { PostMessageW(observer, WM_DISPLAYCHANGE, 32, 0); Sleep(50); }
    Sleep(1000);
    tell(p.hProcess, "displays that change");
    PostMessageW(observer, WM_WTSSESSION_CHANGE, WTS_SESSION_LOCK, 0);
    Sleep(1000);
    tell(p.hProcess, "session locked");
    PostMessageW(observer, WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0);
    Sleep(1000);
    tell(p.hProcess, "session unlocked");
    display_power(0);
    Sleep(1000);
    tell(p.hProcess, "displays asleep");
    display_power(1);
    Sleep(1000);
    tell(p.hProcess, "displays awake");
    find();
    for (int i = 0; i < count; i++) SendMessageW(walls[i], WM_CLOSE, 0, 0);
    Sleep(500);
    tell(p.hProcess, "windows taken away");
    PostMessageW(observer, taskbar, 0, 0);
    Sleep(4000);
    tell(p.hProcess, "Explorer is back");
    for (int i = 0; i < 3; i++) { PostMessageW(observer, taskbar, 0, 0); Sleep(1500); }
    tell(p.hProcess, "Explorer is back, three times");
    PostMessageW(observer, WM_CLOSE, 0, 0);
    DWORD code = 0;
    bool ended = WaitForSingleObject(p.hProcess, 5000) == WAIT_OBJECT_0;
    GetExitCodeProcess(p.hProcess, &code);
    printf("closed: %s, code %lu\n", ended ? "ended" : "STILL THERE", code);
    if (!ended) TerminateProcess(p.hProcess, 1);
    return 0;
}
