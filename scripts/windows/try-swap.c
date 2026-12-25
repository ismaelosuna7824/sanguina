// Ends the change of places of an update at every one of its steps, starts the application again, and looks whether it
// is one version or the other, whole. Usage: try-swap.exe <empty folder>
// `clang -std=c23 try-swap.c -o try-swap.exe -lbcrypt -luser32`
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
static int stop_at, step;
static void next_step(void) { if (stop_at && ++step == stop_at) TerminateProcess(GetCurrentProcess(), 99); }
// Before each call that changes the disk.
#define CreateFileW(...) (next_step(), CreateFileW(__VA_ARGS__))
#define MoveFileExW(...) (next_step(), MoveFileExW(__VA_ARGS__))
#define CreateHardLinkW(...) (next_step(), CreateHardLinkW(__VA_ARGS__))
#define SetFileInformationByHandle(...) (next_step(), SetFileInformationByHandle(__VA_ARGS__))
#define CreateDirectoryW(...) (next_step(), CreateDirectoryW(__VA_ARGS__))
#define RemoveDirectoryW(...) (next_step(), RemoveDirectoryW(__VA_ARGS__))
#define DeleteFileW(...) (next_step(), DeleteFileW(__VA_ARGS__))
#define WriteFile(...) (next_step(), WriteFile(__VA_ARGS__))
#include "../../gestor/host_update_win.c"
#undef CreateFileW
#undef DeleteFileW
#undef CreateDirectoryW
#undef RemoveDirectoryW

// What `host_app_win.c` has.
WCHAR *gestor_wide(const uint8_t *text, size_t n) {
    WCHAR *out = calloc(n + 1, sizeof *out);
    if (out) MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)n, out, (int)n);
    return out;
}
WCHAR *gestor_path(const uint8_t *path, size_t n) { return gestor_wide(path, n); }
bool gestor_add(Bytes *b, const void *more, size_t n) { (void)b; (void)more; (void)n; return true; }
bool gestor_add_text(Bytes *b, const WCHAR *text) { (void)b; (void)text; return true; }

static char base[MAX_PATH], self[MAX_PATH];
static const char *FILES[] = {"assets\\a.txt", "assets\\b.txt", "fondo.exe", "LICENSE.txt"};

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); exit(2); }
    fputs(text, f);
    fclose(f);
}

// A version in `folder`: its program is this one, with the letter of the version after its end.
static void make(const char *folder, char version) {
    char path[MAX_PATH], text[2] = {version};
    CreateDirectoryA(folder, NULL);
    snprintf(path, sizeof path, "%s\\assets", folder);
    CreateDirectoryA(path, NULL);
    for (int i = 0; i < 4; i++) { snprintf(path, sizeof path, "%s\\%s", folder, FILES[i]); put(path, text); }
    snprintf(path, sizeof path, "%s\\sanguina.exe", folder);
    CopyFileA(self, path, FALSE);
    FILE *f = fopen(path, "ab");
    fputc(version, f);
    fclose(f);
}

static int last_of(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return '-';
    fseek(f, -1, SEEK_END);
    int c = fgetc(f);
    fclose(f);
    return c;
}

// The letter of a whole version, or 0.
static int whole(const char *folder) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\sanguina.exe", folder);
    int version = last_of(path);
    for (int i = 0; i < 4; i++) { snprintf(path, sizeof path, "%s\\%s", folder, FILES[i]); if (last_of(path) != version) return 0; }
    return version;
}

static DWORD run(const char *program, const char *what, const char *folder, const char *other, int at) {
    char line[2048];
    STARTUPINFOA info = {.cb = sizeof info};
    PROCESS_INFORMATION p;
    snprintf(line, sizeof line, "\"%s\" %s \"%s\" \"%s\" %d", program, what, folder, other, at);
    if (!CreateProcessA(program, line, NULL, NULL, FALSE, 0, NULL, NULL, &info, &p)) return 1000 + GetLastError();
    DWORD code = 0;
    WaitForSingleObject(p.hProcess, 60000);
    GetExitCodeProcess(p.hProcess, &code);
    CloseHandle(p.hProcess);
    CloseHandle(p.hThread);
    return code;
}

int main(int n, char **a) {
    GetModuleFileNameA(NULL, self, sizeof self);
    if (n == 5) {
        stop_at = atoi(a[4]);
        if (!strcmp(a[1], "swap")) return gestor_update_swap((uint8_t *)a[2], strlen(a[2]), (uint8_t *)a[3], strlen(a[3]));
        WCHAR *one = gestor_wide((uint8_t *)a[2], strlen(a[2])), *two = gestor_wide((uint8_t *)a[3], strlen(a[3]));
        gestor_update_repair(one, two);
        return 0;
    }
    if (n != 2) return 2;
    int bad = 0, ended = 1, olds = 0, news = 0, twice = 0;
    for (int at = 1; ended; at++) {
        for (int again = 0; again < 12; again++) {
            // `again` ends the repair too, at its own steps.
            char app[MAX_PATH], other[MAX_PATH], program[MAX_PATH], work[MAX_PATH], mine[MAX_PATH];
            snprintf(base, sizeof base, "%s\\%d-%d", a[1], at, again);
            CreateDirectoryA(base, NULL);
            snprintf(app, sizeof app, "%s\\app", base);
            snprintf(work, sizeof work, "%s\\work", base);
            CreateDirectoryA(work, NULL);
            snprintf(other, sizeof other, "%s\\Sanguina", work);
            make(app, 'A');
            make(other, 'B');
            snprintf(mine, sizeof mine, "%s\\of the user.txt", app);
            put(mine, "x");
            snprintf(program, sizeof program, "%s\\sanguina.exe", app);
            DWORD code = run(program, "swap", app, other, at);
            if (code != 99) {
                ended = 0;
                if (code || whole(app) != 'B' || whole(other) != 'A') { printf("the whole change: code %lu, %c and %c\n", code, whole(app), whole(other)); bad++; }
                break;
            }
            if (GetFileAttributesA(program) == INVALID_FILE_ATTRIBUTES) { printf("step %d leaves no program\n", at); bad++; break; }
            DWORD first = again ? run(program, "repair", app, other, again) : 0;
            code = run(program, "repair", app, other, 0);
            int is = whole(app);
            if (code || !is || last_of(mine) != 'x') { printf("step %d, repair ended at %d: code %lu, version %d\n", at, again, code, is); bad++; }
            if (is == 'A') olds++;
            if (is == 'B') news++;
            if (again && first == 99) twice++;
            if (again && first != 99) break;
        }
    }
    printf("%s: %d ends as the old version, %d as the new one, %d of them with the repair ended too\n", bad ? "FAILED" : "ok", olds, news, twice);
    return bad != 0;
}
