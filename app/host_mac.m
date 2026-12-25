// AppKit/Metal/AVFoundation bridge. It owns one desktop-level window per display and reports raw
// signals; every decision (what to pause, where to place the picture) is made in Blood.
#import "host.h"
#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>
#import <CoreImage/CoreImage.h>
#import <IOSurface/IOSurfaceObjC.h>
#import <ImageIO/ImageIO.h>
#import <IOKit/ps/IOPowerSources.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>

enum { S_QUIT = 1, S_TICK = 2, S_CHANGED = 4, S_DISPLAYS = 8, S_INPUT = 16 };
enum { D_ASLEEP = 1, D_OCCLUDED = 2, D_PRIMARY = 4 };
enum { SYS_LOCKED = 1, SYS_LOW_POWER = 2, SYS_BATTERY = 4 };
enum { K_NONE, K_SHADER, K_IMAGE, K_VIDEO, K_WEB, K_CANVAS };

typedef struct { double now; uint32_t flags; uint32_t displays; } FondoState;
// Rectangles are global points with a top-left origin, the space window bounds use.
typedef struct {
    uint32_t id, flags;
    int32_t  left, top, right, bottom;
    int32_t  work_left, work_top, work_right, work_bottom;
    int32_t  safe_top;
    uint32_t px_width, px_height;
    float    scale;
} FondoDisplayInfo;
typedef struct { int32_t pid, left, top, right, bottom, is_opaque; } FondoWindowInfo;
// kind: 0 move, 1 press, 2 release; global points with a top-left origin.
typedef struct { double x, y; uint32_t kind, pad; } FondoMouse;
typedef struct { double gpu_seconds; uint64_t gpu_frames; } FondoStats;

// Tells when its first frame is on screen.
@interface FondoLayer : CAMetalLayer
@property (atomic) BOOL shown;
@end
@implementation FondoLayer
- (id<CAMetalDrawable>)nextDrawable {
    id<CAMetalDrawable> d = [super nextDrawable];
    if (d && !self.shown) {
        __weak FondoLayer *me = self;
        [d addPresentedHandler:^(id<MTLDrawable> x) { (void)x; me.shown = YES; dispatch_async(dispatch_get_main_queue(), ^{ fondo_wake(); }); }];
    }
    return d;
}
@end

@interface FondoDisplay : NSObject
@property uint32_t ident;
@property NSScreen *screen;
@property CGRect frame;      // the screen, or a column of it in a simulation
@property NSWindow *window;
@property CALayer *content;
@property NSView *web;
@property CALayer *frozen;   // the picture of a paused display while the video goes on elsewhere
@property BOOL paused, painted;
@property CGRect cut;        // the pixels of a shader that the display shows
@end
@implementation FondoDisplay
@end

@interface FondoHost : NSObject
@property NSMutableArray<FondoDisplay *> *displays;
@property int kind;
@property BOOL tick, changed, displaysChanged, input, quit;
@property uint32_t only;     // the one display to use, or 0
@property uint32_t parts;    // columns that every screen is split into
@property id<MTLDevice> device;
@property id<MTLCommandQueue> queue;
@property id<MTLRenderPipelineState> pipeline;
@property CADisplayLink *link;
@property double fps, rate, systemAt;
@property NSURL *imageURL;
@property id image, source;  // what every display shows; the open file of an animated image
@property size_t frameCount, frameIndex;
@property BOOL animating;
@property AVQueuePlayer *player;
@property AVPlayerLooper *looper;
@property NSData *matrix;    // the user's colors, see `fondo_colors`
@property NSArray *filters;
@property BOOL coversIcons, systemKnown;
@property uint32_t system;   // the last answer of `fondo_system`
@property id mouseMonitor;
@property BOOL moveQueued, still;
@property NSMutableArray<CALayer *> *retired;  // layers the renderer may still hold
@end

static FondoHost *H;
static dispatch_source_t S_signals[4], S_input;
static _Atomic uint64_t G_ns, G_frames;

// What Blood reads as a cause of failure.
enum { E_NO_DISPLAY = 1, E_NO_METAL, E_UNREADABLE, E_BAD_IMAGE, E_BAD_VIDEO, E_BROKEN_VIDEO, E_NO_ENTRY, E_SHADER };

void fondo_wake(void) {
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint
                                   modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                                         subtype:0 data1:0 data2:0]
             atStart:NO];
}
#define wake fondo_wake

#define string fondo_string
NSString *fondo_string(const uint8_t *s, size_t n) {
    return [[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding];
}

double fondo_clock(void) { return CACurrentMediaTime(); }

// malloc keeps large freed blocks for later, and loading a scene leaves up to 50 MB of them that no
// call gives back. It only reads this setting when a process starts, so the program starts again.
void fondo_lean(void) {
    if (getenv("MallocLargeCache")) return;
    setenv("MallocLargeCache", "0", 1);
    char path[PATH_MAX];
    uint32_t n = sizeof path;
    if (!_NSGetExecutablePath(path, &n)) execv(path, *_NSGetArgv());
}

// ---- standard input ----------------------------------------------------------------------------

static BOOL input_is_pipe(void) {
    struct stat st;
    return !fstat(STDIN_FILENO, &st) && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode));
}

// Bytes of standard input: their count, 0 for none yet, -1 at the end, -2 if it is no pipe.
int64_t fondo_input(double timeout, uint8_t *out, size_t cap) {
    if (!input_is_pipe()) return -2;
    signal(SIGPIPE, SIG_IGN);  // the reader of our events may be gone
    struct pollfd p = {STDIN_FILENO, POLLIN, 0};
    if (poll(&p, 1, (int)(timeout * 1000)) <= 0) return 0;
    ssize_t n = read(STDIN_FILENO, out, cap);
    if (n < 0) return errno == EINTR || errno == EAGAIN ? 0 : -1;
    return n ? n : -1;
}

static BOOL all_paused(void) {
    for (FondoDisplay *d in H.displays) if (!d.paused) return NO;
    return YES;
}

static CGSize pixels(FondoDisplay *d) {
    double k = d.screen.backingScaleFactor;
    return CGSizeMake(round(d.frame.size.width * k), round(d.frame.size.height * k));
}

// ---- content ---------------------------------------------------------------------------------

static void next_image(void);
static void update_playback(void);

#define still_content(block) do { [CATransaction begin]; [CATransaction setDisableActions:YES]; block; [CATransaction commit]; } while (0)

static void apply_filters(FondoDisplay *d) {
    // A still picture has its colors in its pixels, and pages color themselves.
    BOOL uses = H.filters && (H.kind != K_IMAGE || H.frameCount > 1) && H.kind != K_WEB;
    if (uses) d.window.contentView.layerUsesCoreImageFilters = YES;
    still_content(d.content.filters = uses ? H.filters : nil; d.frozen.filters = d.content.filters);
}

// Gives a display its content; one that has it already keeps it.
static void attach(FondoDisplay *d) {
    CALayer *root = d.window.contentView.layer, *c = d.content;
    if (H.kind == K_WEB) {
        if (d.web) return;
        d.web = fondo_web_view(d.window.contentView.bounds);
        [d.window.contentView addSubview:d.web];
        return;
    }
    if (c) {
        if (H.kind == K_CANVAS) still_content(c.frame = root.bounds; c.contentsScale = d.screen.backingScaleFactor);
        return;
    }
    if (H.kind == K_CANVAS) {
        c = [FondoLayer layer];
        c.contentsScale = d.screen.backingScaleFactor;
    } else if (H.kind == K_SHADER) {
        FondoLayer *m = [FondoLayer layer];
        m.device = H.device;
        m.pixelFormat = MTLPixelFormatBGRA8Unorm;
        m.framebufferOnly = YES;
        m.maximumDrawableCount = 2;
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        m.colorspace = cs;
        CGColorSpaceRelease(cs);
        c = m;
    } else if (H.kind == K_VIDEO) {
        AVPlayerLayer *v = [AVPlayerLayer playerLayerWithPlayer:H.player];
        v.videoGravity = AVLayerVideoGravityResize;
        c = v;
    } else if (H.kind == K_IMAGE) {
        c = [CALayer layer];
        c.contentsGravity = kCAGravityResize;
        c.contents = H.image;
    } else return;
    c.opaque = H.kind != K_IMAGE;
    d.content = c;
    still_content(c.frame = root.bounds; [root addSublayer:c]);
    apply_filters(d);
}

// A paused display keeps its picture while the video goes on in others.
static void freeze(FondoDisplay *d) {
    AVPlayerItem *item = H.player.currentItem;
    if (!item || !(d.window.occlusionState & NSWindowOcclusionStateVisible)) return;
    CALayer *still = d.frozen = [CALayer layer];
    still.contentsGravity = kCAGravityResize;
    AVAssetImageGenerator *g = [AVAssetImageGenerator assetImageGeneratorWithAsset:item.asset];
    g.appliesPreferredTrackTransform = YES;
    g.requestedTimeToleranceBefore = g.requestedTimeToleranceAfter = CMTimeMake(1, 60);
    CGSize px = d.content.bounds.size;
    double k = d.screen.backingScaleFactor;
    g.maximumSize = CGSizeMake(px.width * k, px.height * k);
    [g generateCGImageAsynchronouslyForTime:item.currentTime completionHandler:^(CGImageRef image, CMTime at, NSError *e) {
        (void)at; (void)e;
        id kept = (__bridge id)image;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (d.frozen != still) return;
            if (!kept) { d.frozen = nil; return; }
            still_content(still.contents = kept; still.frame = d.content.frame; still.transform = d.content.transform; still.filters = d.content.filters;
                          [d.window.contentView.layer addSublayer:still]);
            ((AVPlayerLayer *)d.content).player = nil;
        });
        (void)g;
    }];
}

static void drop_frozen(FondoDisplay *d, CALayer *still, int tries) {
    if (((AVPlayerLayer *)d.content).readyForDisplay || !tries) { still_content([still removeFromSuperlayer]); return; }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 40 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ drop_frozen(d, still, tries - 1); });
}

static void thaw(FondoDisplay *d) {
    CALayer *still = d.frozen;
    d.frozen = nil;
    ((AVPlayerLayer *)d.content).player = H.player;
    if (still.superlayer) drop_frozen(d, still, 25);
}

static void update_playback(void) {
    BOOL stop = all_paused();
    H.link.paused = stop || H.still;
    if (H.kind == K_VIDEO) {
        if (stop) [H.player pause]; else [H.player play];
        for (FondoDisplay *d in H.displays) {
            BOOL freezes = d.paused && !stop;
            if (freezes && !d.frozen) freeze(d); else if (!d.paused && d.frozen) thaw(d);
        }
    }
    if (H.kind == K_IMAGE && H.frameCount > 1 && !stop && !H.animating) next_image();
}

// Seconds that a frame of an animated image lasts. Very short ones mean "as usual", as in browsers.
double fondo_frame_seconds(CGImageSourceRef src, size_t i) {
    NSDictionary *all = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, i, NULL));
    for (id key in @[(id)kCGImagePropertyGIFDictionary, (id)kCGImagePropertyPNGDictionary, (id)kCGImagePropertyWebPDictionary, (id)kCGImagePropertyHEICSDictionary]) {
        NSDictionary *one = all[key];
        double t = [one[@"UnclampedDelayTime"] doubleValue] ?: [one[@"DelayTime"] doubleValue];
        if (t > 0.011) return t;
    }
    return 0.1;
}

// Shows the next frame of an animated image and asks for the one after it.
static void next_image(void) {
    H.animating = !all_paused();
    if (!H.animating) return;
    CGImageSourceRef src = (__bridge CGImageSourceRef)H.source;
    size_t i = H.frameIndex;
    CGImageRef frame = CGImageSourceCreateImageAtIndex(src, i, NULL);
    if (frame) {
        H.image = CFBridgingRelease(frame);
        still_content(for (FondoDisplay *d in H.displays) if (!d.paused) d.content.contents = H.image);
    }
    H.frameIndex = (i + 1) % H.frameCount;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(fondo_frame_seconds(src, i) / H.rate * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ next_image(); });
}

// ---- displays --------------------------------------------------------------------------------

static uint32_t display_id(NSScreen *s) { return [s.deviceDescription[@"NSScreenNumber"] unsignedIntValue]; }

static NSInteger window_level(void) {
    // Above the system picture and below the icons, or right above them.
    return H.coversIcons ? CGWindowLevelForKey(kCGDesktopIconWindowLevelKey) + 1 : CGWindowLevelForKey(kCGDesktopWindowLevelKey);
}

static NSWindow *desktop_window(CGRect frame) {
    NSWindow *w = [[NSWindow alloc] initWithContentRect:frame styleMask:NSWindowStyleMaskBorderless
                                                backing:NSBackingStoreBuffered defer:NO];
    w.releasedWhenClosed = NO;
    w.level = window_level();
    w.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorStationary |
                           NSWindowCollectionBehaviorIgnoresCycle | NSWindowCollectionBehaviorFullScreenNone;
    w.ignoresMouseEvents = YES;
    w.canHide = NO;
    w.hasShadow = NO;
    w.opaque = YES;
    w.animationBehavior = NSWindowAnimationBehaviorNone;
    w.alphaValue = 0;  // what is there now stays visible until the first frame
    NSView *view = [[NSView alloc] initWithFrame:(CGRect){CGPointZero, frame.size}];
    CALayer *root = [CALayer layer];
    root.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
    root.opaque = YES;
    root.masksToBounds = YES;
    view.layer = root;
    view.wantsLayer = YES;
    w.contentView = view;
    return w;
}

static void set_link_rate(void) {
    float most = 0;
    for (FondoDisplay *d in H.displays) most = fmaxf(most, (float)d.screen.maximumFramesPerSecond);
    float fps = most > 0 ? fminf((float)H.fps, most) : (float)H.fps;
    H.link.preferredFrameRateRange = CAFrameRateRangeMake(fps, fps, fps);
}

static void relink(void) {
    [H.link invalidate];
    H.link = nil;
    if ((H.kind != K_SHADER && H.kind != K_CANVAS) || !H.displays.count) return;
    H.link = [H.displays[0].window.contentView displayLinkWithTarget:H selector:@selector(onTick:)];
    set_link_rate();
    [H.link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    H.link.paused = all_paused() || H.still;
}

static void sync_displays(void) {
    if (H.kind == K_NONE) return;
    NSMutableArray<FondoDisplay *> *next = [NSMutableArray array];
    for (NSScreen *s in NSScreen.screens) for (uint32_t k = 0; k < H.parts; k++) {
        uint32_t ident = display_id(s) ^ k << 24;
        if (!display_id(s) || (H.only && ident != H.only)) continue;
        CGRect frame = s.frame;
        frame.size.width /= H.parts;
        frame.origin.x += frame.size.width * k;
        FondoDisplay *d = nil;
        for (FondoDisplay *old in H.displays) if (old.ident == ident) d = old;
        BOOL fresh = d == nil;
        if (fresh) {
            d = [FondoDisplay new];
            d.ident = ident;
            d.window = desktop_window(frame);
            [NSNotificationCenter.defaultCenter addObserver:H selector:@selector(onChange:)
                                                       name:NSWindowDidChangeOcclusionStateNotification object:d.window];
        }
        d.screen = s;
        d.frame = frame;
        [d.window setFrame:frame display:NO];
        [next addObject:d];
        attach(d);
        if (fresh) [d.window orderFrontRegardless];
    }
    for (FondoDisplay *old in H.displays) {
        if ([next containsObject:old]) continue;
        [NSNotificationCenter.defaultCenter removeObserver:H name:nil object:old.window];
        if (H.kind == K_CANVAS && old.content) [H.retired addObject:old.content];
        [old.window close];
    }
    H.displays = next;
    relink();
}

// Which display to use, 0 for all of them.
void fondo_target(uint32_t ident) {
    @autoreleasepool {
        H.only = ident;
        sync_displays();
    }
}

@implementation FondoHost
- (void)onTick:(CADisplayLink *)l { (void)l; self.tick = YES; wake(); }
- (void)onChange:(NSNotification *)n { (void)n; self.changed = YES; self.systemKnown = NO; wake(); }
- (void)onScreens:(NSNotification *)n {
    (void)n;
    sync_displays();
    self.displaysChanged = YES;
    wake();
}
@end

static void on_power(void *ctx) { (void)ctx; H.changed = YES; H.systemKnown = NO; wake(); }

static dispatch_source_t on_signal(int sig) {
    signal(sig, SIG_IGN);
    dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t)sig, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(s, ^{
        // Only in a simulation: a display is plugged in or taken away.
        if (sig == SIGUSR1 || sig == SIGUSR2) {
            H.parts = sig == SIGUSR1 ? MIN(H.parts + 1, 8u) : MAX(H.parts - 1, 1u);
            [H onScreens:nil];
            return;
        }
        H.quit = YES;
        wake();
    });
    dispatch_resume(s);
    return s;
}

int32_t fondo_init(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        H = [FondoHost new];
        H.displays = [NSMutableArray array];
        H.retired = [NSMutableArray array];
        H.rate = 1;
        // For trying several displays with one: every screen is split into this many.
        const char *split = getenv("FONDO_DIVIDIR");
        H.parts = split ? (uint32_t)MIN(MAX(atoi(split), 1), 8) : 1;
        SEL ch = @selector(onChange:);
        [NSNotificationCenter.defaultCenter addObserver:H selector:@selector(onScreens:) name:NSApplicationDidChangeScreenParametersNotification object:nil];
        [NSNotificationCenter.defaultCenter addObserver:H selector:ch name:NSProcessInfoPowerStateDidChangeNotification object:nil];
        NSNotificationCenter *ws = NSWorkspace.sharedWorkspace.notificationCenter;
        for (NSString *n in @[NSWorkspaceDidActivateApplicationNotification, NSWorkspaceActiveSpaceDidChangeNotification,
                              NSWorkspaceScreensDidSleepNotification, NSWorkspaceScreensDidWakeNotification])
            [ws addObserver:H selector:ch name:n object:nil];
        for (NSString *n in @[@"com.apple.screenIsLocked", @"com.apple.screenIsUnlocked"])
            [NSDistributedNotificationCenter.defaultCenter addObserver:H selector:ch name:n object:nil];
        CFRunLoopSourceRef power = IOPSNotificationCreateRunLoopSource(on_power, NULL);
        if (power) { CFRunLoopAddSource(CFRunLoopGetMain(), power, kCFRunLoopDefaultMode); CFRelease(power); }
        int signals[] = {SIGINT, SIGTERM, SIGUSR1, SIGUSR2};
        for (int i = 0; i < (split ? 4 : 2); i++) S_signals[i] = on_signal(signals[i]);
        if (input_is_pipe()) {
            S_input = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, STDIN_FILENO, 0, dispatch_get_main_queue());
            dispatch_source_set_event_handler(S_input, ^{ if (!H.input) { H.input = YES; wake(); } });
            dispatch_resume(S_input);
        }
        [NSApp finishLaunching];
        return NSScreen.screens.count ? 0 : E_NO_DISPLAY;
    }
}

int32_t fondo_shader(const uint8_t *msl, size_t len, double fps, uint8_t *log, size_t cap) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) return E_NO_METAL;
        NSError *e = nil;
        MTLCompileOptions *opts = [MTLCompileOptions new];
        opts.mathMode = MTLMathModeSafe;
        id<MTLLibrary> lib = [dev newLibraryWithSource:string(msl, len) options:opts error:&e];
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = [lib newFunctionWithName:@"shader_vs"];
        pd.fragmentFunction = [lib newFunctionWithName:@"shader_fs"];
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        if (lib) H.pipeline = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
        if (!H.pipeline) { strlcpy((char *)log, e.localizedDescription.UTF8String ?: "", cap); return E_SHADER; }
        H.device = dev;
        // Fewer frames in flight, less memory that Metal keeps for them.
        H.queue = [dev newCommandQueueWithMaxCommandBufferCount:4];
        H.fps = fps;
        H.kind = K_SHADER;
        sync_displays();
        return 0;
    }
}

// A layer keeps a second buffer as large as the display for the next frame. Another size drops it, and
// what is on screen stays. Whoever draws again sets the size.
void fondo_trim_layers(void) { for (FondoDisplay *d in H.displays) ((FondoLayer *)d.content).drawableSize = CGSizeMake(16, 16); }

// Lets go of what draws the shader. The layers keep their last picture.
void fondo_free_shader(void) { H.pipeline = nil; H.queue = nil; H.device = nil; }

// Gives every display an empty layer for a renderer in Blood, ticking at `fps`.
void fondo_canvas(double fps) {
    @autoreleasepool {
        H.fps = fps;
        H.kind = K_CANVAS;
        sync_displays();
    }
}

void fondo_fps(double fps) { H.fps = fps; set_link_rate(); }

// The user's colors: exponent of the curve, a 3x3 matrix by rows and what is added at the end; none
// when nothing changes. It works on sRGB values as stored.
void fondo_colors(const float *m, size_t n) {
    @autoreleasepool {
        H.matrix = n == 11 ? [NSData dataWithBytes:m length:n * sizeof *m] : nil;
        H.filters = nil;
        if (H.matrix) {
            CIVector *rows[3], *bias = [CIVector vectorWithX:m[10] Y:m[10] Z:m[10] W:0];
            for (int i = 0; i < 3; i++) rows[i] = [CIVector vectorWithX:m[1 + 3 * i] Y:m[2 + 3 * i] Z:m[3 + 3 * i] W:0];
            // Core Animation filters work on linear light.
            H.filters = @[[CIFilter filterWithName:@"CILinearToSRGBToneCurve"],
                          [CIFilter filterWithName:@"CIGammaAdjust" withInputParameters:@{@"inputPower": @(m[0])}],
                          [CIFilter filterWithName:@"CIColorMatrix" withInputParameters:@{@"inputRVector": rows[0], @"inputGVector": rows[1],
                                                                                          @"inputBVector": rows[2], @"inputBiasVector": bias}],
                          [CIFilter filterWithName:@"CIColorClamp"],
                          [CIFilter filterWithName:@"CISRGBToneCurveToLinear"]];
        }
        for (FondoDisplay *d in H.displays) apply_filters(d);
    }
}

uint64_t fondo_layer(uint32_t ident) {
    for (FondoDisplay *d in H.displays) if (d.ident == ident) return (uint64_t)(__bridge void *)d.content;
    return 0;
}

// The renderer let go of the layers of removed displays.
void fondo_release_layers(void) { [H.retired removeAllObjects]; }

// A still picture needs no more frames until something changes.
void fondo_still(int32_t on) { H.still = on != 0; update_playback(); }

// Opens an image and tells its size as shown and how many frames it has. `fondo_image_show` decodes it.
int32_t fondo_image(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h, uint32_t *frames) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:string(path, n)];
        CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL);
        if (!src) return E_UNREADABLE;
        NSDictionary *info = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(src, 0, NULL));
        *w = [info[(id)kCGImagePropertyPixelWidth] unsignedIntValue];
        *h = [info[(id)kCGImagePropertyPixelHeight] unsignedIntValue];
        if ([info[(id)kCGImagePropertyOrientation] intValue] >= 5) { uint32_t t = *w; *w = *h; *h = t; }
        H.imageURL = url;
        H.frameCount = CGImageSourceGetCount(src);
        *frames = (uint32_t)H.frameCount;
        if (H.frameCount > 1) H.source = (__bridge id)src;
        CFRelease(src);
        if (!*w || !*h) return E_BAD_IMAGE;
        H.kind = K_IMAGE;
        sync_displays();
        return 0;
    }
}

// Applies the user's colors to sRGB pixels.
static void grade(uint8_t *px, size_t w, size_t h, size_t row, const float *m) {
    float curve[256];
    for (int i = 0; i < 256; i++) curve[i] = powf((float)i / 255, m[0]) * 255;
    for (size_t y = 0; y < h; y++) for (uint8_t *p = px + y * row, *end = p + w * 4; p < end; p += 4) {
        float r = curve[p[2]], g = curve[p[1]], b = curve[p[0]];
        for (int i = 0; i < 3; i++)
            p[2 - i] = (uint8_t)fminf(fmaxf(m[1 + 3 * i] * r + m[2 + 3 * i] * g + m[3 + 3 * i] * b + m[10] * 255, 0), 255);
    }
}

// The picture in memory that the window server reads by itself: the only copy.
static id shared_pixels(CGImageRef img, size_t w, size_t h) {
    IOSurface *s = [[IOSurface alloc] initWithProperties:@{IOSurfacePropertyKeyWidth: @(w), IOSurfacePropertyKeyHeight: @(h),
                                                           IOSurfacePropertyKeyBytesPerElement: @4, IOSurfacePropertyKeyPixelFormat: @((uint32_t)'BGRA')}];
    if (!s) return nil;
    CGColorSpaceRef own = CGImageGetColorSpace(img), srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGColorSpaceRef cs = !H.matrix && own && CGColorSpaceGetModel(own) == kCGColorSpaceModelRGB && CGColorSpaceSupportsOutput(own) ? own : srgb;
    [s lockWithOptions:0 seed:nil];
    CGContextRef c = CGBitmapContextCreate(s.baseAddress, w, h, 8, (size_t)s.bytesPerRow, cs, (uint32_t)kCGImageAlphaNoneSkipFirst | (uint32_t)kCGBitmapByteOrder32Little);
    if (c) {
        double iw = CGImageGetWidth(img), ih = CGImageGetHeight(img);
        CGContextSetFillColorWithColor(c, CGColorGetConstantColor(kCGColorBlack));
        CGContextFillRect(c, CGRectMake(0, 0, w, h));
        CGContextDrawImage(c, CGRectMake(floor(((double)w - iw) / 2), floor(((double)h - ih) / 2), iw, ih), img);
        CGContextRelease(c);
        if (H.matrix) grade(s.baseAddress, w, h, (size_t)s.bytesPerRow, H.matrix.bytes);
    }
    [s unlockWithOptions:0 seed:nil];
    CFPropertyListRef name = CGColorSpaceCopyPropertyList(cs);
    if (name) { IOSurfaceSetValue((__bridge IOSurfaceRef)s, kIOSurfaceColorSpace, name); CFRelease(name); }
    CGColorSpaceRelease(srgb);
    return c ? s : nil;
}

// Decodes the image with its longer side at `side` and keeps `w` x `h` pixels around its center.
int32_t fondo_image_show(uint32_t side, uint32_t w, uint32_t h) {
    @autoreleasepool {
        if (H.frameCount > 1) {
            CGImageRef first = H.image ? NULL : CGImageSourceCreateImageAtIndex((__bridge CGImageSourceRef)H.source, 0, NULL);
            if (!H.image && !first) return E_BAD_IMAGE;
            if (first) H.image = CFBridgingRelease(first);
        } else {
            CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)H.imageURL, NULL);
            if (!src) return E_UNREADABLE;
            NSDictionary *o = @{(id)kCGImageSourceCreateThumbnailFromImageAlways: @YES, (id)kCGImageSourceCreateThumbnailWithTransform: @YES,
                                (id)kCGImageSourceShouldCache: @NO, (id)kCGImageSourceThumbnailMaxPixelSize: @(side)};
            CGImageRef img = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)o);
            CFRelease(src);
            H.image = img ? shared_pixels(img, w, h) : nil;
            CGImageRelease(img);
            if (!H.image) return E_BAD_IMAGE;
        }
        still_content(for (FondoDisplay *d in H.displays) d.content.contents = H.image);
        [CATransaction flush];
        for (FondoDisplay *d in H.displays) d.painted = YES;
        update_playback();
        return 0;
    }
}

int32_t fondo_video(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h) {
    @autoreleasepool {
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:string(path, n)] options:nil];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block AVAssetTrack *track = nil;
        [asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *t, NSError *e) {
            (void)e;
            track = t.firstObject;
            dispatch_semaphore_signal(done);
        }];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC))) return E_BROKEN_VIDEO;
        if (!track || !asset.playable) return E_BROKEN_VIDEO;
        CGSize s = CGSizeApplyAffineTransform(track.naturalSize, track.preferredTransform);
        *w = (uint32_t)fabs(s.width);
        *h = (uint32_t)fabs(s.height);
        H.player = [AVQueuePlayer queuePlayerWithItems:@[]];
        H.player.preventsDisplaySleepDuringVideoPlayback = NO;
        H.player.allowsExternalPlayback = NO;
        H.player.muted = YES;
        H.looper = [AVPlayerLooper playerLooperWithPlayer:H.player templateItem:[AVPlayerItem playerItemWithAsset:asset]];
        H.kind = K_VIDEO;
        sync_displays();
        update_playback();
        return 0;
    }
}

// A video can turn out to be broken while it plays.
int32_t fondo_video_state(void) {
    return H.player.status == AVPlayerStatusFailed || H.looper.status == AVPlayerLooperStatusFailed ||
           H.player.currentItem.status == AVPlayerItemStatusFailed ? E_BROKEN_VIDEO : 0;
}

void fondo_sound(double volume) {
    H.player.muted = volume <= 0;
    if (volume > 0) H.player.volume = (float)volume;
}

// Speed of a video or of an animated image.
void fondo_rate(double rate) {
    H.rate = rate;
    H.player.defaultRate = (float)rate;
    if (H.player.rate > 0) H.player.rate = (float)rate;
}

void fondo_show_web(void) {
    if (!H) return;
    H.kind = K_WEB;
    sync_displays();
}

NSView *fondo_view(uint32_t ident) {
    for (FondoDisplay *d in H.displays) if (d.ident == ident) return d.web;
    return H ? nil : fondo_page_shot_view();
}

uint32_t fondo_display_of(NSView *web) {
    for (FondoDisplay *d in H.displays) if (d.web == web) return d.ident;
    return 0;
}

void fondo_signal(void) { H.changed = YES; wake(); }

// ---- signals ---------------------------------------------------------------------------------

// Waits for a frame, a signal or `timeout` seconds, which may be infinite.
void fondo_wait(double timeout, FondoState *out) {
    double end = CACurrentMediaTime() + timeout;
    while (!H.tick && !H.changed && !H.displaysChanged && !H.input && !H.quit) {
        @autoreleasepool {
            double left = end - CACurrentMediaTime();
            if (left <= 0) break;
            NSDate *until = isinf(left) ? NSDate.distantFuture : [NSDate dateWithTimeIntervalSinceNow:left];
            NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (ev) [NSApp sendEvent:ev];
        }
    }
    out->now = CACurrentMediaTime();
    out->displays = (uint32_t)H.displays.count;
    out->flags = (H.quit ? S_QUIT : 0) | (H.tick ? S_TICK : 0) | (H.changed ? S_CHANGED : 0) | (H.displaysChanged ? S_DISPLAYS : 0) | (H.input ? S_INPUT : 0);
    H.tick = H.changed = H.displaysChanged = H.input = NO;
}

size_t fondo_displays(FondoDisplayInfo *out, size_t cap) {
    double base = NSScreen.screens.firstObject.frame.size.height;
    size_t n = 0;
    for (FondoDisplay *d in H.displays) {
        if (n == cap) break;
        NSRect f = d.frame, v = NSIntersectionRect(d.screen.visibleFrame, f);
        CGSize px = pixels(d);
        out[n] = (FondoDisplayInfo){
            .id = d.ident,
            .flags = (CGDisplayIsAsleep(display_id(d.screen)) ? D_ASLEEP : 0) | (n == 0 ? D_PRIMARY : 0) |
                     ((d.window.occlusionState & NSWindowOcclusionStateVisible) ? 0 : D_OCCLUDED),
            .left = (int32_t)lround(NSMinX(f)), .top = (int32_t)lround(base - NSMaxY(f)),
            .right = (int32_t)lround(NSMaxX(f)), .bottom = (int32_t)lround(base - NSMinY(f)),
            .work_left = (int32_t)lround(NSMinX(v)), .work_top = (int32_t)lround(base - NSMaxY(v)),
            .work_right = (int32_t)lround(NSMaxX(v)), .work_bottom = (int32_t)lround(base - NSMinY(v)),
            .safe_top = (int32_t)lround(d.screen.safeAreaInsets.top),
            .px_width = (uint32_t)px.width, .px_height = (uint32_t)px.height,
            .scale = (float)d.screen.backingScaleFactor};
        n++;
    }
    return n;
}

// Normal application windows, front to back. Owner, layer, alpha and bounds need no permission.
size_t fondo_windows(FondoWindowInfo *out, size_t cap) {
    @autoreleasepool {
        NSArray *list = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
        size_t n = 0;
        // For trying the rules about windows while somebody uses the Mac: only this program's count.
        const char *only = getenv("FONDO_VENTANAS");
        for (NSDictionary *w in list) {
            if (only && ![w[(id)kCGWindowOwnerName] isEqual:@(only)]) continue;
            if (n == cap) break;
            int pid = [w[(id)kCGWindowOwnerPID] intValue];
            if ([w[(id)kCGWindowLayer] intValue] != 0 || pid == getpid() || [w[(id)kCGWindowAlpha] doubleValue] < 0.06) continue;
            CGRect r;
            if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)w[(id)kCGWindowBounds], &r)) continue;
            int32_t l = (int32_t)lround(r.origin.x), t = (int32_t)lround(r.origin.y);
            out[n++] = (FondoWindowInfo){pid, l, t, l + (int32_t)lround(r.size.width), t + (int32_t)lround(r.size.height), [w[(id)kCGWindowAlpha] doubleValue] > 0.99};
        }
        return n;
    }
}

// Asking takes several messages to other processes, and every change is notified. The answer still
// ages, in case a notice is lost.
uint32_t fondo_system(void) {
    if (H.systemKnown && CACurrentMediaTime() - H.systemAt < 30) return H.system;
    @autoreleasepool {
        uint32_t f = 0;
        NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
        if ([session[@"CGSSessionScreenIsLocked"] boolValue]) f |= SYS_LOCKED;
        if (NSProcessInfo.processInfo.lowPowerModeEnabled) f |= SYS_LOW_POWER;
        CFTypeRef snap = IOPSCopyPowerSourcesInfo();
        if (snap) {
            CFStringRef source = IOPSGetProvidingPowerSourceType(snap);
            if (source && CFEqual(source, CFSTR("Battery Power"))) f |= SYS_BATTERY;
            CFRelease(snap);
        }
        H.system = f;
        H.systemKnown = YES;
        H.systemAt = CACurrentMediaTime();
        return f;
    }
}

// The front app's pid and lowercase bundle id; 0 when it is this process or has none.
int32_t fondo_front(uint8_t *name, size_t cap) {
    @autoreleasepool {
        NSRunningApplication *app = NSWorkspace.sharedWorkspace.frontmostApplication;
        if (!app.bundleIdentifier || app.processIdentifier == getpid() || !cap) return 0;
        strlcpy((char *)name, app.bundleIdentifier.lowercaseString.UTF8String, cap);
        return app.processIdentifier;
    }
}

// Seconds since the last use of the keyboard, the mouse or the trackpad. Needs no permission.
double fondo_idle(void) { return CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGAnyInputEventType); }

// macOS cannot hide the icons of the desktop, so the wallpaper goes above them. They are back when
// this process ends, however it ends.
void fondo_cover_icons(int32_t on) {
    H.coversIcons = on != 0;
    for (FondoDisplay *d in H.displays) {
        d.window.level = window_level();
        [d.window orderFrontRegardless];
    }
}

// Global monitors see mouse events meant for other apps and need no permission (keys would).
static FondoMouse M_queue[64];
static size_t M_count;

static void mouse_event(NSEvent *e) {
    NSPoint p = NSEvent.mouseLocation;
    uint32_t kind = e.type == NSEventTypeLeftMouseDown ? 1 : e.type == NSEventTypeLeftMouseUp ? 2 : 0;
    FondoMouse m = {p.x, NSScreen.screens.firstObject.frame.size.height - p.y, kind, 0};
    if (!kind && M_count && !M_queue[M_count - 1].kind) M_queue[M_count - 1] = m;
    else if (M_count < 64) M_queue[M_count++] = m;
    if (kind) { fondo_signal(); return; }
    if (H.moveQueued) return;  // moves arrive at up to 120 Hz; pages get them at 30
    H.moveQueued = YES;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 33 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ H.moveQueued = NO; fondo_signal(); });
}

void fondo_track_mouse(int32_t on) {
    if (on && !H.mouseMonitor)
        H.mouseMonitor = [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp
                                                                handler:^(NSEvent *e) { mouse_event(e); }];
    if (!on && H.mouseMonitor) { [NSEvent removeMonitor:H.mouseMonitor]; H.mouseMonitor = nil; M_count = 0; }
}

size_t fondo_mouse(FondoMouse *out, size_t cap) {
    size_t n = MIN(M_count, cap);
    memcpy(out, M_queue, n * sizeof *out);
    M_count = 0;
    return n;
}

// ---- actions ---------------------------------------------------------------------------------

static FondoDisplay *display(uint32_t ident) {
    for (FondoDisplay *d in H.displays) if (d.ident == ident) return d;
    return nil;
}

void fondo_pause(uint32_t ident, int32_t paused) {
    display(ident).paused = paused != 0;
    update_playback();
}

// Whether the first frame of a display is ready to be seen.
int32_t fondo_shown(uint32_t ident) {
    FondoDisplay *d = display(ident);
    if (H.kind == K_VIDEO) return ((AVPlayerLayer *)d.content).readyForDisplay;
    if (H.kind == K_SHADER || H.kind == K_CANVAS) return ((FondoLayer *)d.content).shown;
    return d.painted;
}

// A page has drawn.
void fondo_painted(uint32_t ident) { display(ident).painted = YES; }

void fondo_reveal(uint32_t ident) { display(ident).window.alphaValue = 1; }

// Places the content at a rectangle in display pixels, top-left origin.
void fondo_place(uint32_t ident, int32_t x, int32_t y, uint32_t w, uint32_t h, int32_t flip_x, int32_t flip_y) {
    FondoDisplay *d = display(ident);
    if (!d) return;
    double k = d.screen.backingScaleFactor;
    CGRect r = CGRectMake(x / k, d.frame.size.height - (y + (double)h) / k, w / k, h / k);
    if (d.web) { d.web.frame = r; return; }
    CATransform3D t = CATransform3DMakeScale(flip_x ? -1 : 1, flip_y ? -1 : 1, 1);
    still_content(for (CALayer *l in @[d.content, d.frozen ?: d.content]) {
        l.transform = CATransform3DIdentity;
        l.frame = r;
        l.transform = t;
    });
}

// Size of the picture of a shader, and the pixels of it that the display shows.
void fondo_surface(uint32_t ident, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t cw, uint32_t ch) {
    FondoDisplay *d = display(ident);
    ((FondoLayer *)d.content).drawableSize = CGSizeMake(w, h);
    d.cut = CGRectIntersection(CGRectMake(x, y, cw, ch), CGRectMake(0, 0, w, h));
}

// Draws one frame of a shader on a display. `frame` and `params` are its uniforms.
void fondo_draw(uint32_t ident, const uint8_t *frame, size_t nf, const uint8_t *params, size_t np) {
    @autoreleasepool {
        FondoDisplay *d = display(ident);
        id<CAMetalDrawable> t = [(FondoLayer *)d.content nextDrawable];
        if (!t) return;
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = t.texture;
        rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> cb = [H.queue commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
        [enc setRenderPipelineState:H.pipeline];
        MTLScissorRect cut = {(NSUInteger)d.cut.origin.x, (NSUInteger)d.cut.origin.y, (NSUInteger)d.cut.size.width, (NSUInteger)d.cut.size.height};
        if (cut.width && cut.height) [enc setScissorRect:cut];
        [enc setFragmentBytes:frame length:nf atIndex:0];
        [enc setFragmentBytes:params length:np atIndex:1];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb addCompletedHandler:^(id<MTLCommandBuffer> b) {
            atomic_fetch_add(&G_ns, (uint64_t)((b.GPUEndTime - b.GPUStartTime) * 1e9));
            atomic_fetch_add(&G_frames, 1);
        }];
        [cb presentDrawable:t];
        [cb commit];
    }
}

void fondo_stats(FondoStats *out) {
    out->gpu_seconds = (double)atomic_load(&G_ns) / 1e9;
    out->gpu_frames = atomic_load(&G_frames);
}
