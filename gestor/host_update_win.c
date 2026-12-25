// What an update needs of Windows: signatures, digests, the change of places and the restart.
#include "host_win.h"
#include <bcrypt.h>
#include <stdio.h>
#include <wchar.h>

// The two numbers of an ECDSA signature, from DER to 32 bytes each.
static bool raw_signature(const uint8_t *der, size_t n, uint8_t out[64]) {
    if (n < 8 || n > 72 || der[0] != 0x30 || der[1] != n - 2) return false;
    size_t at = 2;
    memset(out, 0, 64);
    for (int i = 0; i < 2; i++) {
        if (at + 2 > n || der[at] != 0x02) return false;
        size_t len = der[at + 1];
        at += 2;
        if (!len || at + len > n || der[at] & 0x80) return false;
        const uint8_t *from = der + at;
        at += len;
        // One zero in front of a number that would look negative, and no other.
        if (len > 1 && !from[0]) {
            if (!(from[1] & 0x80)) return false;
            from++;
            len--;
        }
        if (len > 32) return false;
        memcpy(out + 32 * i + 32 - len, from, len);
    }
    return at == n;
}

// Whether `signature` (DER) is of `message` by the P-256 key `key` (X9.63).
int32_t gestor_update_verified(const uint8_t *key, size_t keyLen, const uint8_t *message, size_t len, const uint8_t *signature, size_t signatureLen) {
    struct { BCRYPT_ECCKEY_BLOB head; uint8_t point[64]; } blob = {.head = {BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32}};
    uint8_t digest[32], raw[64];
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_KEY_HANDLE k = NULL;
    if (keyLen != 65 || key[0] != 4 || len > ULONG_MAX || !raw_signature(signature, signatureLen, raw)) return 0;
    memcpy(blob.point, key + 1, 64);
    bool ok = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)message, (ULONG)len, digest, sizeof digest) == 0 &&
              BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0) == 0 &&
              BCryptImportKeyPair(algorithm, NULL, BCRYPT_ECCPUBLIC_BLOB, &k, (PUCHAR)&blob, sizeof blob, 0) == 0 &&
              BCryptVerifySignature(k, NULL, digest, sizeof digest, raw, sizeof raw, 0) == 0;
    if (k) BCryptDestroyKey(k);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

// The SHA-256 of a file into 32 bytes; 0 when it cannot be read.
int32_t gestor_update_sha256(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    WCHAR *p = gestor_path(path, len);
    HANDLE file = p && cap == 32 ? CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, NULL) : INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION info;
    BCRYPT_HASH_HANDLE hash = NULL;
    free(p);
    if (file == INVALID_HANDLE_VALUE) return 0;
    bool ok = GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
              BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, NULL, 0, NULL, 0, 0) == 0;
    uint8_t buffer[65536];
    for (DWORD n = 1; ok && n;) ok = ReadFile(file, buffer, sizeof buffer, &n, NULL) && BCryptHashData(hash, buffer, n, 0) == 0;
    ok = ok && BCryptFinishHash(hash, out, 32, 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    CloseHandle(file);
    return ok;
}

// The version of Windows, such as `10.0.26100`.
uint64_t gestor_update_macos(uint8_t *out, size_t cap) {
    LONG(WINAPI *version)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW v = {.dwOSVersionInfoSize = sizeof v};
    char text[64];
    if (!version || version(&v)) return 0;
    int n = snprintf(text, sizeof text, "%lu.%lu.%lu", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber);
    if (n < 0 || (size_t)n > cap) return 0;
    memcpy(out, text, (size_t)n);
    return (uint64_t)n;
}

// ---- the change of places --------------------------------------------------------------------------

enum { MAX_ENTRIES = 32, LONG_PATH = 2048 };
typedef struct { WCHAR name[128]; } Entry;
static const WCHAR PROGRAM[] = L"sanguina.exe";

// What is in a folder; -1 when there is more than in one of ours.
static int entries(const WCHAR *folder, Entry out[MAX_ENTRIES]) {
    WCHAR all[LONG_PATH];
    WIN32_FIND_DATAW d;
    int n = 0;
    swprintf(all, LONG_PATH, L"%ls\\*", folder);
    HANDLE find = FindFirstFileW(all, &d);
    if (find == INVALID_HANDLE_VALUE) return -1;
    do {
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
        if (n == MAX_ENTRIES || wcslen(d.cFileName) >= ARRAYSIZE(out->name)) { n = -1; break; }
        wcscpy(out[n++].name, d.cFileName);
    } while (FindNextFileW(find, &d));
    FindClose(find);
    return n;
}

static bool is_in(const WCHAR *folder, const WCHAR *name) {
    WCHAR path[LONG_PATH];
    swprintf(path, LONG_PATH, L"%ls\\%ls", folder, name);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

static bool move(const WCHAR *from, const WCHAR *to, const WCHAR *name) {
    WCHAR a[LONG_PATH], b[LONG_PATH];
    swprintf(a, LONG_PATH, L"%ls\\%ls", from, name);
    swprintf(b, LONG_PATH, L"%ls\\%ls", to, name);
    // Somebody who looks at a new file, such as an antivirus, is done soon.
    for (int i = 0; i < 40; i++, Sleep(50)) if (MoveFileExW(a, b, MOVEFILE_WRITE_THROUGH)) return true;
    return false;
}

// Puts the program of `two` in the place of the one in `one`, which may be running, and keeps that one in
// `aside`. Whoever looks finds one of them at any time: the old one gets a second name, and the new one takes
// the first in one step. That is how files are renamed since Windows 10 1709, on NTFS.
static bool place_program(const WCHAR *one, const WCHAR *two, const WCHAR *aside) {
    struct { FILE_RENAME_INFO info; WCHAR more[LONG_PATH]; } to = {0};
    WCHAR from[LONG_PATH], kept[LONG_PATH];
    swprintf(from, LONG_PATH, L"%ls\\%ls", two, PROGRAM);
    swprintf(kept, LONG_PATH, L"%ls\\%ls", aside, PROGRAM);
    int n = swprintf(to.info.FileName, LONG_PATH, L"%ls\\%ls", one, PROGRAM);
    if (n > 0 && CreateHardLinkW(kept, to.info.FileName, NULL)) {
        to.info.Flags = 3; // FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS
        to.info.FileNameLength = (DWORD)n * sizeof(WCHAR);
        for (int i = 0; i < 40; i++, Sleep(50)) {
            HANDLE file = CreateFileW(from, DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_WRITE_THROUGH, NULL);
            bool ok = file != INVALID_HANDLE_VALUE && SetFileInformationByHandle(file, (FILE_INFO_BY_HANDLE_CLASS)22 /* FileRenameInfoEx */, &to, sizeof to);
            DWORD why = GetLastError();
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
            if (ok) return true;
            if (why != ERROR_SHARING_VIOLATION && why != ERROR_ACCESS_DENIED) break;
        }
        DeleteFileW(kept);
    }
    // Other file systems leave a moment without a program.
    return move(one, aside, PROGRAM) && (move(two, one, PROGRAM) || (move(aside, one, PROGRAM), false));
}

// `<two>.swap` is there from before the first step until the program is in its place, with a name in each line: `=` when both
// folders had it, `+` when it is new. Nobody else can open it while its writer lives.
static HANDLE open_marker(const WCHAR *two, DWORD how) {
    WCHAR path[LONG_PATH];
    swprintf(path, LONG_PATH, L"%ls.swap", two);
    return CreateFileW(path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, how, FILE_FLAG_WRITE_THROUGH, NULL);
}

static void drop_marker(HANDLE marker) {
    FILE_DISPOSITION_INFO gone = {TRUE};
    SetFileInformationByHandle(marker, FileDispositionInfo, &gone, sizeof gone);
    CloseHandle(marker);
}

// Everything but the program goes back. Whatever step was the last, each file says itself where it was.
static bool undo(const WCHAR *one, const WCHAR *two, const WCHAR *aside, const WCHAR *lines) {
    bool ok = true;
    for (const WCHAR *at = lines; *at;) {
        size_t n = wcscspn(at, L"\n");
        WCHAR name[128];
        if (n > 1 && n <= ARRAYSIZE(name)) {
            wmemcpy(name, at + 1, n - 1);
            name[n - 1] = 0;
            bool kept = is_in(aside, name);
            if (!wcscmp(name, PROGRAM)) {
                if (kept && is_in(one, name)) {
                    WCHAR second[LONG_PATH];
                    swprintf(second, LONG_PATH, L"%ls\\%ls", aside, name);
                    DeleteFileW(second);
                } else if (kept) ok &= move(aside, one, name);
            } else {
                if ((kept || *at == '+') && is_in(one, name) && !is_in(two, name)) ok &= move(one, two, name);
                if (kept) ok &= move(aside, one, name);
            }
        }
        at += n + (at[n] == '\n');
    }
    RemoveDirectoryW(aside);
    return ok;
}

// The new application is in its place: the old one goes to where that was, for a way back.
static void hand_back(const WCHAR *two, const WCHAR *aside) {
    Entry left[MAX_ENTRIES];
    for (int i = 0, n = entries(aside, left); i < n; i++) move(aside, two, left[i].name);
    RemoveDirectoryW(aside);
}

// The application in `a` and the one in `b` change places, on one volume. Windows does not rename a folder with
// a program that runs, but it renames the program: so everything that is in `b` changes with what has the same
// name in `a`. What else is in `a` may be of the user, and stays. The program is the last: until it is there the
// change is undone, by this or by the next start, and with it the change is done. 0 or an error.
int32_t gestor_update_swap(const uint8_t *a, size_t aLen, const uint8_t *b, size_t bLen) {
    WCHAR *one = gestor_path(a, aLen), *two = gestor_path(b, bLen), aside[LONG_PATH] = L"", lines[MAX_ENTRIES * 130 + 1] = {0};
    Entry names[MAX_ENTRIES];
    int n = one && two ? entries(two, names) : -1;
    DWORD kind = one ? GetFileAttributesW(one) : INVALID_FILE_ATTRIBUTES, wrote = 0;
    HANDLE marker = INVALID_HANDLE_VALUE;
    bool ok = n > 0 && kind != INVALID_FILE_ATTRIBUTES && kind & FILE_ATTRIBUTE_DIRECTORY && is_in(two, PROGRAM);
    size_t at = 0;
    for (int i = 0; ok && i < n; i++) at += (size_t)swprintf(lines + at, ARRAYSIZE(lines) - at, L"%lc%ls\n", is_in(one, names[i].name) ? '=' : '+', names[i].name);
    if (ok) {
        swprintf(aside, LONG_PATH, L"%ls.old", two);
        marker = open_marker(two, CREATE_NEW);
        ok = marker != INVALID_HANDLE_VALUE && WriteFile(marker, lines, (DWORD)(at * sizeof *lines), &wrote, NULL) && FlushFileBuffers(marker) && CreateDirectoryW(aside, NULL);
    }
    for (int i = 0; ok && i < n; i++) {
        const WCHAR *name = names[i].name;
        if (wcscmp(name, PROGRAM)) ok = (!is_in(one, name) || move(one, aside, name)) && move(two, one, name);
    }
    ok = ok && (is_in(one, PROGRAM) ? place_program(one, two, aside) : move(two, one, PROGRAM));
    if (!ok && *aside) undo(one, two, aside, lines);
    if (marker != INVALID_HANDLE_VALUE) drop_marker(marker);
    if (ok) hand_back(two, aside);
    free(one);
    free(two);
    return ok ? 0 : 1;
}

// Before anything else of a start: a change of places that a power cut ended is undone, unless the program had its
// place already. `two` is where the updater prepares the other application.
void gestor_update_repair(const WCHAR *one, const WCHAR *two) {
    WCHAR aside[LONG_PATH], lines[MAX_ENTRIES * 130 + 1] = {0};
    HANDLE marker = INVALID_HANDLE_VALUE;
    DWORD got = 0;
    // The one that changes them may live still, for a moment.
    for (int i = 0; i < 100 && (marker = open_marker(two, OPEN_EXISTING)) == INVALID_HANDLE_VALUE; i++, Sleep(50)) if (GetLastError() != ERROR_SHARING_VIOLATION) return;
    if (marker == INVALID_HANDLE_VALUE) return;
    bool ok = ReadFile(marker, lines, sizeof lines - sizeof *lines, &got, NULL);
    swprintf(aside, LONG_PATH, L"%ls.old", two);
    // A marker without all of its lines is older than the first step.
    if (is_in(two, PROGRAM)) ok = ok && undo(one, two, aside, lines);
    if (ok) drop_marker(marker);
    else CloseHandle(marker);
}

// Waits until the disk that `path` is on has everything. The files themselves were written through.
int32_t gestor_update_flush(const uint8_t *path, size_t len) {
    WCHAR *p = gestor_path(path, len);
    HANDLE folder = p ? CreateFileW(p, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL) : INVALID_HANDLE_VALUE;
    free(p);
    if (folder == INVALID_HANDLE_VALUE) return 0;
    bool ok = FlushFileBuffers(folder);
    CloseHandle(folder);
    return ok;
}

// ---- one program per data folder -------------------------------------------------------------------

static HANDLE held;

int32_t gestor_update_hold(const uint8_t *path, size_t len) {
    if (held) return 1;
    WCHAR *p = gestor_path(path, len);
    HANDLE file = p ? CreateFileW(p, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    free(p);
    if (file == INVALID_HANDLE_VALUE) return 0;
    held = file;
    return 1;
}

void gestor_update_release(void) {
    if (held) CloseHandle(held);
    held = NULL;
}

// ---- the restart -----------------------------------------------------------------------------------

static HANDLE next;

// `app` is the program, and `args` end in a zero byte each.
void gestor_update_relaunch(const uint8_t *app, size_t len, const uint8_t *args, size_t argsLen, int32_t front) {
    STARTUPINFOW info = {.cb = sizeof info};
    PROCESS_INFORMATION started = {0};
    Bytes line = {0};
    if (next) CloseHandle(next);
    next = NULL;
    WCHAR *folder = gestor_path(app, len), program[LONG_PATH] = L"", self[LONG_PATH];
    DWORD n = GetModuleFileNameW(NULL, self, LONG_PATH);
    if (folder && n && n < LONG_PATH) swprintf(program, LONG_PATH, L"%ls%ls", folder, wcsrchr(self, '\\'));
    gestor_add(&line, "\"", 1);
    gestor_add_text(&line, program);
    gestor_add(&line, "\"", 1);
    // No argument of ours has a quote or ends in a backslash.
    for (size_t i = 0; i < argsLen; i += strlen((const char *)args + i) + 1) {
        gestor_add(&line, " \"", 2);
        gestor_add(&line, args + i, strlen((const char *)args + i));
        gestor_add(&line, "\"", 1);
    }
    WCHAR *text = gestor_wide(line.bytes, line.n);
    if (text && CreateProcessW(program, text, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, folder, &info, &started)) {
        if (front) AllowSetForegroundWindow(started.dwProcessId);
        CloseHandle(started.hThread);
        next = started.hProcess;
    }
    free(text);
    free(folder);
    free(line.bytes);
}

// 1 while it runs, 2 when it ended or never started.
int32_t gestor_update_relaunched(void) { return next && WaitForSingleObject(next, 0) == WAIT_TIMEOUT ? 1 : 2; }

void gestor_update_relaunch_end(void) {
    if (!next) return;
    TerminateProcess(next, 1);
    WaitForSingleObject(next, 5000);
    CloseHandle(next);
    next = NULL;
}
