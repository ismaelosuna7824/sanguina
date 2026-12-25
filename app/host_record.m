// Recording without a window: textures to draw on, pictures, the pages' snapshot, and manners.
// Textures are retained handles that `fondo_sheet_drop` gives back. Every drawing here is finished when it returns.
#import "host.h"
#import <AVFoundation/AVFoundation.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>
#import <VideoToolbox/VideoToolbox.h>
#import <WebKit/WebKit.h>
#include <pthread/qos.h>
#include <sys/resource.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>

static id<MTLDevice> R_device;
static id<MTLCommandQueue> R_queue;
static id<MTLRenderPipelineState> R_paint, R_shader;
static CGImageSourceRef R_source;
static WKWebView *R_page;
static NSWindow *R_window;

// WebKit asks the window of a page whether somebody sees it. If not, it draws no frames and, half a minute later, the
// process of the page falls to the lowest priority. This one says yes, and is never put on the screen.
@interface FondoUnshown : NSWindow
@end
@implementation FondoUnshown
- (BOOL)isVisible { return YES; }
- (NSWindowOcclusionState)occlusionState { return NSWindowOcclusionStateVisible; }
@end

static volatile sig_atomic_t R_stop;
NSString *fondo_page_clock;

static void on_stop(int s) { (void)s; R_stop = 1; }

// The desktop goes first: threads that this one starts inherit its place, and so do the disk's queues.
void fondo_modest(void) {
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
    setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_UTILITY);
    signal(SIGINT, on_stop);
    signal(SIGTERM, on_stop);
}

int32_t fondo_stopped(void) { return R_stop; }

// Some calls of macOS take many seconds and cannot be stopped. A second after the end of the input or a signal,
// whatever is going on ends here, without the unfinished `folder`.
void fondo_watch(const uint8_t *folder, size_t n) {
    NSString *path = fondo_string(folder, n);
    struct stat st;
    BOOL piped = !fstat(STDIN_FILENO, &st) && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode));
    [NSThread detachNewThreadWithBlock:^{
        for (;;) {
            struct pollfd p = {STDIN_FILENO, 0, 0};
            if (R_stop || (piped && poll(&p, 1, 0) > 0 && p.revents & (POLLHUP | POLLERR))) break;
            usleep(200000);
        }
        sleep(1);
        [NSFileManager.defaultManager removeItemAtPath:path error:nil];
        _exit(1);
    }];
}

// Pixels of the main display, and how many of them make a point.
void fondo_main_display(uint32_t *w, uint32_t *h, float *scale) {
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(CGMainDisplayID());
    *w = m ? (uint32_t)CGDisplayModeGetPixelWidth(m) : 0;
    *h = m ? (uint32_t)CGDisplayModeGetPixelHeight(m) : 0;
    *scale = m && CGDisplayModeGetWidth(m) ? (float)*w / (float)CGDisplayModeGetWidth(m) : 1;
    if (m) CGDisplayModeRelease(m);
}

static id<MTLTexture> texture(uint32_t w, uint32_t h) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModeShared;
    return [R_device newTextureWithDescriptor:d];
}

int32_t fondo_record(const uint8_t *msl, size_t n) {
    @autoreleasepool {
        R_device = MTLCreateSystemDefaultDevice();
        R_queue = [R_device newCommandQueue];
        id<MTLLibrary> lib = [R_device newLibraryWithSource:fondo_string(msl, n) options:nil error:nil];
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"paint_vs"];
        d.fragmentFunction = [lib newFunctionWithName:@"paint_fs"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        if (lib && R_queue) R_paint = [R_device newRenderPipelineStateWithDescriptor:d error:nil];
        return R_paint ? 0 : 2;
    }
}

uint64_t fondo_sheet(uint32_t w, uint32_t h) { @autoreleasepool { return (uint64_t)(__bridge_retained void *)texture(w, h); } }
void fondo_sheet_drop(uint64_t t) { @autoreleasepool { (void)(__bridge_transfer id)(void *)t; } }
void fondo_sheet_size(uint64_t t, uint32_t *w, uint32_t *h) {
    id<MTLTexture> x = (__bridge id<MTLTexture>)(void *)t;
    *w = (uint32_t)x.width; *h = (uint32_t)x.height;
}

static int32_t draw(id<MTLTexture> to, id<MTLRenderPipelineState> how, void (^set)(id<MTLRenderCommandEncoder>)) {
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
    p.colorAttachments[0].texture = to;
    p.colorAttachments[0].loadAction = MTLLoadActionClear;
    p.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    p.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> work = [R_queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [work renderCommandEncoderWithDescriptor:p];
    [e setRenderPipelineState:how];
    set(e);
    [e endEncoding];
    [work commit];
    [work waitUntilCompleted];
    return work.status == MTLCommandBufferStatusCompleted ? 0 : -1;
}

// Draws `from` over black on `to`. `job`: see PAINT_MSL.
int32_t fondo_paint(uint64_t from, uint64_t to, const float *job, size_t n) {
    @autoreleasepool {
        return draw((__bridge id<MTLTexture>)(void *)to, R_paint, ^(id<MTLRenderCommandEncoder> e) {
            [e setVertexBytes:job length:n * sizeof *job atIndex:0];
            [e setFragmentBytes:job length:n * sizeof *job atIndex:0];
            [e setFragmentTexture:(__bridge id<MTLTexture>)(void *)from atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
        });
    }
}

int32_t fondo_record_shader(const uint8_t *msl, size_t len, uint8_t *log, size_t cap) {
    @autoreleasepool {
        NSError *e = nil;
        MTLCompileOptions *o = [MTLCompileOptions new];
        o.mathMode = MTLMathModeSafe;
        id<MTLLibrary> lib = [R_device newLibraryWithSource:fondo_string(msl, len) options:o error:&e];
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"shader_vs"];
        d.fragmentFunction = [lib newFunctionWithName:@"shader_fs"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        if (lib) R_shader = [R_device newRenderPipelineStateWithDescriptor:d error:&e];
        if (R_shader) return 0;
        strlcpy((char *)log, e.localizedDescription.UTF8String ?: "", cap);
        return 8;
    }
}

int32_t fondo_shade(uint64_t to, const uint8_t *frame, size_t nf, const uint8_t *params, size_t np) {
    @autoreleasepool {
        return draw((__bridge id<MTLTexture>)(void *)to, R_shader, ^(id<MTLRenderCommandEncoder> e) {
            [e setFragmentBytes:frame length:nf atIndex:0];
            [e setFragmentBytes:params length:np atIndex:1];
            [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        });
    }
}

// ---- pictures ----------------------------------------------------------------------------------

int32_t fondo_pictures(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h, uint32_t *frames) {
    @autoreleasepool {
        R_source = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:fondo_string(path, n)], NULL);
        if (!R_source) return 3;
        NSDictionary *info = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(R_source, 0, NULL));
        *w = [info[(id)kCGImagePropertyPixelWidth] unsignedIntValue];
        *h = [info[(id)kCGImagePropertyPixelHeight] unsignedIntValue];
        if ([info[(id)kCGImagePropertyOrientation] intValue] >= 5) { uint32_t t = *w; *w = *h; *h = t; }
        *frames = (uint32_t)CGImageSourceGetCount(R_source);
        return *w && *h && *frames ? 0 : 4;
    }
}

double fondo_picture_seconds(uint32_t i) { @autoreleasepool { return fondo_frame_seconds(R_source, i); } }

// sRGB pixels over black.
static uint64_t sheet_of(CGImageRef img) {
    size_t w = CGImageGetWidth(img), h = CGImageGetHeight(img);
    if (!w || !h || w > 16384 || h > 16384) return 0;
    NSMutableData *px = [NSMutableData dataWithLength:w * h * 4];
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef c = px ? CGBitmapContextCreate(px.mutableBytes, w, h, 8, w * 4, srgb, (uint32_t)kCGImageAlphaPremultipliedFirst | (uint32_t)kCGBitmapByteOrder32Little) : NULL;
    CGColorSpaceRelease(srgb);
    if (!c) return 0;
    CGContextSetFillColorWithColor(c, CGColorGetConstantColor(kCGColorBlack));
    CGContextFillRect(c, CGRectMake(0, 0, w, h));
    CGContextDrawImage(c, CGRectMake(0, 0, w, h), img);
    CGContextRelease(c);
    id<MTLTexture> t = texture((uint32_t)w, (uint32_t)h);
    [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:px.bytes bytesPerRow:w * 4];
    return (uint64_t)(__bridge_retained void *)t;
}

// Frame `i` of the pictures, upright, at most `side` pixels long. 0 if it cannot be read.
uint64_t fondo_picture(uint32_t i, uint32_t side) {
    @autoreleasepool {
        NSDictionary *o = @{(id)kCGImageSourceCreateThumbnailFromImageAlways: @YES, (id)kCGImageSourceCreateThumbnailWithTransform: @YES,
                            (id)kCGImageSourceShouldCache: @NO, (id)kCGImageSourceThumbnailMaxPixelSize: @(side)};
        CGImageRef img = CGImageSourceCreateThumbnailAtIndex(R_source, i, (__bridge CFDictionaryRef)o);
        uint64_t t = img ? sheet_of(img) : 0;
        CGImageRelease(img);
        return t;
    }
}

// ---- pages -------------------------------------------------------------------------------------

NSView *fondo_page_shot_view(void) { return R_page; }

// A page of `w` x `h` points. Its window is never put on the screen, but WebKit only loads media for a view that has one.
void fondo_page_open(double w, double h, const uint8_t *clock, size_t n) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        fondo_page_clock = fondo_string(clock, n);
        NSRect frame = NSMakeRect(0, 0, w, h);
        R_window = [[FondoUnshown alloc] initWithContentRect:frame styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:YES];
        R_window.releasedWhenClosed = NO;
        R_page = (WKWebView *)fondo_web_view(frame);
        R_window.contentView = R_page;
    }
}

void fondo_page_wait(double seconds) {
    @autoreleasepool { [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]]; }
}

// Turns the run loop until `*done`, at most `seconds`.
static BOOL wait_until(BOOL *done, double seconds) {
    for (NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds]; !*done && !R_stop && end.timeIntervalSinceNow > 0;)
        @autoreleasepool { [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]]; }
    return *done;
}

// Runs `js`, the body of an async function, in the page. 0 with the number that it answers (true is 1), -1 if it fails
// or takes longer than `seconds`.
int32_t fondo_page_ask(const uint8_t *js, size_t n, double seconds, double *answer) {
    @autoreleasepool {
        __block BOOL done = NO;
        __block double value = NAN;
        [R_page callAsyncJavaScript:fondo_string(js, n) arguments:nil inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:^(id r, NSError *e) {
            if (!e && [r isKindOfClass:NSNumber.class]) value = [r doubleValue];
            done = YES;
        }];
        if (!wait_until(&done, seconds) || isnan(value)) return -1;
        *answer = value;
        return 0;
    }
}

// The page as it is now, `wide` pixels across. The caller releases it.
static CGImageRef snapshot(uint32_t wide) {
    WKSnapshotConfiguration *c = [WKSnapshotConfiguration new];
    c.afterScreenUpdates = YES;
    c.snapshotWidth = @(wide / (NSScreen.mainScreen.backingScaleFactor ?: 1));
    __block CGImageRef img = NULL;
    __block BOOL done = NO, late = NO;
    [R_page takeSnapshotWithConfiguration:c completionHandler:^(NSImage *image, NSError *e) {
        (void)e;
        if (!late) img = CGImageRetain([image CGImageForProposedRect:NULL context:nil hints:nil]);
        done = YES;
    }];
    late = !wait_until(&done, 15);
    return img;
}

uint64_t fondo_page_shot(uint32_t wide) {
    @autoreleasepool {
        CGImageRef img = snapshot(wide);
        uint64_t t = img ? sheet_of(img) : 0;
        CGImageRelease(img);
        return t;
    }
}

// ---- a film of the page ------------------------------------------------------------------------

static AVAssetWriter *R_writer;
static AVAssetWriterInput *R_input;
static AVAssetWriterInputPixelBufferAdaptor *R_adaptor;
static NSMutableData *R_last, *R_now;

int32_t fondo_film(const uint8_t *path, size_t n, uint32_t w, uint32_t h) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:fondo_string(path, n)];
        [NSFileManager.defaultManager removeItemAtURL:url error:nil];
        R_writer = [AVAssetWriter assetWriterWithURL:url fileType:AVFileTypeQuickTimeMovie error:nil];
        R_input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:@{
            AVVideoCodecKey: AVVideoCodecTypeHEVC, AVVideoWidthKey: @(w), AVVideoHeightKey: @(h),
            AVVideoColorPropertiesKey: @{AVVideoColorPrimariesKey: AVVideoColorPrimaries_ITU_R_709_2, AVVideoTransferFunctionKey: AVVideoTransferFunction_IEC_sRGB,
                                         AVVideoYCbCrMatrixKey: AVVideoYCbCrMatrix_ITU_R_709_2},
            // It is compressed again: nothing of the first time may show.
            AVVideoCompressionPropertiesKey: @{AVVideoQualityKey: @0.95, AVVideoAllowFrameReorderingKey: @NO, AVVideoProfileLevelKey: (id)kVTProfileLevel_HEVC_Main10_AutoLevel}}];
        R_input.expectsMediaDataInRealTime = NO;
        R_input.mediaTimeScale = 240000;
        R_adaptor = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:R_input sourcePixelBufferAttributes:@{
            (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA), (id)kCVPixelBufferWidthKey: @(w), (id)kCVPixelBufferHeightKey: @(h),
            (id)kCVPixelBufferIOSurfacePropertiesKey: @{}}];
        if (!R_writer || ![R_writer canAddInput:R_input]) return -1;
        [R_writer addInput:R_input];
        if (![R_writer startWriting]) return -1;
        [R_writer startSessionAtSourceTime:kCMTimeZero];
        return 0;
    }
}

// How far every third pixel of every third row is from the picture before, in the mean of its channels: 0 to 255.
static double changed(const uint8_t *px, size_t row, size_t w, size_t h) {
    size_t n = ((w + 2) / 3) * ((h + 2) / 3) * 4, k = 0;
    if (!R_now || R_now.length != n) R_now = [NSMutableData dataWithLength:n];
    uint8_t *to = R_now.mutableBytes;
    for (size_t y = 0; y < h; y += 3) for (size_t x = 0; x < w; x += 3, k += 4) memcpy(to + k, px + y * row + x * 4, 4);
    uint64_t sum = 0;
    if (R_last.length == n) {
        const uint8_t *was = R_last.bytes;
        for (size_t i = 0; i < n; i++) sum += (uint64_t)abs(to[i] - was[i]);
    }
    NSMutableData *swap = R_last;
    R_last = R_now;
    R_now = swap;
    return (double)sum / (double)n * 4 / 3;
}

static CVPixelBufferPoolRef R_pool;
static size_t R_wide, R_high;

// The size of the pictures of the page.
void fondo_page_size(uint32_t w, uint32_t h) {
    CVPixelBufferPoolRelease(R_pool);
    R_pool = NULL;
    R_wide = w; R_high = h;
    NSDictionary *how = @{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA), (id)kCVPixelBufferWidthKey: @(w), (id)kCVPixelBufferHeightKey: @(h),
                          (id)kCVPixelBufferIOSurfacePropertiesKey: @{}, (id)kCVPixelBufferMetalCompatibilityKey: @YES};
    CVPixelBufferPoolCreate(NULL, NULL, (__bridge CFDictionaryRef)how, &R_pool);
}

// The page as it is, in the numbers of sRGB: a retained CVPixelBuffer that `fondo_picture_drop` gives back, or 0.
// `change`: how far it is from the one before.
uint64_t fondo_page_picture(double *change) {
    @autoreleasepool {
        CGImageRef img = snapshot((uint32_t)R_wide);
        CVPixelBufferRef b = NULL;
        if (img && R_pool) CVPixelBufferPoolCreatePixelBuffer(NULL, R_pool, &b);
        if (!b) { CGImageRelease(img); return 0; }
        CVPixelBufferLockBaseAddress(b, 0);
        uint8_t *px = CVPixelBufferGetBaseAddress(b);
        size_t row = CVPixelBufferGetBytesPerRow(b);
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef c = CGBitmapContextCreate(px, R_wide, R_high, 8, row, srgb, (uint32_t)kCGImageAlphaNoneSkipFirst | (uint32_t)kCGBitmapByteOrder32Little);
        CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
        CGContextDrawImage(c, CGRectMake(0, 0, R_wide, R_high), img);
        CGContextRelease(c);
        CGImageRelease(img);
        CVBufferSetAttachment(b, kCVImageBufferCGColorSpaceKey, srgb, kCVAttachmentMode_ShouldPropagate);
        CGColorSpaceRelease(srgb);
        *change = changed(px, row, R_wide, R_high);
        CVPixelBufferUnlockBaseAddress(b, 0);
        return (uint64_t)(void *)b;
    }
}

void fondo_picture_drop(uint64_t picture) { CVPixelBufferRelease((CVPixelBufferRef)(void *)picture); }

// Puts a picture in the film at `seconds`.
int32_t fondo_film_add(uint64_t picture, double seconds) {
    @autoreleasepool {
        while (!R_input.readyForMoreMediaData && R_writer.status == AVAssetWriterStatusWriting && !R_stop) usleep(1000);
        return [R_adaptor appendPixelBuffer:(CVPixelBufferRef)(void *)picture withPresentationTime:CMTimeMake(llround(seconds * 240000), 240000)] ? 0 : -1;
    }
}

static AVAssetReader *R_reader;
static AVAssetReaderTrackOutput *R_output;

// Reads a film of ours from its beginning.
int32_t fondo_film_open(const uint8_t *path, size_t n) {
    @autoreleasepool {
        AVURLAsset *asset = [AVURLAsset assetWithURL:[NSURL fileURLWithPath:fondo_string(path, n)]];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block AVAssetTrack *track = nil;
        [asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *all, NSError *e) { (void)e; track = all.firstObject; dispatch_semaphore_signal(done); }];
        dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC));
        if (!track) return -1;
        R_reader = [AVAssetReader assetReaderWithAsset:asset error:nil];
        R_output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:@{
            (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA), (id)kCVPixelBufferIOSurfacePropertiesKey: @{}, (id)kCVPixelBufferMetalCompatibilityKey: @YES}];
        R_output.alwaysCopiesSampleData = NO;
        [R_reader addOutput:R_output];
        return [R_reader startReading] ? 0 : -1;
    }
}

// The next picture of the film, for `fondo_picture_drop`; 0 at its end.
uint64_t fondo_film_next(void) {
    @autoreleasepool {
        CMSampleBufferRef s = [R_output copyNextSampleBuffer];
        if (!s) return 0;
        CVPixelBufferRef b = CVPixelBufferRetain(CMSampleBufferGetImageBuffer(s));
        CFRelease(s);
        return (uint64_t)(void *)b;
    }
}

void fondo_film_close(void) { @autoreleasepool { [R_reader cancelReading]; R_reader = nil; R_output = nil; } }

// Whether the page shows more than one colour.
int32_t fondo_page_draws(void) {
    @autoreleasepool {
        CGImageRef img = snapshot(256);
        if (!img) return 0;
        uint32_t px[64 * 64] = {0};
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef c = CGBitmapContextCreate(px, 64, 64, 8, 256, srgb, (uint32_t)kCGImageAlphaNoneSkipFirst | (uint32_t)kCGBitmapByteOrder32Little);
        CGContextDrawImage(c, CGRectMake(0, 0, 64, 64), img);
        CGContextRelease(c);
        CGColorSpaceRelease(srgb);
        CGImageRelease(img);
        for (int i = 1; i < 64 * 64; i++) for (int k = 0; k < 24; k += 8) if (abs((int)(px[i] >> k & 255) - (int)(px[0] >> k & 255)) > 6) return 1;
        return 0;
    }
}

// Ends the film; `seconds` is when its last picture ends.
int32_t fondo_film_end(double seconds) {
    @autoreleasepool {
        [R_input markAsFinished];
        [R_writer endSessionAtSourceTime:CMTimeMake(llround(seconds * 240000), 240000)];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [R_writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        BOOL ok = R_writer.status == AVAssetWriterStatusCompleted;
        R_writer = nil; R_input = nil; R_adaptor = nil;
        return ok ? 0 : -1;
    }
}

void fondo_page_close(void) { @autoreleasepool { [R_page stopLoading]; R_page = nil; R_window = nil; R_last = R_now = nil; CVPixelBufferPoolRelease(R_pool); R_pool = NULL; } }
