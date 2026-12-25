// JavaScriptCore bridge. The scripts of a scene run in a second process of this same executable, so
// that a script that never ends, eats the memory or crashes the engine can be stopped for real:
// JavaScriptCore has no public limit of time or memory. This file moves text between both processes
// and reports what the second one is doing; every decision is made in Blood.
#include <JavaScriptCore/JavaScriptCore.h>
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { WORKER_SOCKET = 3, WORKER_BOARD = 4 };
// A request of this length asks for a garbage collection.
#define COLLECT UINT32_MAX
#define WORKER_ENV "GUION_WORKER"
// QuickJS had 512 KiB; the frames of JavaScriptCore and its parser are larger.
#define WORKER_STACK (1024 * 1024)

// Memory that both processes see: what the scripts are doing, and what they have to stop.
typedef struct {
    _Atomic int32_t script;  // number of the script that runs, or -1
    _Atomic int32_t turn;    // changes whenever a script starts to run
    _Atomic int32_t stop;    // the turn that has to end
    _Atomic int32_t hog;     // the script that took the most memory in a command of this request
    _Atomic uint64_t took;   // how much it took
    _Atomic uint64_t before; // memory of the process when the last command started
} GuionBoard;
// The second process ends by itself with this much memory, if a host without a turn to look has not
// ended it with half of it. It looks after every slice of processor that it uses.
#define WORKER_MEMORY (512ull * 1024 * 1024)
#define WORKER_SLICE_US 20000

// ---- the second process ------------------------------------------------------------------------

static bool read_all(int fd, void *out, size_t n) {
    for (uint8_t *p = out; n;) {
        ssize_t got = read(fd, p, n);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        p += got;
        n -= (size_t)got;
    }
    return true;
}

static bool write_all(int fd, const void *data, size_t n) {
    for (const uint8_t *p = data; n;) {
        ssize_t put = write(fd, p, n);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) return false;
        p += put;
        n -= (size_t)put;
    }
    return true;
}

// Replies start with their length and a byte: 1 if the text is an error.
static void reply(JSContextRef ctx, JSValueRef value, bool failed) {
    char *text = NULL;
    size_t n = 0;
    JSStringRef s = value ? JSValueToStringCopy(ctx, value, NULL) : NULL;
    if (s) {
        size_t cap = JSStringGetMaximumUTF8CStringSize(s);
        text = malloc(cap);
        if (!text) _exit(1);
        n = JSStringGetUTF8CString(s, text, cap);
        if (n) n--;
        JSStringRelease(s);
    }
    if (n > UINT32_MAX - 1) _exit(1);
    uint8_t head[5];
    uint32_t size = (uint32_t)n;
    memcpy(head, &size, 4);
    head[4] = failed;
    if (!write_all(WORKER_SOCKET, head, sizeof head) || !write_all(WORKER_SOCKET, text, n)) _exit(0);
    free(text);
}

static uint64_t footprint(void) {
    struct rusage_info_v2 use;
    return proc_pid_rusage(getpid(), RUSAGE_INFO_V2, (rusage_info_t *)&use) ? 0 : use.ri_phys_footprint;
}

// The same for much less time, but a signal cannot ask for it.
static uint64_t memory(void) {
    task_vm_info_data_t info = {0};
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &n);
    return info.phys_footprint;
}

static void look_at_memory(int signal) {
    (void)signal;
    int kept = errno;
    if (footprint() > WORKER_MEMORY) _exit(1);
    errno = kept;
}

// Runs the next command, and notes the memory that its script takes.
static JSValueRef next(JSContextRef ctx, JSObjectRef run, GuionBoard *board, const JSValueRef *arg, JSValueRef *error) {
    JSValueRef value = JSObjectCallAsFunction(ctx, run, NULL, arg ? 1 : 0, arg, error);
    uint64_t before = atomic_load(&board->before), after = memory();
    if (after > before && after - before > atomic_load(&board->took)) {
        atomic_store(&board->took, after - before);
        atomic_store(&board->hog, atomic_load(&board->script));
    }
    atomic_store(&board->before, after);
    return value;
}

static void *serve(void *shared) {
    GuionBoard *board = shared;
    JSGlobalContextRef ctx = JSGlobalContextCreate(NULL);
    JSObjectRef run = NULL;
    for (int idle = 0;;) {
        // JavaScriptCore collects garbage in timers of the run loop, which gets some turns after the
        // last frame. Then this process sleeps.
        struct pollfd p = {.fd = WORKER_SOCKET, .events = POLLIN};
        int ready = poll(&p, 1, idle < 5 ? 1000 : -1);
        if (ready == 0) {
            idle++;
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, false);
            continue;
        }
        uint32_t n;
        if (!read_all(WORKER_SOCKET, &n, sizeof n)) _exit(0);
        idle = 0;
        if (n == COLLECT) {
            JSGarbageCollect(ctx);
            continue;
        }
        char *text = malloc((size_t)n + 1);
        if (!text || !read_all(WORKER_SOCKET, text, n)) _exit(0);
        text[n] = 0;
        JSStringRef s = JSStringCreateWithUTF8CString(text);
        free(text);
        JSValueRef error = NULL, value = NULL;
        if (!run) {
            // The first request is the preamble: a function that takes the board.
            JSValueRef make = JSEvaluateScript(ctx, s, NULL, NULL, 1, &error);
            JSValueRef arg = error ? NULL
                : JSObjectMakeTypedArrayWithBytesNoCopy(ctx, kJSTypedArrayTypeInt32Array, board, sizeof(GuionBoard), NULL, NULL, &error);
            JSObjectRef f = error ? NULL : JSValueToObject(ctx, make, &error);
            value = error ? NULL : JSObjectCallAsFunction(ctx, f, NULL, 1, &arg, &error);
            run = error ? NULL : JSValueToObject(ctx, value, &error);
            if (run) JSValueProtect(ctx, run);
            value = NULL;
        } else {
            JSValueRef arg = JSValueMakeString(ctx, s);
            atomic_store(&board->hog, -1);
            atomic_store(&board->took, 0);
            atomic_store(&board->before, memory());
            value = next(ctx, run, board, &arg, &error);
            // It returns `true` between commands: promises settle there, on the account of the
            // script that made them.
            while (!error && JSValueIsBoolean(ctx, value)) value = next(ctx, run, board, NULL, &error);
        }
        JSStringRelease(s);
        reply(ctx, error ? error : value, error != NULL);
    }
    return NULL;
}

// What the second process may do: read itself, the data of dates and languages, and nothing else.
// `sandbox_init` kills the programs that are built with the SDK of macOS 27, so `sandbox-exec` does it.
static const char SANDBOX[] =
    "(version 1)(deny default)(allow process-exec (literal (param \"EXE\")))(allow sysctl-read)"
    "(allow file-read* (literal (param \"EXE\")) (literal \"/\") (subpath \"/usr/share/icu\")"
    " (subpath \"/private/var/db/timezone\") (literal \"/etc\") (literal \"/private/etc/localtime\"))";
// Libraries out of the system that the executable can load. Only development builds have any.
enum { MAX_LIBRARIES = 32 };

// Turns a copy of this executable that `guion_start` launched into the second process, before
// `main` starts.
__attribute__((constructor)) static void guion_worker(void) {
    if (!getenv(WORKER_ENV)) return;
    struct stat st;
    if (fstat(WORKER_SOCKET, &st) || !S_ISSOCK(st.st_mode)) _exit(1);
    void *board = mmap(NULL, sizeof(GuionBoard), PROT_READ | PROT_WRITE, MAP_SHARED, WORKER_BOARD, 0);
    if (board == MAP_FAILED) _exit(1);
    close(WORKER_BOARD);
    signal(SIGPIPE, SIG_IGN);
    struct sigaction look = {.sa_handler = look_at_memory, .sa_flags = SA_RESTART};
    struct itimerval slice = {{0, WORKER_SLICE_US}, {0, WORKER_SLICE_US}};
    if (!footprint() || sigaction(SIGVTALRM, &look, NULL) || setitimer(ITIMER_VIRTUAL, &slice, NULL)) _exit(1);
    // No script runs out of the sandbox.
    if (open("/private/etc/passwd", O_RDONLY) >= 0) _exit(1);
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, WORKER_STACK);
    if (pthread_create(&thread, &attr, serve, board)) _exit(1);
    // Nobody stops a script when the host is gone, however it ended.
    pid_t host = getppid();
    int queue = kqueue();
    struct kevent end;
    EV_SET(&end, host, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, NULL);
    if (queue < 0 || kevent(queue, &end, 1, NULL, 0, NULL) || getppid() != host) _exit(1);
    while (kevent(queue, NULL, 0, &end, 1, NULL) < 0 && errno == EINTR) {}
    _exit(0);
}

// ---- the process of the host -------------------------------------------------------------------

typedef struct {
    pid_t pid;
    int fd;
    GuionBoard *board;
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
    if (h->pid > 0) {
        kill(h->pid, SIGKILL);
        while (waitpid(h->pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (h->fd >= 0) close(h->fd);
    if (h->board) munmap(h->board, sizeof(GuionBoard));
    free(h->body);
    free(h);
}

static int shared_board(GuionHost *h) {
    char name[32];
    snprintf(name, sizeof name, "/guion.%d.%x", getpid(), arc4random());
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return -1;
    shm_unlink(name);
    if (ftruncate(fd, sizeof(GuionBoard)) == 0) {
        void *board = mmap(NULL, sizeof(GuionBoard), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (board != MAP_FAILED) {
            h->board = board;
            atomic_store(&h->board->script, -1);
            return fd;
        }
    }
    close(fd);
    return -1;
}

uint64_t guion_start(int32_t *code) {
    GuionHost *h = calloc(1, sizeof *h);
    if (!h) { *code = ENOMEM; return 0; }
    h->fd = -1;
    int board = shared_board(h), pair[2] = {-1, -1};
    if (board < 0 || socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) {
        *code = errno;
        if (board >= 0) close(board);
        free_host(h);
        return 0;
    }
    h->fd = pair[0];
    int on = 1, size = 256 * 1024;
    fcntl(h->fd, F_SETFD, FD_CLOEXEC);
    fcntl(h->fd, F_SETFL, O_NONBLOCK);
    setsockopt(h->fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    for (int i = 0; i < 2; i++) setsockopt(pair[i], SOL_SOCKET, SO_SNDBUF, &size, sizeof size);

    // The rules of a sandbox are about paths without links.
    char path[PATH_MAX], real[PATH_MAX], exe[PATH_MAX + 4];
    uint32_t cap = sizeof path;
    *code = _NSGetExecutablePath(path, &cap) ? ENAMETOOLONG : realpath(path, real) ? 0 : errno;
    if (!*code) snprintf(exe, sizeof exe, "EXE=%s", real);
    // Only the time zone matters to a script. Nothing else of this process reaches the other one.
    char zone[256] = "TZ=";
    const char *tz = getenv("TZ");
    if (tz) strlcat(zone, tz, sizeof zone);
    char *argv[MAX_LIBRARIES * 2 + 8], *libraries[MAX_LIBRARIES];
    char profile[sizeof SANDBOX + MAX_LIBRARIES * 64];
    strlcpy(profile, SANDBOX, sizeof profile);
    int args = 0, count = 0;
    argv[args++] = "sandbox-exec";
    argv[args++] = "-D";
    argv[args++] = exe;
    for (uint32_t i = 1; i < _dyld_image_count() && count < MAX_LIBRARIES; i++) {
        const char *image = _dyld_get_image_name(i);
        if (!image || _dyld_shared_cache_contains_path(image)) continue;
        char *file = realpath(image, NULL), rule[64];
        if (!file) continue;
        int made = asprintf(&libraries[count], "LIB%d=%s", count, file);
        free(file);
        if (made < 0) break;
        snprintf(rule, sizeof rule, "(allow file-read* (literal (param \"LIB%d\")))", count);
        strlcat(profile, rule, sizeof profile);
        argv[args++] = "-D";
        argv[args++] = libraries[count++];
    }
    argv[args++] = "-p";
    argv[args++] = profile;
    argv[args++] = real;
    argv[args++] = "guion";
    argv[args] = NULL;
    // With its own allocator, JavaScriptCore keeps a thread that wakes up 150 times per second.
    char *env[] = {WORKER_ENV "=1", "Malloc=1", tz ? zone : NULL, NULL};
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&files);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &all);
    for (int fd = 0; fd < 3; fd++) posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_RDWR, 0);
    // Out of the way of the numbers they get in the other process.
    int far_socket = fcntl(pair[1], F_DUPFD_CLOEXEC, 10), far_board = fcntl(board, F_DUPFD_CLOEXEC, 10);
    posix_spawn_file_actions_adddup2(&files, far_socket, WORKER_SOCKET);
    posix_spawn_file_actions_adddup2(&files, far_board, WORKER_BOARD);
    if (!*code) *code = posix_spawn(&h->pid, "/usr/bin/sandbox-exec", &files, &attr, argv, env);
    if (*code) h->pid = 0;
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    while (count) free(libraries[--count]);
    close(far_socket);
    close(far_board);
    close(pair[1]);
    close(board);
    if (*code) { free_host(h); return 0; }
    return (uint64_t)h;
}

static double now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

enum { SEND_MS = 30000 };

static bool put(GuionHost *h, const void *data, size_t n) {
    for (const uint8_t *p = data; n;) {
        ssize_t sent = write(h->fd, p, n);
        if (sent > 0) { p += sent; n -= (size_t)sent; continue; }
        if (sent < 0 && errno == EINTR) continue;
        if (sent == 0 || errno != EAGAIN) return false;
        struct pollfd w = {.fd = h->fd, .events = POLLOUT};
        // The other process may still be starting. If it ended, this does not wait.
        if (poll(&w, 1, SEND_MS) == 0) return false;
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
        ssize_t n = read(h->fd, to, want);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return false;
        if (n <= 0) { s->flags |= 4; return false; }
        h->got += (size_t)n;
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
    struct pollfd p = {.fd = h->fd, .events = POLLIN};
    double end = now() + ms / 1000.0;
    for (;;) {
        double left = (end - now()) * 1000;
        if (poll(&p, 1, left > 0 ? (int)(left + 0.999) : 0) <= 0) break;
        while (take(h, max, s)) {}
        if (s->flags || left <= 0) break;
    }
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    struct rusage_info_v2 use;
    if (proc_pid_rusage(h->pid, RUSAGE_INFO_V2, (rusage_info_t *)&use) == 0) {
        s->cpu = (double)(use.ri_user_time + use.ri_system_time) * base.numer / base.denom / 1e9;
        s->footprint = use.ri_phys_footprint;
    }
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
