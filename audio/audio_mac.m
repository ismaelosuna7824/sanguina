// Core Audio and process bridge. It starts work, keeps slow calls off the caller's
// thread and reports raw data; what to listen to, ask or play is decided in Blood.
// Every `audio_*` function is called from one thread.
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <libproc.h>
#include <os/lock.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <sys/wait.h>
#include <time.h>

static NSMutableDictionary<NSNumber *, id> *G_objects;
static uint64_t G_last;

static uint64_t keep(id object) {
    if (!G_objects) G_objects = [NSMutableDictionary new];
    G_objects[@(++G_last)] = object;
    return G_last;
}

static id find(uint64_t handle, Class cls) {
    id o = G_objects[@(handle)];
    return [o isKindOfClass:cls] ? o : nil;
}

static double seconds(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

static NSString *text(const uint8_t *s, size_t n) {
    return [[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding];
}

static dispatch_queue_t serial(const char *name, qos_class_t qos) {
    return dispatch_queue_create(name, dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, qos, 0));
}

double audio_now(void) { return seconds(); }

void audio_wait(double time) {
    @autoreleasepool { [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:time]]; }
}

// ---- processes -------------------------------------------------------------------------------

typedef struct { uint32_t object; int32_t pid; } AudioProcess;
typedef struct { uint32_t own, output, count, pad; } AudioScan;
enum { MAX_PROCESSES = 512 };

static os_unfair_lock G_scan_lock = OS_UNFAIR_LOCK_INIT;
static AudioScan G_scan;
static AudioProcess G_running[MAX_PROCESSES];
static uint64_t G_scan_done, G_scan_asked;

static BOOL get(AudioObjectID o, AudioObjectPropertySelector sel, UInt32 qn, const void *q, UInt32 *n, void *out) {
    AudioObjectPropertyAddress a = {sel, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    return AudioObjectGetPropertyData(o, &a, qn, q, n, out) == noErr;
}

static BOOL get_word(AudioObjectID o, AudioObjectPropertySelector sel, void *out) {
    UInt32 n = 4;
    return get(o, sel, 0, NULL, &n, out) && n == 4;
}

static void scan(uint64_t number) {
    static AudioObjectID ids[MAX_PROCESSES];
    static AudioProcess running[MAX_PROCESSES];
    AudioScan s = {0};
    UInt32 bytes = sizeof ids;
    if (!get(kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList, 0, NULL, &bytes, ids)) bytes = 0;
    pid_t own = getpid();
    for (UInt32 i = 0; i < bytes / sizeof *ids; i++) {
        UInt32 on = 0;
        pid_t pid = 0;
        if (!get_word(ids[i], kAudioProcessPropertyIsRunningOutput, &on) || on != 1) continue;
        if (!get_word(ids[i], kAudioProcessPropertyPID, &pid)) continue;
        running[s.count++] = (AudioProcess){ids[i], pid};
    }
    UInt32 n = sizeof s.own;
    get(kAudioObjectSystemObject, kAudioHardwarePropertyTranslatePIDToProcessObject, sizeof own, &own, &n, &s.own);
    get_word(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, &s.output);
    os_unfair_lock_lock(&G_scan_lock);
    G_scan = s;
    memcpy(G_running, running, s.count * sizeof *running);
    G_scan_done = number;
    os_unfair_lock_unlock(&G_scan_lock);
}

// Returns the number of the scan that will answer; one already in progress is shared.
uint64_t audio_scan(void) {
    static dispatch_queue_t queue;
    if (!queue) queue = serial("audio.scan", QOS_CLASS_UTILITY);
    os_unfair_lock_lock(&G_scan_lock);
    BOOL busy = G_scan_asked != G_scan_done;
    os_unfair_lock_unlock(&G_scan_lock);
    if (busy) return G_scan_asked;
    uint64_t number = ++G_scan_asked;
    dispatch_async(queue, ^{ scan(number); });
    return number;
}

// The processes with output running, once scan `number` has finished.
int32_t audio_scanned(uint64_t number, AudioScan *out, AudioProcess *list, size_t cap) {
    os_unfair_lock_lock(&G_scan_lock);
    BOOL ready = G_scan_done >= number;
    if (ready) {
        *out = G_scan;
        if (out->count > cap) out->count = (uint32_t)cap;
        memcpy(list, G_running, out->count * sizeof *list);
    }
    os_unfair_lock_unlock(&G_scan_lock);
    return ready;
}

int32_t audio_own_pid(void) { return getpid(); }

size_t audio_process_path(int32_t pid, uint8_t *out, size_t cap) {
    int n = proc_pidpath(pid, out, (uint32_t)MIN(cap, (size_t)PROC_PIDPATHINFO_MAXSIZE));
    return n > 0 ? (size_t)n : 0;
}

size_t audio_bundle_id(const uint8_t *path, size_t n, uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSString *p = text(path, n);
        NSData *ident = [(p ? [NSBundle bundleWithPath:p] : nil).bundleIdentifier dataUsingEncoding:NSUTF8StringEncoding];
        if (!ident || ident.length > cap) return 0;
        [ident getBytes:out length:cap];
        return ident.length;
    }
}

// Names of the running processes, each ended by a zero byte.
size_t audio_process_names(uint8_t *out, size_t cap) {
    int count = proc_listallpids(NULL, 0);
    if (count <= 0) return 0;
    count += 64;
    pid_t *pids = calloc((size_t)count, sizeof *pids);
    if (!pids) return 0;
    count = MIN(count, proc_listallpids(pids, count * (int)sizeof *pids));
    size_t used = 0;
    for (int i = 0; i < count; i++) {
        char name[2 * MAXCOMLEN + 1];
        int n = pids[i] > 0 ? proc_name(pids[i], name, sizeof name) : 0;
        if (n <= 0 || used + (size_t)n + 1 > cap) continue;
        memcpy(out + used, name, (size_t)n);
        used += (size_t)n;
        out[used++] = 0;
    }
    free(pids);
    return used;
}

// ---- process taps ----------------------------------------------------------------------------

// Interleaved samples kept between two reads: eight analysis windows.
enum { MAX_PENDING = 2048 * 8 };
enum { TAP_OPENING, TAP_RUNNING, TAP_FAILED };
enum { STEP_SYSTEM = 1, STEP_TAP, STEP_FORMAT, STEP_DEVICE, STEP_PROC, STEP_START };

typedef struct { int32_t state, step, code; uint32_t rate; } AudioTapState;
typedef struct { os_unfair_lock lock; uint32_t used; float samples[MAX_PENDING]; } Pending;

@interface AudioTap : NSObject {
@public
    os_unfair_lock lock;  // guards `info`
    AudioTapState info;
    Pending *pending;
    AudioObjectID tap, device;
    AudioDeviceIOProcID proc;
}
@end
@implementation AudioTap
- (void)dealloc { free(pending); }
@end

static dispatch_queue_t tap_queue(void) {
    static dispatch_queue_t queue;
    if (!queue) queue = serial("audio.tap", QOS_CLASS_UTILITY);
    return queue;
}

// Runs on the realtime audio thread: never blocks or allocates.
static OSStatus on_input(AudioObjectID device, const AudioTimeStamp *now, const AudioBufferList *in, const AudioTimeStamp *in_time,
                         AudioBufferList *out, const AudioTimeStamp *out_time, void *client) {
    (void)device, (void)now, (void)in_time, (void)out, (void)out_time;
    Pending *p = client;
    if (in->mNumberBuffers == 0 || !os_unfair_lock_trylock(&p->lock)) return noErr;
    const AudioBuffer *b = in->mBuffers;
    if (p->used >= MAX_PENDING) p->used = 0;
    const float *l = b[0].mData;
    size_t n = l ? b[0].mDataByteSize / sizeof(float) : 0, step = b[0].mNumberChannels, room = (MAX_PENDING - p->used) / 2;
    const float *r = l;
    if (step >= 2) {
        r = l + 1;
        n /= step;
    } else {
        // One channel per buffer; mono is duplicated.
        step = 1;
        if (in->mNumberBuffers > 1) {
            r = b[1].mData;
            n = r ? MIN(n, b[1].mDataByteSize / sizeof(float)) : 0;
        }
    }
    float *to = p->samples + p->used;
    n = MIN(n, room);
    for (size_t i = 0; i < n; i++) {
        *to++ = l[i * step];
        *to++ = r[i * step];
    }
    p->used += (uint32_t)n * 2;
    os_unfair_lock_unlock(&p->lock);
    return noErr;
}

static void tap_report(AudioTap *t, int32_t state, int32_t step, int32_t code, uint32_t rate) {
    os_unfair_lock_lock(&t->lock);
    t->info = (AudioTapState){state, step, code, rate};
    os_unfair_lock_unlock(&t->lock);
}

static void tap_release(AudioTap *t) {
    if (t->proc) {
        AudioDeviceStop(t->device, t->proc);
        AudioDeviceDestroyIOProcID(t->device, t->proc);
    }
    if (t->device) AudioHardwareDestroyAggregateDevice(t->device);
    if (@available(macOS 14.2, *)) if (t->tap) AudioHardwareDestroyProcessTap(t->tap);
    t->proc = NULL;
    t->device = t->tap = 0;
}

static void tap_open(AudioTap *t, NSArray<NSNumber *> *ids, BOOL only) {
    if (@available(macOS 14.2, *)) {
        CATapDescription *d = only ? [[CATapDescription alloc] initStereoMixdownOfProcesses:ids]
                                   : [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:ids];
        d.UUID = NSUUID.UUID;
        d.privateTap = YES;
        AudioStreamBasicDescription f = {0};
        UInt32 n = sizeof f;
        int32_t step = STEP_TAP;
        OSStatus st = AudioHardwareCreateProcessTap(d, &t->tap);
        if (st == noErr) {
            step = STEP_FORMAT;
            if (!get(t->tap, kAudioTapPropertyFormat, 0, NULL, &n, &f) || !(f.mSampleRate > 0)) st = kAudioHardwareUnspecifiedError;
        }
        if (st == noErr) {
            step = STEP_DEVICE;
            NSDictionary *device = @{
                @kAudioAggregateDeviceUIDKey: NSUUID.UUID.UUIDString,
                @kAudioAggregateDeviceNameKey: @"fondo audio tap",
                @kAudioAggregateDeviceIsPrivateKey: @YES,
                @kAudioAggregateDeviceTapAutoStartKey: @YES,
                @kAudioAggregateDeviceTapListKey: @[@{@kAudioSubTapUIDKey: d.UUID.UUIDString}],
            };
            st = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)device, &t->device);
        }
        if (st == noErr) {
            step = STEP_PROC;
            st = AudioDeviceCreateIOProcID(t->device, on_input, t->pending, &t->proc);
        }
        if (st == noErr) {
            step = STEP_START;
            st = AudioDeviceStart(t->device, t->proc);
        }
        if (st != noErr) tap_release(t);
        tap_report(t, st == noErr ? TAP_RUNNING : TAP_FAILED, step, st, (uint32_t)f.mSampleRate);
    } else {
        tap_report(t, TAP_FAILED, STEP_SYSTEM, 0, 0);
    }
}

// Taps only the processes in `ids`, or everything but them.
uint64_t audio_tap_open(const uint32_t *ids, size_t n, int32_t only) {
    AudioTap *t = [AudioTap new];
    t->lock = OS_UNFAIR_LOCK_INIT;
    t->pending = calloc(1, sizeof *t->pending);
    if (!t->pending) return 0;
    t->pending->lock = OS_UNFAIR_LOCK_INIT;
    NSMutableArray<NSNumber *> *list = [NSMutableArray new];
    for (size_t i = 0; i < n; i++) [list addObject:@(ids[i])];
    dispatch_async(tap_queue(), ^{ @autoreleasepool { tap_open(t, list, only != 0); } });
    return keep(t);
}

void audio_tap_state(uint64_t handle, AudioTapState *out) {
    AudioTap *t = find(handle, AudioTap.class);
    if (!t) { *out = (AudioTapState){TAP_FAILED, 0, 0, 0}; return; }
    os_unfair_lock_lock(&t->lock);
    *out = t->info;
    os_unfair_lock_unlock(&t->lock);
}

// Moves the interleaved stereo samples received since the last call to `out`.
size_t audio_tap_read(uint64_t handle, float *out, size_t cap) {
    AudioTap *t = find(handle, AudioTap.class);
    if (!t) return 0;
    os_unfair_lock_lock(&t->pending->lock);
    size_t n = MIN(cap, t->pending->used);
    memcpy(out, t->pending->samples, n * sizeof *out);
    t->pending->used = 0;
    os_unfair_lock_unlock(&t->pending->lock);
    return n;
}

void audio_tap_close(uint64_t handle) {
    AudioTap *t = find(handle, AudioTap.class);
    if (!t) return;
    [G_objects removeObjectForKey:@(handle)];
    dispatch_async(tap_queue(), ^{ tap_release(t); });
}

// ---- system tools ----------------------------------------------------------------------------

enum { TOOL_RUNNING, TOOL_DONE, TOOL_FAILED };

@interface AudioTool : NSObject {
@public
    _Atomic int32_t state;
    _Atomic bool stop;
    NSMutableData *output;  // these two are the worker's until `state` leaves TOOL_RUNNING
    double ended;
}
@end
@implementation AudioTool
@end

static int spawn_tool(NSArray<NSString *> *args, pid_t *pid) {
    int fds[2];
    if (args.count == 0 || pipe(fds) != 0) return -1;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    char **argv = calloc(args.count + 1, sizeof *argv);
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&files);
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, fds[1], 1);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &all);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    extern char **environ;
    int failed = -1;
    if (argv) {
        for (NSUInteger i = 0; i < args.count; i++) argv[i] = (char *)args[i].UTF8String;
        failed = posix_spawn(pid, argv[0], &files, &attr, argv, environ);
    }
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    free(argv);
    close(fds[1]);
    if (failed) { close(fds[0]); return -1; }
    return fds[0];
}

static BOOL run_tool(AudioTool *t, NSArray<NSString *> *args, double timeout, size_t max) {
    double end = seconds() + timeout;
    pid_t pid = 0;
    int fd = spawn_tool(args, &pid);
    if (fd < 0) return NO;
    BOOL good = NO;
    for (;;) {
        double left = end - seconds();
        if (left <= 0 || atomic_load(&t->stop)) break;
        struct pollfd p = {fd, POLLIN, 0};
        // The stop flag is looked at every 100 ms.
        int ready = poll(&p, 1, (int)(MIN(left, 0.1) * 1000) + 1);
        if (ready < 0 && errno != EINTR) break;
        if (ready <= 0) continue;
        uint8_t chunk[16384];
        ssize_t n = read(fd, chunk, sizeof chunk);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { good = n == 0; break; }
        if (t->output.length + (size_t)n > max) break;
        [t->output appendBytes:chunk length:(size_t)n];
    }
    close(fd);
    int status = 0;
    while (good) {
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if ((done < 0 && errno != EINTR) || seconds() >= end || atomic_load(&t->stop)) break;
        usleep(2000);
    }
    kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return NO;
}

// Runs a program; `argv` holds its path and arguments, each ended by a zero byte.
uint64_t audio_tool_start(const uint8_t *argv, size_t n, double timeout, uint64_t max, int32_t urgent) {
    NSMutableArray<NSString *> *args = [NSMutableArray new];
    for (size_t at = 0, i = 0; i < n; i++) {
        if (argv[i]) continue;
        NSString *arg = text(argv + at, i - at);
        if (!arg) return 0;
        [args addObject:arg];
        at = i + 1;
    }
    AudioTool *t = [AudioTool new];
    t->output = [NSMutableData new];
    dispatch_async(dispatch_get_global_queue(urgent ? QOS_CLASS_USER_INITIATED : QOS_CLASS_UTILITY, 0), ^{
        @autoreleasepool {
            BOOL good = run_tool(t, args, timeout, max);
            t->ended = seconds();
            atomic_store(&t->state, good ? TOOL_DONE : TOOL_FAILED);
        }
    });
    return keep(t);
}

int32_t audio_tool_state(uint64_t handle, uint64_t *size, double *ended) {
    AudioTool *t = find(handle, AudioTool.class);
    int32_t state = t ? atomic_load(&t->state) : TOOL_FAILED;
    *size = state == TOOL_DONE ? t->output.length : 0;
    *ended = state == TOOL_DONE ? t->ended : 0;
    return state;
}

size_t audio_tool_output(uint64_t handle, uint8_t *out, size_t cap) {
    AudioTool *t = find(handle, AudioTool.class);
    if (!t || atomic_load(&t->state) != TOOL_DONE) return 0;
    size_t n = MIN(cap, t->output.length);
    [t->output getBytes:out length:n];
    return n;
}

// Forgets the tool, killing it if it still runs.
void audio_tool_close(uint64_t handle) {
    AudioTool *t = find(handle, AudioTool.class);
    if (!t) return;
    atomic_store(&t->stop, true);
    [G_objects removeObjectForKey:@(handle)];
}

// ---- player notifications --------------------------------------------------------------------

static _Atomic bool G_notified;

static void on_player(CFNotificationCenterRef center, void *observer, CFNotificationName name, const void *object, CFDictionaryRef info) {
    (void)center, (void)observer, (void)name, (void)object, (void)info;
    atomic_store(&G_notified, true);
}

// Music and Spotify post these when the track or the state changes. They need no permission and
// arrive on the main run loop. "Deliver immediately", because this app is never the active one.
void audio_players_observe(int32_t on) {
    CFNotificationCenterRef center = CFNotificationCenterGetDistributedCenter();
    if (!center) return;
    CFNotificationCenterRemoveEveryObserver(center, &G_notified);
    if (!on) return;
    CFStringRef names[] = {CFSTR("com.apple.Music.playerInfo"), CFSTR("com.spotify.client.PlaybackStateChanged")};
    for (int i = 0; i < 2; i++)
        CFNotificationCenterAddObserver(center, &G_notified, on_player, names[i], NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
}

// Whether a player posted something since the last call.
int32_t audio_players_changed(void) { return atomic_exchange(&G_notified, false); }

// ---- sounds ----------------------------------------------------------------------------------

// Sounds are decoded a fifth of a second at a time by AudioToolbox, the decoder under AVFoundation,
// and played by an audio queue. AVAudioPlayer is not used because it opens Ogg Vorbis files but
// refuses to play them (macOS 27.2).

enum { VOICE_SOUNDING, VOICE_ENDED, VOICE_FAILED };
enum { BUFFERS = 3 };

@interface AudioSource : NSObject {
@public
    NSData *data;
    AudioFileID file;
    ExtAudioFileRef reader;
    AudioStreamBasicDescription pcm;  // what `reader` gives: interleaved 32-bit float
}
@end
@implementation AudioSource
- (void)dealloc {
    if (reader) ExtAudioFileDispose(reader);
    if (file) AudioFileClose(file);
}
@end

static OSStatus read_bytes(void *client, SInt64 at, UInt32 want, void *out, UInt32 *got) {
    NSData *data = (__bridge NSData *)client;
    *got = 0;
    if (at < 0) return kAudioFilePositionError;
    if ((UInt64)at >= data.length) return noErr;
    *got = (UInt32)MIN((UInt64)want, data.length - (UInt64)at);
    memcpy(out, (const uint8_t *)data.bytes + at, *got);
    return noErr;
}

static SInt64 count_bytes(void *client) { return (SInt64)((__bridge NSData *)client).length; }

static AudioSource *open_source(NSData *data, OSStatus *st) {
    AudioSource *s = [AudioSource new];
    s->data = data;
    *st = AudioFileOpenWithCallbacks((__bridge void *)data, read_bytes, NULL, count_bytes, NULL, 0, &s->file);
    if (*st == noErr) *st = ExtAudioFileWrapAudioFileID(s->file, false, &s->reader);
    AudioStreamBasicDescription f = {0};
    UInt32 n = sizeof f;
    if (*st == noErr) *st = ExtAudioFileGetProperty(s->reader, kExtAudioFileProperty_FileDataFormat, &n, &f);
    if (*st != noErr) return nil;
    if (!(f.mSampleRate >= 1000 && f.mSampleRate <= 768000) || f.mChannelsPerFrame == 0) {
        *st = kAudioFileUnsupportedDataFormatError;
        return nil;
    }
    UInt32 channels = MIN(f.mChannelsPerFrame, 2u), frame = channels * (UInt32)sizeof(float);
    s->pcm = (AudioStreamBasicDescription){f.mSampleRate, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked, frame, 1, frame, channels, 32, 0};
    *st = ExtAudioFileSetProperty(s->reader, kExtAudioFileProperty_ClientDataFormat, sizeof s->pcm, &s->pcm);
    return *st == noErr ? s : nil;
}

// Decodes up to `want` frames, from the start again at the end if `loops`. Returns 0 at the end.
static UInt32 decode(AudioSource *s, float *out, UInt32 want, BOOL loops) {
    UInt32 done = 0;
    BOOL rewound = NO;
    while (done < want) {
        AudioBufferList list = {1, {{s->pcm.mChannelsPerFrame, (want - done) * s->pcm.mBytesPerFrame, out + done * s->pcm.mChannelsPerFrame}}};
        UInt32 n = want - done;
        if (ExtAudioFileRead(s->reader, &n, &list) != noErr) n = 0;
        done += n;
        if (n) { rewound = NO; continue; }
        if (!loops || rewound || ExtAudioFileSeek(s->reader, 0) != noErr) break;
        rewound = YES;
    }
    return done;
}

@interface AudioVoice : NSObject {
@public
    AudioSource *source;  // these are the voice queue's; the player reads `source` in its callback
    AudioQueueRef player;
    BOOL loops;
    _Atomic bool draining, over, failed;
    BOOL paused;  // the caller's
}
@end
@implementation AudioVoice
@end

// Starting an output device can take a while, so players are driven from their own queue.
static void voice_do(void (^work)(void)) {
    static dispatch_queue_t queue;
    if (!queue) queue = serial("audio.voice", QOS_CLASS_USER_INITIATED);
    dispatch_async(queue, ^{ @autoreleasepool { work(); } });
}

static void fill(void *client, AudioQueueRef player, AudioQueueBufferRef b) {
    AudioVoice *v = (__bridge AudioVoice *)client;
    if (atomic_load(&v->draining)) return;
    UInt32 frame = v->source->pcm.mBytesPerFrame;
    UInt32 n = decode(v->source, b->mAudioData, b->mAudioDataBytesCapacity / frame, v->loops);
    b->mAudioDataByteSize = n * frame;
    if (n && AudioQueueEnqueueBuffer(player, b, 0, NULL) == noErr) return;
    // Lets the buffers before this one play out.
    atomic_store(&v->draining, true);
    AudioQueueStop(player, false);
}

static void on_running(void *client, AudioQueueRef player, AudioQueuePropertyID property) {
    AudioVoice *v = (__bridge AudioVoice *)client;
    UInt32 on = 1, n = sizeof on;
    if (AudioQueueGetProperty(player, property, &on, &n) != noErr || on) return;
    if (atomic_load(&v->draining)) atomic_store(&v->over, true);
    else atomic_store(&v->failed, true);
}

static OSStatus voice_open(AudioVoice *v, NSData *data, float volume) {
    OSStatus st = noErr;
    v->source = open_source(data, &st);
    if (st == noErr) st = AudioQueueNewOutput(&v->source->pcm, fill, (__bridge void *)v, NULL, NULL, 0, &v->player);
    if (st == noErr) st = AudioQueueAddPropertyListener(v->player, kAudioQueueProperty_IsRunning, on_running, (__bridge void *)v);
    if (st == noErr) st = AudioQueueSetParameter(v->player, kAudioQueueParam_Volume, volume);
    UInt32 bytes = st == noErr ? (UInt32)(v->source->pcm.mSampleRate / 5) * v->source->pcm.mBytesPerFrame : 0;
    for (int i = 0; i < BUFFERS && st == noErr; i++) {
        AudioQueueBufferRef b;
        st = AudioQueueAllocateBuffer(v->player, bytes, &b);
        if (st == noErr) fill((__bridge void *)v, v->player, b);
    }
    return st;
}

// Keeps an encoded file for its voices; 0 if macOS cannot decode it, with the reason in `code`.
uint64_t audio_track_load(const uint8_t *bytes, size_t n, int32_t *code) {
    @autoreleasepool {
        NSData *data = [NSData dataWithBytes:bytes length:n];
        OSStatus st = noErr;
        AudioSource *s = open_source(data, &st);
        float frame[2];
        if (s && decode(s, frame, 1, NO) == 0) st = kAudioFileEndOfFileError;
        *code = st;
        return st == noErr ? keep(data) : 0;
    }
}

void audio_track_free(uint64_t handle) {
    if (find(handle, NSData.class)) [G_objects removeObjectForKey:@(handle)];
}

uint64_t audio_voice_start(uint64_t track, int32_t loops, float volume, int32_t paused) {
    NSData *data = find(track, NSData.class);
    if (!data) return 0;
    AudioVoice *v = [AudioVoice new];
    v->loops = loops != 0;
    v->paused = paused != 0;
    voice_do(^{
        if (voice_open(v, data, volume) != noErr || (!paused && AudioQueueStart(v->player, NULL) != noErr)) atomic_store(&v->failed, true);
    });
    return keep(v);
}

int32_t audio_voice_state(uint64_t handle) {
    AudioVoice *v = find(handle, AudioVoice.class);
    if (!v || atomic_load(&v->over)) return VOICE_ENDED;
    return atomic_load(&v->failed) ? VOICE_FAILED : VOICE_SOUNDING;
}

void audio_voice_pause(uint64_t handle, int32_t paused) {
    AudioVoice *v = find(handle, AudioVoice.class);
    if (!v || v->paused == (paused != 0)) return;
    v->paused = paused != 0;
    voice_do(^{
        // A voice that has ended must not start over.
        if (!v->player || atomic_load(&v->over) || atomic_load(&v->failed)) return;
        if (paused) AudioQueuePause(v->player);
        else if (AudioQueueStart(v->player, NULL) != noErr) atomic_store(&v->failed, true);
    });
}

void audio_voice_volume(uint64_t handle, float volume) {
    AudioVoice *v = find(handle, AudioVoice.class);
    if (v) voice_do(^{ if (v->player) AudioQueueSetParameter(v->player, kAudioQueueParam_Volume, volume); });
}

void audio_voice_stop(uint64_t handle) {
    AudioVoice *v = find(handle, AudioVoice.class);
    if (!v) return;
    [G_objects removeObjectForKey:@(handle)];
    // No callback runs once the player is disposed of, so `v` may go after this.
    voice_do(^{
        if (v->player) AudioQueueDispose(v->player, true);
        v->player = NULL;
        v->source = nil;
    });
}
