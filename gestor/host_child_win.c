// Programs that this one runs and talks to in lines. Each is in a job with everything that it starts, which
// Windows ends with this program.
#include "host_win.h"
#include <psapi.h>

// A line longer than this ends the program that writes it: nobody sends one on purpose.
enum { MAX_LINE = 33554432, KEPT_ERRORS = 4096, MAX_LOG = 1048576, GRACE_MS = 3000, STACK = 65536 };

typedef struct Line { struct Line *next; size_t n; uint8_t text[]; } Line;

typedef struct Child {
    struct Child *next;
    uint64_t id;
    DWORD pid;
    HANDLE process, job, input, output, errors, log, wait, grace;
    _Atomic int refs;            // the list, the two readers and the wait for its end
    SRWLOCK lock;                // of what follows
    Line *first, **last;
    Bytes part, err;             // a line that is not complete, and the last errors
    bool out_closed, err_closed;
} Child;

static Child *G_children;
static uint64_t G_last;

static void let_go(Child *c) {
    if (atomic_fetch_sub(&c->refs, 1) != 1) return;
    for (Line *l; (l = c->first);) { c->first = l->next; free(l); }
    if (c->wait) UnregisterWait(c->wait);
    if (c->grace) UnregisterWait(c->grace);
    HANDLE all[] = {c->input, c->output, c->errors, c->log, c->process, c->job};
    // The job goes last: whatever is left in it ends.
    for (int i = 0; i < 6; i++) if (all[i]) CloseHandle(all[i]);
    free(c->part.bytes);
    free(c->err.bytes);
    free(c);
}

static Child *child_of(uint64_t id) {
    Child *c = G_children;
    while (c && c->id != id) c = c->next;
    return c;
}

static void add_line(Child *c, const uint8_t *from, size_t n) {
    Line *l = malloc(sizeof *l + c->part.n + n);
    if (l) {
        l->next = NULL;
        l->n = c->part.n + n;
        if (c->part.n) memcpy(l->text, c->part.bytes, c->part.n);
        memcpy(l->text + c->part.n, from, n);
        // Programs of Windows end their lines with two characters.
        if (l->n && l->text[l->n - 1] == '\r') l->n--;
        *c->last = l;
        c->last = &l->next;
    }
    c->part.n = 0;
}

static DWORD WINAPI read_output(void *data) {
    Child *c = data;
    uint8_t buffer[16384];
    for (DWORD n; ReadFile(c->output, buffer, sizeof buffer, &n, NULL);) {
        AcquireSRWLockExclusive(&c->lock);
        const uint8_t *from = buffer, *end = buffer + n;
        for (const uint8_t *at; (at = memchr(from, '\n', (size_t)(end - from))); from = at + 1) add_line(c, from, (size_t)(at - from));
        bool ok = gestor_add(&c->part, from, (size_t)(end - from)) && c->part.n <= MAX_LINE;
        bool some = c->first != NULL;
        ReleaseSRWLockExclusive(&c->lock);
        if (!ok) TerminateJobObject(c->job, 1);
        if (some) gestor_wake();
    }
    AcquireSRWLockExclusive(&c->lock);
    c->out_closed = true;
    ReleaseSRWLockExclusive(&c->lock);
    gestor_wake();
    let_go(c);
    return 0;
}

static DWORD WINAPI read_errors(void *data) {
    Child *c = data;
    uint8_t buffer[4096];
    for (DWORD n, written; ReadFile(c->errors, buffer, sizeof buffer, &n, NULL);) {
        AcquireSRWLockExclusive(&c->lock);
        gestor_add(&c->err, buffer, n);
        if (c->err.n > KEPT_ERRORS) {
            memmove(c->err.bytes, c->err.bytes + c->err.n - KEPT_ERRORS, KEPT_ERRORS);
            c->err.n = KEPT_ERRORS;
        }
        ReleaseSRWLockExclusive(&c->lock);
        if (c->log) WriteFile(c->log, buffer, n, &written, NULL);
    }
    AcquireSRWLockExclusive(&c->lock);
    c->err_closed = true;
    ReleaseSRWLockExclusive(&c->lock);
    gestor_wake();
    let_go(c);
    return 0;
}

// On a thread of the pool.
static void CALLBACK on_end(void *data, BOOLEAN timed_out) {
    (void)timed_out;
    gestor_wake();
    let_go(data);
}

static void CALLBACK on_grace(void *data, BOOLEAN timed_out) {
    Child *c = data;
    if (timed_out) TerminateJobObject(c->job, 1);
    let_go(c);
}

static HANDLE open_log(const uint8_t *path, size_t len) {
    WCHAR *text = len ? gestor_path(path, len) : NULL;
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!text) return NULL;
    // It starts over at a megabyte.
    bool is_full = GetFileAttributesExW(text, GetFileExInfoStandard, &info) && (info.nFileSizeHigh || info.nFileSizeLow > MAX_LOG);
    HANDLE out = CreateFileW(text, is_full ? GENERIC_WRITE : FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, is_full ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(text);
    return out == INVALID_HANDLE_VALUE ? NULL : out;
}

// Adds an argument the way that programs take their command line apart.
static void add_argument(Bytes *line, const char *a) {
    size_t slashes = 0;
    if (line->n) gestor_add(line, " ", 1);
    gestor_add(line, "\"", 1);
    for (; *a; a++) {
        if (*a == '"') while (slashes-- + 1) gestor_add(line, "\\", 1);
        slashes = *a == '\\' ? slashes + 1 : 0;
        gestor_add(line, a, 1);
    }
    while (slashes--) gestor_add(line, "\\", 1);
    gestor_add(line, "\"", 1);
}

static HANDLE new_job(void) {
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {.BasicLimitInformation = {.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE}};
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    return job;
}

static bool start(WCHAR *program, WCHAR *line, HANDLE job, HANDLE pipes[3], PROCESS_INFORMATION *out) {
    STARTUPINFOEXW info = {.StartupInfo = {.cb = sizeof info, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = pipes[0], .hStdOutput = pipes[1], .hStdError = pipes[2]}};
    uint8_t room[256];
    SIZE_T size = sizeof room;
    info.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)room;
    if (!InitializeProcThreadAttributeList(info.lpAttributeList, 2, 0, &size)) return false;
    // Only the three pipes are passed on, and it is in the job from its first instruction.
    bool ok = UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pipes, 3 * sizeof *pipes, NULL, NULL) &&
              UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof job, NULL, NULL) &&
              CreateProcessW(program, line, NULL, NULL, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &info.StartupInfo, out);
    DeleteProcThreadAttributeList(info.lpAttributeList);
    return ok;
}

static bool reads(Child *c, LPTHREAD_START_ROUTINE reader) {
    atomic_fetch_add(&c->refs, 1);
    HANDLE thread = CreateThread(NULL, STACK, reader, c, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (thread) return CloseHandle(thread), true;
    let_go(c);
    return false;
}

uint64_t gestor_child_start(const uint8_t *argv, size_t len, const uint8_t *log, size_t logLen) {
    Child *c = calloc(1, sizeof *c);
    if (!c || !len) { free(c); return 0; }
    atomic_store(&c->refs, 1);
    c->lock = (SRWLOCK)SRWLOCK_INIT;
    c->last = &c->first;
    Bytes line = {0};
    for (size_t i = 0; i < len; i += strlen((const char *)argv + i) + 1) add_argument(&line, (const char *)argv + i);
    WCHAR *program = gestor_path(argv, strlen((const char *)argv)), *text = gestor_wide(line.bytes, line.n);
    free(line.bytes);
    HANDLE theirs[3] = {0};
    PROCESS_INFORMATION started = {0};
    bool ok = program && text && (c->job = new_job()) && CreatePipe(&theirs[0], &c->input, NULL, 65536) && CreatePipe(&c->output, &theirs[1], NULL, 65536) && CreatePipe(&c->errors, &theirs[2], NULL, 4096);
    for (int i = 0; i < 3 && ok; i++) SetHandleInformation(theirs[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    ok = ok && start(program, text, c->job, theirs, &started);
    for (int i = 0; i < 3; i++) if (theirs[i]) CloseHandle(theirs[i]);
    free(program);
    free(text);
    if (started.hThread) CloseHandle(started.hThread);
    c->process = started.hProcess;
    c->pid = started.dwProcessId;
    if (!ok) { let_go(c); return 0; }
    c->log = open_log(log, logLen);
    // A program that does not read cannot make this one wait.
    SetNamedPipeHandleState(c->input, &(DWORD){PIPE_NOWAIT}, NULL, NULL);
    if (!reads(c, read_output) || !reads(c, read_errors)) { TerminateJobObject(c->job, 1); let_go(c); return 0; }
    atomic_fetch_add(&c->refs, 1);
    if (!RegisterWaitForSingleObject(&c->wait, c->process, on_end, c, INFINITE, WT_EXECUTEONLYONCE)) let_go(c);
    c->id = ++G_last;
    c->next = G_children;
    G_children = c;
    return c->id;
}

void gestor_child_send(uint64_t child, const uint8_t *text, size_t len) {
    Child *c = child_of(child);
    if (!c || !c->input) return;
    for (int tries = 0; len && tries < 100;) {
        DWORD n = 0;
        // What does not fit is not written at all, so the pieces are small.
        if (!WriteFile(c->input, text, (DWORD)MIN(len, 4096), &n, NULL)) return;
        text += n;
        len -= n;
        tries = n ? 0 : tries + 1;
        if (!n) Sleep(5);
    }
}

// The size of the next line, or -1.
int64_t gestor_child_line(uint64_t child) {
    Child *c = child_of(child);
    if (!c) return -1;
    AcquireSRWLockShared(&c->lock);
    int64_t n = c->first ? (int64_t)c->first->n : -1;
    ReleaseSRWLockShared(&c->lock);
    return n;
}

void gestor_child_take(uint64_t child, uint8_t *out, size_t len) {
    Child *c = child_of(child);
    if (!c) return;
    AcquireSRWLockExclusive(&c->lock);
    Line *l = c->first;
    if (l) {
        c->first = l->next;
        if (!c->first) c->last = &c->first;
    }
    ReleaseSRWLockExclusive(&c->lock);
    if (l && len) memcpy(out, l->text, MIN(len, l->n));
    free(l);
}

static bool has_exited(const Child *c) { return WaitForSingleObject(c->process, 0) == WAIT_OBJECT_0; }

// -1 while it runs or has output left to read; then its exit code.
int32_t gestor_child_ended(uint64_t child) {
    Child *c = child_of(child);
    if (!c) return 0;
    if (!has_exited(c)) return -1;
    AcquireSRWLockShared(&c->lock);
    bool is_read = c->out_closed && c->err_closed && !c->first;
    ReleaseSRWLockShared(&c->lock);
    DWORD code = 1;
    if (!is_read) return -1;
    GetExitCodeProcess(c->process, &code);
    // The codes of a crash do not fit; any of them is a failure.
    return code > 255 ? 255 : (int32_t)code;
}

uint64_t gestor_child_errors(uint64_t child, uint8_t *out, size_t cap) {
    Child *c = child_of(child);
    if (!c) return 0;
    AcquireSRWLockShared(&c->lock);
    size_t n = MIN(c->err.n, cap);
    if (n) memcpy(out, c->err.bytes, n);
    ReleaseSRWLockShared(&c->lock);
    return n;
}

int32_t gestor_child_pid(uint64_t child) {
    Child *c = child_of(child);
    return c ? (int32_t)c->pid : 0;
}

// What the Task Manager shows: the memory in use that belongs to one process alone.
static uint64_t memory_of(DWORD pid) {
    typedef struct { PROCESS_MEMORY_COUNTERS_EX old; SIZE_T private_in_use; ULONG64 shared; } Counters;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    Counters m = {0};
    uint64_t out = 0;
    if (!process) return 0;
    if (K32GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m)) out = m.private_in_use;
    // Before Windows 10 22H2 it does not say.
    else if (K32GetProcessMemoryInfo(process, (PROCESS_MEMORY_COUNTERS *)&m.old, sizeof m.old)) out = MIN(m.old.WorkingSetSize, m.old.PrivateUsage);
    CloseHandle(process);
    return out;
}

// Of the program and everything that it started, such as the browser of a page.
uint64_t gestor_child_memory(uint64_t child) {
    Child *c = child_of(child);
    union { JOBOBJECT_BASIC_PROCESS_ID_LIST list; uint8_t room[sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 63 * sizeof(ULONG_PTR)]; } all = {0};
    uint64_t total = 0;
    if (!c || has_exited(c) || (!QueryInformationJobObject(c->job, JobObjectBasicProcessIdList, &all, sizeof all, NULL) && GetLastError() != ERROR_MORE_DATA)) return 0;
    for (DWORD i = 0; i < all.list.NumberOfProcessIdsInList; i++) total += memory_of((DWORD)all.list.ProcessIdList[i]);
    return total;
}

// The end of its input asks it to end. A moment later there is no choice.
void gestor_child_stop(uint64_t child) {
    Child **at = &G_children;
    while (*at && (*at)->id != child) at = &(*at)->next;
    Child *c = *at;
    if (!c) return;
    *at = c->next;
    CloseHandle(c->input);
    c->input = NULL;
    if (!RegisterWaitForSingleObject(&c->grace, c->process, on_grace, c, GRACE_MS, WT_EXECUTEONLYONCE)) on_grace(c, TRUE);
}

// Ends everything and waits for it, at most `seconds`; the jobs end what is left with this program.
void gestor_children_stop_all(double seconds) {
    HANDLE all[MAXIMUM_WAIT_OBJECTS];
    DWORD n = 0;
    while (G_children) {
        if (n < MAXIMUM_WAIT_OBJECTS && DuplicateHandle(GetCurrentProcess(), G_children->process, GetCurrentProcess(), &all[n], 0, FALSE, DUPLICATE_SAME_ACCESS)) n++;
        gestor_child_stop(G_children->id);
    }
    if (n) WaitForMultipleObjects(n, all, TRUE, (DWORD)(MAX(seconds, 0) * 1000));
    for (DWORD i = 0; i < n; i++) CloseHandle(all[i]);
}
