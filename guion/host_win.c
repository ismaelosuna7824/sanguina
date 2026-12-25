// QuickJS bridge. As in `host_mac.c`, the scripts of a scene run in a second process of this same
// executable, which can be stopped for real, and every decision is made in Blood. The process is in an
// AppContainer without capabilities, so it reaches no file of the user, no network and no other
// process, and in a job that ends it with this one.
#include <winsock2.h>
#include <windows.h>
#include <psapi.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quickjs/quickjs.h"

// A request of this length asks for a garbage collection.
#define COLLECT UINT32_MAX
#define WORKER_ENV L"GUION_WORKER"
// What the calls of a script can take. The thread has some more, for what QuickJS does not count.
#define SCRIPT_STACK (1024 * 1024)
#define WORKER_STACK (2 * 1024 * 1024)
// The job refuses more memory than this, and the host ends the process with half of it.
#define WORKER_MEMORY (512ull * 1024 * 1024)
#define PIPE_SIZE (64 * 1024)
// Name of the AppContainer. Its SID, which only depends on it, is in `launch`.
#define CONTAINER L"Sanguina.Scripts"

// Memory that both processes see: what the scripts are doing, and what they have to stop.
typedef struct {
    _Atomic int32_t script;  // number of the script that runs, or -1
    _Atomic int32_t turn;    // changes whenever a script starts to run
    _Atomic int32_t stop;    // the turn that has to end
    _Atomic int32_t hog;     // the script that took the most memory in a command of this request
    _Atomic uint64_t took;   // how much it took
    _Atomic uint64_t before; // memory of the process when the last command started
} GuionBoard;

static uint64_t memory(HANDLE process) {
    PROCESS_MEMORY_COUNTERS_EX use = {.cb = sizeof use};
    return K32GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS *)&use, sizeof use) ? use.PrivateUsage : 0;
}

// ---- the second process ------------------------------------------------------------------------

typedef struct { HANDLE pipe; GuionBoard *board; } Worker;

static _Noreturn void leave(UINT code) {
    TerminateProcess(GetCurrentProcess(), code);
    __builtin_unreachable();
}

static bool read_all(HANDLE pipe, void *out, size_t n) {
    for (uint8_t *p = out; n;) {
        DWORD got = 0;
        if (!ReadFile(pipe, p, (DWORD)(n < 1u << 30 ? n : 1u << 30), &got, NULL) || !got) return false;
        p += got;
        n -= got;
    }
    return true;
}

static bool write_all(HANDLE pipe, const void *data, size_t n) {
    for (const uint8_t *p = data; n;) {
        DWORD put = 0;
        if (!WriteFile(pipe, p, (DWORD)(n < 1u << 30 ? n : 1u << 30), &put, NULL) || !put) return false;
        p += put;
        n -= put;
    }
    return true;
}

// Replies start with their length and a byte: 1 if the text is an error. They go in one piece, which
// wakes the host once.
static void reply(HANDLE pipe, JSContext *ctx, JSValue value, bool failed) {
    size_t n = 0;
    const char *text = JS_ToCStringLen(ctx, &n, value);
    if (!text) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        n = 0;
    }
    uint8_t *all = n < UINT32_MAX - 5 ? malloc(n + 5) : NULL;
    if (!all) leave(1);
    uint32_t size = (uint32_t)n;
    memcpy(all, &size, 4);
    all[4] = failed;
    if (n) memcpy(all + 5, text, n);
    if (!write_all(pipe, all, n + 5)) leave(0);
    free(all);
    if (text) JS_FreeCString(ctx, text);
}

// Runs the next command and the promises that settle after it, and notes the memory that its script
// takes.
static JSValue next(JSContext *ctx, JSValue run, GuionBoard *board, int args, JSValue *arg) {
    JSValue value = JS_Call(ctx, run, JS_UNDEFINED, args, arg);
    JSContext *of;
    // A promise that fails is only of its script.
    for (int state; (state = JS_ExecutePendingJob(JS_GetRuntime(ctx), &of));) if (state < 0) JS_FreeValue(of, JS_GetException(of));
    uint64_t before = atomic_load(&board->before), after = memory(GetCurrentProcess());
    if (after > before && after - before > atomic_load(&board->took)) {
        atomic_store(&board->took, after - before);
        atomic_store(&board->hog, atomic_load(&board->script));
    }
    atomic_store(&board->before, after);
    return value;
}

// The first request is the preamble: a function that takes the board, and returns the one that runs
// commands.
static JSValue prepare(JSContext *ctx, const char *text, size_t n, GuionBoard *board) {
    JSValue make = JS_Eval(ctx, text, n, "preamble", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(make)) return make;
    JSValue buffer = JS_NewArrayBuffer(ctx, (uint8_t *)board, sizeof *board, 0, NULL, NULL, false);
    JSValue list = JS_NewTypedArray(ctx, 1, &buffer, JS_TYPED_ARRAY_INT32);
    JSValue run = JS_Call(ctx, make, JS_UNDEFINED, 1, &list);
    JS_FreeValue(ctx, list);
    JS_FreeValue(ctx, buffer);
    JS_FreeValue(ctx, make);
    return run;
}

static DWORD WINAPI serve(void *worker) {
    HANDLE pipe = ((Worker *)worker)->pipe;
    GuionBoard *board = ((Worker *)worker)->board;
    JSRuntime *rt = JS_NewRuntime();
    if (!rt) leave(1);
    JS_SetMaxStackSize(rt, SCRIPT_STACK);
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) leave(1);
    JSValue run = JS_UNDEFINED;
    for (;;) {
        uint32_t n;
        if (!read_all(pipe, &n, sizeof n)) leave(0);
        if (n == COLLECT) {
            JS_RunGC(rt);
            HeapCompact(GetProcessHeap(), 0);
            continue;
        }
        char *text = malloc((size_t)n + 1);
        if (!text || !read_all(pipe, text, n)) leave(0);
        text[n] = 0;
        JSValue value;
        if (JS_IsUndefined(run)) {
            value = prepare(ctx, text, n, board);
            if (!JS_IsException(value)) {
                run = value;
                value = JS_NewString(ctx, "");
            }
        } else {
            JSValue arg = JS_NewStringLen(ctx, text, n);
            atomic_store(&board->hog, -1);
            atomic_store(&board->took, 0);
            atomic_store(&board->before, memory(GetCurrentProcess()));
            value = next(ctx, run, board, 1, &arg);
            JS_FreeValue(ctx, arg);
            // It returns `true` between commands: promises settle there, on the account of the script
            // that made them.
            while (JS_IsBool(value)) value = next(ctx, run, board, 0, NULL);
        }
        free(text);
        bool failed = JS_IsException(value);
        if (failed) value = JS_GetException(ctx);
        reply(pipe, ctx, value, failed);
        JS_FreeValue(ctx, value);
    }
}

// Turns a copy of this executable that `guion_start` launched into the second process, before `main`
// starts.
__attribute__((constructor)) static void guion_worker(void) {
    WCHAR text[64];
    DWORD n = GetEnvironmentVariableW(WORKER_ENV, text, 64);
    if (!n) return;
    unsigned long long pipe = 0, section = 0;
    if (n >= 64 || swscanf(text, L"%llx,%llx", &pipe, &section) != 2) leave(1);
    // No script runs out of the sandbox.
    HANDLE token = NULL;
    DWORD inside = 0, size;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) || !GetTokenInformation(token, TokenIsAppContainer, &inside, sizeof inside, &size) || !inside) leave(1);
    CloseHandle(token);
    Worker worker = {(HANDLE)(uintptr_t)pipe, MapViewOfFile((HANDLE)(uintptr_t)section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(GuionBoard))};
    if (!worker.board) leave(1);
    CloseHandle((HANDLE)(uintptr_t)section);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    HANDLE thread = CreateThread(NULL, WORKER_STACK, serve, &worker, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (thread) WaitForSingleObject(thread, INFINITE);
    leave(1);
}

// ---- the process of the host -------------------------------------------------------------------

typedef struct {
    HANDLE process, job, pipe;
    GuionBoard *board;
    OVERLAPPED in, out;
    bool reading;
    uint8_t head[5];
    uint8_t *body;
    size_t got;  // bytes of the head and the body that have arrived
} GuionHost;

// Mirrors the struct of the same name in `host.blood`. `flags`: 1 a reply is ready, 2 it is an
// error, 4 the process has ended.
typedef struct {
    double now, cpu;
    uint64_t footprint, before, took, size;
    int32_t script, hog, turn;
    uint32_t flags;
} GuionState;

static void free_host(GuionHost *h) {
    if (h->process) {
        TerminateProcess(h->process, 1);
        WaitForSingleObject(h->process, INFINITE);
        CloseHandle(h->process);
    }
    if (h->job) CloseHandle(h->job);
    if (h->reading) {
        DWORD n;
        CancelIoEx(h->pipe, &h->in);
        GetOverlappedResult(h->pipe, &h->in, &n, TRUE);
    }
    if (h->pipe != INVALID_HANDLE_VALUE) CloseHandle(h->pipe);
    if (h->in.hEvent) CloseHandle(h->in.hEvent);
    if (h->out.hEvent) CloseHandle(h->out.hEvent);
    if (h->board) UnmapViewOfFile(h->board);
    free(h->body);
    free(h);
}

// Both ends of a pipe: the one of the other process can be inherited, and waits for its data.
static bool open_pipe(GuionHost *h, HANDLE *far_end) {
    static _Atomic uint32_t count;
    WCHAR name[96];
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks);
    swprintf(name, 96, L"\\\\.\\pipe\\guion.%lu.%u.%llx", GetCurrentProcessId(), atomic_fetch_add(&count, 1), (unsigned long long)ticks.QuadPart);
    h->pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, PIPE_SIZE, PIPE_SIZE, 0, NULL);
    if (h->pipe == INVALID_HANDLE_VALUE) return false;
    SECURITY_ATTRIBUTES inherits = {sizeof inherits, NULL, TRUE};
    *far_end = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, &inherits, OPEN_EXISTING, 0, NULL);
    return *far_end != INVALID_HANDLE_VALUE;
}

static bool open_job(GuionHost *h) {
    h->job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {.ProcessMemoryLimit = WORKER_MEMORY, .BasicLimitInformation = {.ActiveProcessLimit = 1,
        .LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION}};
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui = {JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS | JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
        JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD};
    return h->job && SetInformationJobObject(h->job, JobObjectExtendedLimitInformation, &limits, sizeof limits) &&
        SetInformationJobObject(h->job, JobObjectBasicUIRestrictions, &ui, sizeof ui);
}

// Adds a variable to an environment block.
static size_t put_variable(WCHAR *block, size_t at, size_t cap, const WCHAR *name, const WCHAR *value) {
    int n = swprintf(block + at, cap - at, L"%ls=%ls", name, value);
    return n > 0 ? at + (size_t)n + 1 : at;
}

// Windows keeps a folder and a key for each container of a user. Uninstalling deletes them.
static bool make_profile(void) {
    HMODULE library = LoadLibraryExW(L"userenv.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HRESULT(WINAPI *create)(PCWSTR, PCWSTR, PCWSTR, PSID_AND_ATTRIBUTES, DWORD, PSID *) = library ? (void *)GetProcAddress(library, "CreateAppContainerProfile") : NULL;
    PSID sid = NULL;
    HRESULT hr = create ? create(CONTAINER, CONTAINER, L"Scripts of the wallpapers of Sanguina", NULL, 0, &sid) : E_NOTIMPL;
    if (sid) FreeSid(sid);
    if (library) FreeLibrary(library);
    return SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
}

static bool launch(GuionHost *h, HANDLE pipe, HANDLE section) {
    WCHAR exe[2048], system[MAX_PATH], value[1024], block[2048] = {0};
    DWORD n = GetModuleFileNameW(NULL, exe, 2048);
    if (!n || n >= 2048 || !GetSystemDirectoryW(system, MAX_PATH)) return false;
    // Only the time zone matters to a script. Windows wants the other two for the container.
    static const WCHAR *const KEPT[] = {L"SystemRoot", L"LOCALAPPDATA", L"TZ"};
    size_t at = 0;
    swprintf(value, 1024, L"%llx,%llx", (unsigned long long)(uintptr_t)pipe, (unsigned long long)(uintptr_t)section);
    at = put_variable(block, at, 2046, WORKER_ENV, value);
    for (int i = 0; i < 3; i++) if ((n = GetEnvironmentVariableW(KEPT[i], value, 1024)) && n < 1024) at = put_variable(block, at, 2046, KEPT[i], value);

    SID_IDENTIFIER_AUTHORITY packages = SECURITY_APP_PACKAGE_AUTHORITY;
    SECURITY_CAPABILITIES box = {0};
    if (!AllocateAndInitializeSid(&packages, SECURITY_APP_PACKAGE_RID_COUNT, SECURITY_APP_PACKAGE_BASE_RID, 0x0a6acfdb, 0xc5852220, 0x10761c70, 0xd334b0a2, 0xf3eb870d, 0x3cec9909, 0xda12ee04, &box.AppContainerSid)) return false;
    HANDLE inherited[2] = {pipe, section};
    DWORD64 rules = PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON | PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON | PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_PREFER_SYSTEM32_ALWAYS_ON;
    DWORD children = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
    STARTUPINFOEXW start = {.StartupInfo = {.cb = sizeof start}};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 5, 0, &size);
    start.lpAttributeList = malloc(size);
    PROCESS_INFORMATION made = {0};
    bool ok = start.lpAttributeList && InitializeProcThreadAttributeList(start.lpAttributeList, 5, 0, &size);
    DWORD error = ok ? 0 : GetLastError();
    if (ok) {
        ok = UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, NULL, NULL) &&
            UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &box, sizeof box, NULL, NULL) &&
            UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &h->job, sizeof h->job, NULL, NULL) &&
            UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &rules, sizeof rules, NULL, NULL) &&
            UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &children, sizeof children, NULL, NULL);
        error = ok ? 0 : GetLastError();
        for (int tries = 0; ok && !made.hProcess && tries < 2; tries++) {
            if (CreateProcessW(exe, NULL, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | DETACHED_PROCESS, block, system, &start.StartupInfo, &made)) break;
            error = GetLastError();
            // The first time ever, the container has no profile.
            ok = error == ERROR_FILE_NOT_FOUND && !tries && make_profile();
        }
        ok = made.hProcess != NULL;
        DeleteProcThreadAttributeList(start.lpAttributeList);
    }
    free(start.lpAttributeList);
    FreeSid(box.AppContainerSid);
    if (made.hThread) CloseHandle(made.hThread);
    h->process = made.hProcess;
    SetLastError(error);
    return ok;
}

uint64_t guion_start(int32_t *code) {
    GuionHost *h = calloc(1, sizeof *h);
    if (!h) { *code = ERROR_OUTOFMEMORY; return 0; }
    h->pipe = INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES inherits = {sizeof inherits, NULL, TRUE};
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, &inherits, PAGE_READWRITE, 0, sizeof(GuionBoard), NULL), far_end = INVALID_HANDLE_VALUE;
    h->board = section ? MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(GuionBoard)) : NULL;
    bool ok = h->board && (h->in.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL)) && (h->out.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL)) && open_job(h) && open_pipe(h, &far_end);
    if (ok) {
        atomic_store(&h->board->script, -1);
        ok = launch(h, far_end, section);
    }
    *code = ok ? 0 : (int32_t)GetLastError();
    if (far_end != INVALID_HANDLE_VALUE) CloseHandle(far_end);
    if (section) CloseHandle(section);
    if (ok) return (uint64_t)h;
    if (!*code) *code = ERROR_GEN_FAILURE;
    free_host(h);
    return 0;
}

static double now(void) {
    static LARGE_INTEGER rate;
    LARGE_INTEGER t;
    if (!rate.QuadPart) QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)rate.QuadPart;
}

enum { SEND_MS = 30000 };

static bool put(GuionHost *h, const void *data, size_t n) {
    for (const uint8_t *p = data; n;) {
        DWORD sent = 0;
        HANDLE any[2] = {h->out.hEvent, h->process};
        if (!WriteFile(h->pipe, p, (DWORD)(n < 1u << 30 ? n : 1u << 30), NULL, &h->out)) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            // The other process may still be starting. If it ended, this does not wait.
            if (WaitForMultipleObjects(2, any, FALSE, SEND_MS) != WAIT_OBJECT_0) CancelIoEx(h->pipe, &h->out);
        }
        if (!GetOverlappedResult(h->pipe, &h->out, &sent, TRUE) || !sent) return false;
        p += sent;
        n -= sent;
    }
    return true;
}

int32_t guion_send(uint64_t host, const uint8_t *text, size_t n) {
    GuionHost *h = (GuionHost *)host;
    if (n >= COLLECT) return -1;
    uint32_t size = (uint32_t)n;
    h->got = 0;
    return put(h, &size, sizeof size) && put(h, text, n) ? 0 : -1;
}

// Reads what has arrived of a reply. Returns whether there may be more now.
static bool take(GuionHost *h, uint64_t max, GuionState *s) {
    uint32_t size = 0;
    if (h->got >= sizeof h->head) memcpy(&size, h->head, 4);
    bool in_head = h->got < sizeof h->head;
    uint8_t *to = in_head ? h->head + h->got : h->body + (h->got - sizeof h->head);
    size_t want = in_head ? sizeof h->head - h->got : size - (h->got - sizeof h->head);
    if (want) {
        DWORD n = 0;
        if (!h->reading && !ReadFile(h->pipe, to, (DWORD)want, NULL, &h->in) && GetLastError() != ERROR_IO_PENDING) { s->flags |= 4; return false; }
        h->reading = true;
        if (!GetOverlappedResult(h->pipe, &h->in, &n, FALSE) && GetLastError() == ERROR_IO_INCOMPLETE) return false;
        h->reading = false;
        if (!n) { s->flags |= 4; return false; }
        h->got += n;
    }
    if (h->got < sizeof h->head) return true;
    memcpy(&size, h->head, 4);
    if (in_head) {
        uint8_t *body = size <= max ? realloc(h->body, size ? size : 1) : NULL;
        if (!body) { s->flags |= 4; return false; }
        h->body = body;
    }
    if (h->got - sizeof h->head < size) return true;
    s->size = size;
    s->flags |= h->head[4] ? 3 : 1;
    return false;
}

// Waits up to `ms` for the reply to the last request, which can have `max` bytes.
void guion_wait(uint64_t host, int32_t ms, uint64_t max, GuionState *s) {
    GuionHost *h = (GuionHost *)host;
    memset(s, 0, sizeof *s);
    double end = now() + ms / 1000.0;
    // Before a request there is nothing to read.
    while (ms > 0) {
        while (take(h, max, s)) {}
        double left = (end - now()) * 1000;
        if (s->flags || left <= 0) break;
        // The pipe ends with the process, so its end is seen here too.
        if (WaitForSingleObject(h->in.hEvent, (DWORD)(left + 0.999)) != WAIT_OBJECT_0) break;
    }
    FILETIME made, ended, kernel, user;
    if (GetProcessTimes(h->process, &made, &ended, &kernel, &user)) {
        uint64_t used = ((uint64_t)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime) + ((uint64_t)user.dwHighDateTime << 32 | user.dwLowDateTime);
        s->cpu = (double)used / 1e7;
    }
    s->footprint = memory(h->process);
    s->script = atomic_load(&h->board->script);
    s->turn = atomic_load(&h->board->turn);
    s->hog = atomic_load(&h->board->hog);
    s->took = atomic_load(&h->board->took);
    s->before = atomic_load(&h->board->before);
    s->now = now();
}

void guion_read(uint64_t host, uint8_t *out, size_t n) { memcpy(out, ((GuionHost *)host)->body, n); }

void guion_interrupt(uint64_t host, int32_t turn) { atomic_store(&((GuionHost *)host)->board->stop, turn); }

void guion_collect(uint64_t host) {
    uint32_t mark = COLLECT;
    put((GuionHost *)host, &mark, sizeof mark);
}

void guion_stop(uint64_t host) { free_host((GuionHost *)host); }
