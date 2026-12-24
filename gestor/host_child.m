// Programs that this one runs and talks to in lines.
#import "host.h"
#import <libproc.h>
#import <poll.h>
#import <signal.h>
#import <spawn.h>
#import <sys/wait.h>

extern char **environ;

// A line longer than this ends the program that writes it: nobody sends one on purpose.
static const NSUInteger maxLine = 33554432;
static const NSUInteger keptErrors = 4096;

@interface GestorChild : NSObject {
  @public
    pid_t pid;
    int input;
    int status;
    BOOL exited, outClosed, errClosed, forgotten;
    NSMutableData *out, *err;
    NSMutableArray<NSData *> *lines;
    dispatch_source_t outSource, errSource, exitSource;
    NSFileHandle *log;
}
@end
@implementation GestorChild
@end

static NSMutableDictionary<NSNumber *, GestorChild *> *children;
static uint64_t lastChild;

static void closeSource(dispatch_source_t s) {
    if (s) dispatch_source_cancel(s);
}

static void readOutput(GestorChild *c, int fd) {
    uint8_t buffer[65536];
    ssize_t n = read(fd, buffer, sizeof buffer);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
        c->outClosed = YES;
        closeSource(c->outSource);
        gestor_wake();
        return;
    }
    const uint8_t *from = buffer, *end = buffer + n;
    for (const uint8_t *at; (at = memchr(from, '\n', end - from)); from = at + 1) {
        [c->out appendBytes:from length:at - from];
        [c->lines addObject:c->out];
        c->out = [NSMutableData data];
    }
    [c->out appendBytes:from length:end - from];
    if (c->out.length > maxLine) kill(c->pid, SIGKILL);
    if (c->lines.count) gestor_wake();
}

static void readErrors(GestorChild *c, int fd) {
    uint8_t buffer[8192];
    ssize_t n = read(fd, buffer, sizeof buffer);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
        c->errClosed = YES;
        closeSource(c->errSource);
        gestor_wake();
        return;
    }
    [c->err appendBytes:buffer length:n];
    if (c->err.length > keptErrors) [c->err replaceBytesInRange:NSMakeRange(0, c->err.length - keptErrors) withBytes:NULL length:0];
    [c->log writeData:[NSData dataWithBytes:buffer length:n] error:nil];
}

static dispatch_source_t watch(int fd, void (^read)(void)) {
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, fd, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(s, read);
    dispatch_source_set_cancel_handler(s, ^{ close(fd); });
    dispatch_resume(s);
    return s;
}

static NSFileHandle *openLog(NSString *path) {
    if (!path.length) return nil;
    // It starts over at a megabyte.
    struct stat st;
    int flags = O_WRONLY | O_CREAT | O_CLOEXEC | (stat(path.fileSystemRepresentation, &st) == 0 && st.st_size > 1048576 ? O_TRUNC : O_APPEND);
    int fd = open(path.fileSystemRepresentation, flags, 0600);
    return fd < 0 ? nil : [[NSFileHandle alloc] initWithFileDescriptor:fd closeOnDealloc:YES];
}

uint64_t gestor_child_start(const uint8_t *argv, size_t len, const uint8_t *log, size_t logLen) {
    @autoreleasepool {
        if (!children) {
            children = [NSMutableDictionary dictionary];
            // Writing to a program that has just ended must not end this one.
            signal(SIGPIPE, SIG_IGN);
        }
        NSArray<NSString *> *args = gestor_parts(argv, len);
        if (!args.count) return 0;
        int in[2], out[2], err[2];
        if (pipe(in)) return 0;
        if (pipe(out)) {
            close(in[0]), close(in[1]);
            return 0;
        }
        if (pipe(err)) {
            close(in[0]), close(in[1]), close(out[0]), close(out[1]);
            return 0;
        }
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_adddup2(&files, in[0], 0);
        posix_spawn_file_actions_adddup2(&files, out[1], 1);
        posix_spawn_file_actions_adddup2(&files, err[1], 2);
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        sigset_t none, all;
        sigemptyset(&none);
        sigfillset(&all);
        posix_spawnattr_setsigmask(&attr, &none);
        posix_spawnattr_setsigdefault(&attr, &all);
        // Only the three pipes are passed on.
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
        const char **raw = calloc(args.count + 1, sizeof *raw);
        for (NSUInteger i = 0; i < args.count; i++) raw[i] = args[i].UTF8String;
        pid_t pid = 0;
        int failed = posix_spawn(&pid, raw[0], &files, &attr, (char *const *)raw, environ);
        free(raw);
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&files);
        close(in[0]), close(out[1]), close(err[1]);
        if (failed) {
            close(in[1]), close(out[0]), close(err[0]);
            return 0;
        }
        GestorChild *c = [GestorChild new];
        c->pid = pid;
        c->input = in[1];
        fcntl(c->input, F_SETFD, FD_CLOEXEC);
        fcntl(c->input, F_SETFL, O_NONBLOCK);
        c->out = [NSMutableData data];
        c->err = [NSMutableData data];
        c->lines = [NSMutableArray array];
        c->log = openLog(gestor_text(log, logLen));
        int outFd = out[0], errFd = err[0];
        c->outSource = watch(outFd, ^{ readOutput(c, outFd); });
        c->errSource = watch(errFd, ^{ readErrors(c, errFd); });
        uint64_t id = ++lastChild;
        c->exitSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, pid, DISPATCH_PROC_EXIT, dispatch_get_main_queue());
        dispatch_source_set_event_handler(c->exitSource, ^{
            if (waitpid(pid, &c->status, WNOHANG) != pid) return;
            c->exited = YES;
            closeSource(c->exitSource);
            if (c->input >= 0) close(c->input);
            c->input = -1;
            if (c->forgotten) [children removeObjectForKey:@(id)];
            gestor_wake();
        });
        dispatch_resume(c->exitSource);
        children[@(id)] = c;
        return id;
    }
}

void gestor_child_send(uint64_t child, const uint8_t *text, size_t len) {
    GestorChild *c = children[@(child)];
    if (!c || c->input < 0) return;
    while (len) {
        ssize_t n = write(c->input, text, len);
        if (n > 0) {
            text += n;
            len -= (size_t)n;
        } else if (errno == EAGAIN) {
            // A program that does not read cannot make this one wait.
            struct pollfd p = {c->input, POLLOUT, 0};
            if (poll(&p, 1, 500) <= 0) break;
        } else if (errno != EINTR) {
            break;
        }
    }
}

// The size of the next line, or -1.
int64_t gestor_child_line(uint64_t child) {
    GestorChild *c = children[@(child)];
    return c && c->lines.count ? (int64_t)c->lines[0].length : -1;
}

void gestor_child_take(uint64_t child, uint8_t *out, size_t len) {
    GestorChild *c = children[@(child)];
    if (!c || !c->lines.count) return;
    [c->lines[0] getBytes:out length:len];
    [c->lines removeObjectAtIndex:0];
}

// -1 while it runs or has output left to read; then its exit code, or 128 and the signal.
int32_t gestor_child_ended(uint64_t child) {
    GestorChild *c = children[@(child)];
    if (!c) return 0;
    if (!c->exited || !c->outClosed || !c->errClosed || c->lines.count) return -1;
    return WIFEXITED(c->status) ? WEXITSTATUS(c->status) : 128 + WTERMSIG(c->status);
}

uint64_t gestor_child_errors(uint64_t child, uint8_t *out, size_t cap) {
    GestorChild *c = children[@(child)];
    size_t n = MIN(c ? c->err.length : 0, cap);
    if (n) memcpy(out, c->err.bytes, n);
    return n;
}

int32_t gestor_child_pid(uint64_t child) {
    GestorChild *c = children[@(child)];
    return c ? c->pid : 0;
}

// The footprint of `pid` and of the processes it started, such as the one that runs scripts.
static uint64_t footprint(pid_t pid, int depth) {
    struct rusage_info_v2 info;
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&info) != 0) return 0;
    uint64_t total = info.ri_phys_footprint;
    pid_t below[32];
    int n = depth ? proc_listchildpids(pid, below, sizeof below) : 0;
    for (int i = 0; i < n && i < 32; i++) total += footprint(below[i], depth - 1);
    return total;
}

uint64_t gestor_child_memory(uint64_t child) {
    GestorChild *c = children[@(child)];
    return !c || c->exited ? 0 : footprint(c->pid, 3);
}

void gestor_child_stop(uint64_t child) {
    GestorChild *c = children[@(child)];
    if (!c || c->forgotten) return;
    c->forgotten = YES;
    closeSource(c->outSource);
    closeSource(c->errSource);
    if (c->exited) {
        [children removeObjectForKey:@(child)];
        return;
    }
    if (c->input >= 0) close(c->input);
    c->input = -1;
    kill(c->pid, SIGTERM);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        // Still in the list, so the number was not given to another program.
        if (children[@(child)] == c && !c->exited) kill(c->pid, SIGKILL);
    });
}

// Ends everything and waits for it, at most `seconds`; then kills what is left.
void gestor_children_stop_all(double seconds) {
    @autoreleasepool {
        for (NSNumber *k in children.allKeys) gestor_child_stop(k.unsignedLongLongValue);
        NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
        while (children.count && until.timeIntervalSinceNow > 0) [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
        for (GestorChild *c in children.allValues) kill(c->pid, SIGKILL);
    }
}
