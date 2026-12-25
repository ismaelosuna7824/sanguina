// Takes the application away: what the list of programs of Windows starts. It leaves the wallpapers that were
// downloaded, unless the user says otherwise, and nothing else.
#include "host_win.h"
#include <shlobj.h>
#include <stdio.h>
#include <wchar.h>

enum { LONG_PATH = 4096 };
#define VERSION_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\"
// Everything that `empaquetar.ps1` puts in the folder of the application.
static const WCHAR *const OURS[] = {L"assets", L"fondo.exe", L"LICENSE.txt", L"NOTICE.txt"};

static const WCHAR *in(WCHAR out[LONG_PATH], const WCHAR *folder, const WCHAR *name) {
    swprintf(out, LONG_PATH, L"%ls\\%ls", folder, name);
    return out;
}

static bool is_there(const WCHAR *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

// Deletes a file or a folder with all that is in it. A link goes, never what it leads to. A program that is just
// ending has its file for a moment more.
static bool erase(const WCHAR *path) {
    DWORD kind = GetFileAttributesW(path);
    if (kind == INVALID_FILE_ATTRIBUTES) return true;
    if (kind & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path, kind & ~FILE_ATTRIBUTE_READONLY);
    if (kind & FILE_ATTRIBUTE_DIRECTORY && !(kind & FILE_ATTRIBUTE_REPARSE_POINT)) {
        WCHAR *next = malloc(LONG_PATH * sizeof *next);
        WIN32_FIND_DATAW d;
        HANDLE find = next ? FindFirstFileW(in(next, path, L"*"), &d) : INVALID_HANDLE_VALUE;
        if (find != INVALID_HANDLE_VALUE) {
            do if (wcscmp(d.cFileName, L".") && wcscmp(d.cFileName, L"..")) erase(in(next, path, d.cFileName)); while (FindNextFileW(find, &d));
            FindClose(find);
        }
        free(next);
    }
    for (int i = 0; i < 50; i++, Sleep(100)) {
        if (kind & FILE_ATTRIBUTE_DIRECTORY ? RemoveDirectoryW(path) : DeleteFileW(path)) return true;
        DWORD why = GetLastError();
        if (why == ERROR_FILE_NOT_FOUND || why == ERROR_PATH_NOT_FOUND) return true;
        if (why == ERROR_DIR_NOT_EMPTY) return false;
    }
    return false;
}

static bool has_any(const WCHAR *folder) {
    WCHAR all[LONG_PATH];
    WIN32_FIND_DATAW d;
    bool any = false;
    HANDLE find = FindFirstFileW(in(all, folder, L"*"), &d);
    if (find == INVALID_HANDLE_VALUE) return false;
    do any = wcscmp(d.cFileName, L".") && wcscmp(d.cFileName, L".."); while (!any && FindNextFileW(find, &d));
    FindClose(find);
    return any;
}

// Ends the sign-in that DepotDownloader keeps outside of our folders. The application wrote down where.
static void sign_out(const WCHAR *data, const WCHAR *local) {
    WCHAR path[LONG_PATH], allowed[LONG_PATH];
    char text[2048];
    DWORD n = 0;
    HANDLE file = CreateFileW(in(path, data, L"depotdownloader\\token-store.txt"), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    bool ok = ReadFile(file, text, sizeof text, &n, NULL);
    CloseHandle(file);
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r' || text[n - 1] == ' ')) n--;
    WCHAR *store = ok && n ? gestor_path((uint8_t *)text, n) : NULL, *name = store ? wcsrchr(store, '\\') : NULL;
    in(allowed, local, L"IsolatedStorage\\");
    if (name && !wcsstr(store, L"\\..") && !_wcsnicmp(store, allowed, wcslen(allowed)) && !_wcsicmp(name, L"\\account.config")) DeleteFileW(store);
    free(store);
}

static bool in_spanish(void) { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_SPANISH; }

static int ask(const WCHAR *english, const WCHAR *spanish, UINT how) {
    return MessageBoxW(NULL, in_spanish() ? spanish : english, L"Sanguina", how | MB_SETFOREGROUND);
}

// `data` is the folder of the settings. Quietly it asks nothing and keeps the wallpapers.
void gestor_remove(const WCHAR *data, bool quietly) {
    WCHAR self[LONG_PATH], app[LONG_PATH], path[LONG_PATH], known[MAX_PATH] = L"", key[256], *local = NULL, *menu = NULL;
    DWORD size = sizeof known;
    GetModuleFileNameW(NULL, self, LONG_PATH);
    wcscpy(app, self);
    *wcsrchr(app, '\\') = 0;
    swprintf(key, ARRAYSIZE(key), VERSION_KEY L"Uninstall\\%ls", APP_ID);
    RegGetValueW(HKEY_CURRENT_USER, key, L"InstallLocation", RRF_RT_REG_SZ, NULL, known, &size);
    if (_wcsicmp(known, app)) {
        // A copy that was only unpacked, or one of a developer.
        if (!quietly) ask(L"This copy was not installed: to remove it, delete its folder.", L"Esta copia no se instaló: para quitarla, borra su carpeta.", MB_ICONINFORMATION);
        return;
    }
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local)) || FAILED(SHGetKnownFolderPath(&FOLDERID_Programs, 0, NULL, &menu))) return;
    bool keep = true;
    WCHAR downloads[LONG_PATH], steam[LONG_PATH];
    in(downloads, data, L"downloads");
    in(steam, data, L"steam");
    if (!quietly) {
        int said = has_any(downloads) || has_any(in(path, steam, L"steamapps\\workshop\\content"))
            ? ask(L"Remove Sanguina and also delete the wallpapers that you downloaded with it?\n\nYes: delete them too.\nNo: keep them.\n\nWallpapers in your own folders stay where they are in any case.",
                  L"¿Quitar Sanguina y eliminar también los fondos que descargaste con ella?\n\nSí: eliminarlos también.\nNo: conservarlos.\n\nLos fondos que están en tus propias carpetas se quedan donde están en cualquier caso.",
                  MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2)
            : ask(L"Remove Sanguina?", L"¿Quitar Sanguina?", MB_OKCANCEL | MB_ICONQUESTION);
        if (said == IDCANCEL) return;
        keep = said != IDYES;
    }
    // The one that runs, with its wallpapers.
    HWND running = gestor_other(data);
    DWORD pid = 0;
    if (running) {
        GetWindowThreadProcessId(running, &pid);
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        PostMessageW(running, WM_CLOSE, 0, 0);
        bool ended = !process || WaitForSingleObject(process, 15000) == WAIT_OBJECT_0;
        if (process) CloseHandle(process);
        if (!ended) {
            if (!quietly) ask(L"Sanguina is still running. Quit it from its icon next to the clock and try again.", L"Sanguina sigue abierta. Sal desde su icono junto al reloj e inténtalo de nuevo.", MB_ICONERROR);
            return;
        }
    }
    SetCurrentDirectoryW(local);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, VERSION_KEY L"Run", L"Sanguina");
    RegDeleteKeyValueW(HKEY_CURRENT_USER, VERSION_KEY L"Explorer\\StartupApproved\\Run", L"Sanguina");
    // The container of the process that runs the scripts of wallpapers.
    HMODULE userenv = LoadLibraryExW(L"userenv.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HRESULT(WINAPI *delete_profile)(PCWSTR) = userenv ? (void *)GetProcAddress(userenv, "DeleteAppContainerProfile") : NULL;
    if (delete_profile) delete_profile(L"Sanguina.Scripts");

    sign_out(data, local);
    WIN32_FIND_DATAW d;
    HANDLE find = FindFirstFileW(in(path, data, L"*"), &d);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..") || (keep && (!_wcsicmp(d.cFileName, L"downloads") || !_wcsicmp(d.cFileName, L"steam")))) continue;
            erase(in(path, data, d.cFileName));
        } while (FindNextFileW(find, &d));
        FindClose(find);
    }
    // Only when nothing is in them.
    RemoveDirectoryW(downloads);
    RemoveDirectoryW(data);

    erase(in(path, menu, L"Sanguina.lnk"));
    WCHAR parent[LONG_PATH];
    wcscpy(parent, app);
    *wcsrchr(parent, '\\') = 0;
    erase(in(path, parent, L"." APP_ID L".update"));
    for (size_t i = 0; i < ARRAYSIZE(OURS); i++) erase(in(path, app, OURS[i]));
    // A program that runs cannot delete itself, but it can move away, and somebody deletes it there later.
    WCHAR temp[MAX_PATH], line[2 * MAX_PATH + 200], shell[MAX_PATH];
    GetTempPathW(ARRAYSIZE(temp), temp);
    swprintf(path, LONG_PATH, L"%lssanguina-%lu.exe", temp, GetCurrentProcessId());
    bool away = MoveFileExW(self, path, 0);
    RemoveDirectoryW(app);
    if (!is_there(self)) RegDeleteTreeW(HKEY_CURRENT_USER, key);
    // Last, because that somebody only tries for half a minute.
    if (!quietly) ask(L"Sanguina was removed.", L"Sanguina se ha quitado.", MB_ICONINFORMATION);
    STARTUPINFOW info = {.cb = sizeof info};
    PROCESS_INFORMATION started;
    GetSystemDirectoryW(shell, ARRAYSIZE(shell));
    wcscat(shell, L"\\cmd.exe");
    // `ping` waits a second between two tries.
    swprintf(line, ARRAYSIZE(line), L"cmd.exe /d /c \"for /l %%i in (1,1,30) do @(del \"%ls\" 2>nul & if not exist \"%ls\" exit & ping -n 2 127.0.0.1 >nul)\"", path, path);
    if (away && CreateProcessW(shell, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, temp, &info, &started)) {
        CloseHandle(started.hThread);
        CloseHandle(started.hProcess);
    }
    CoTaskMemFree(local);
    CoTaskMemFree(menu);
}
