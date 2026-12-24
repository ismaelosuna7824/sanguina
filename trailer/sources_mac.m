// What the film shows: pictures, frames of videos, the canvas of a web wallpaper, and the name of this computer.
#import <AppKit/AppKit.h>
#import <AVFoundation/AVFoundation.h>
#import <ImageIO/ImageIO.h>
#import <IOKit/IOKitLib.h>
#import <WebKit/WebKit.h>
#include <sys/sysctl.h>
#include "trailer.h"

// Draws into rows of RGBA8 of the size asked for. With `space` NULL the numbers of the picture stay as they are.
static int32_t draw(CGImageRef im, CGColorSpaceRef space, uint32_t w, uint32_t h, uint8_t *out, size_t n) {
    if (!im || n != (size_t)w * h * 4) { trailer_error = @"a picture of the wrong size"; return -1; }
    CGColorSpaceRef own = CGImageGetColorSpace(im);
    if (!space) space = own && CGColorSpaceGetModel(own) == kCGColorSpaceModelRGB ? own : NULL;
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    memset(out, 0, n);
    CGContextRef c = CGBitmapContextCreate(out, w, h, 8, (size_t)w * 4, space ?: srgb, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(srgb);
    if (!c) { trailer_error = @"a picture that cannot be drawn"; return -1; }
    CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
    CGContextDrawImage(c, CGRectMake(0, 0, w, h), im);
    CGContextRelease(c);
    return 0;
}

// Captures come in the colors of the display they were taken from, and leave in sRGB.
int32_t trailer_picture(const uint8_t *path, size_t n, uint32_t w, uint32_t h, uint8_t *out, size_t size) {
    @autoreleasepool {
        NSString *file = trailer_text(path, n);
        CGImageSourceRef s = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:file], NULL);
        CGImageRef im = s ? CGImageSourceCreateImageAtIndex(s, 0, NULL) : NULL;
        if (s) CFRelease(s);
        if (!im) { trailer_error = [NSString stringWithFormat:@"cannot read %@", file]; return -1; }
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        int32_t r = draw(im, srgb, w, h, out, size);
        CGColorSpaceRelease(srgb);
        CGImageRelease(im);
        return r;
    }
}

// ---- videos ----------------------------------------------------------------------------------------

uint64_t trailer_clip_open(const uint8_t *path, size_t n) {
    @autoreleasepool {
        NSString *file = trailer_text(path, n);
        AVAsset *a = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:file] options:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        BOOL has = [a tracksWithMediaType:AVMediaTypeVideo].count > 0;
#pragma clang diagnostic pop
        if (!has) { trailer_error = [NSString stringWithFormat:@"no video in %@", file]; return 0; }
        AVAssetImageGenerator *g = [AVAssetImageGenerator assetImageGeneratorWithAsset:a];
        g.requestedTimeToleranceBefore = g.requestedTimeToleranceAfter = kCMTimeZero;
        return (uint64_t)(__bridge_retained void *)g;
    }
}

// The frame that is on screen at `seconds`, with its own numbers: the film has the same color space.
int32_t trailer_clip_frame(uint64_t clip, double seconds, uint32_t w, uint32_t h, uint8_t *out, size_t size) {
    @autoreleasepool {
        AVAssetImageGenerator *g = (__bridge AVAssetImageGenerator *)(void *)clip;
        __block CGImageRef im = NULL;
        __block NSString *why = nil;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [g generateCGImageAsynchronouslyForTime:CMTimeMakeWithSeconds(seconds, 60000) completionHandler:^(CGImageRef i, CMTime at, NSError *e) {
            (void)at;
            im = i ? CGImageRetain(i) : NULL;
            why = e.localizedDescription;
            dispatch_semaphore_signal(done);
        }];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        if (!im) { trailer_error = why ?: @"no frame"; return -1; }
        int32_t r = draw(im, NULL, w, h, out, size);
        CGImageRelease(im);
        return r;
    }
}

void trailer_clip_close(uint64_t clip) { (void)(__bridge_transfer AVAssetImageGenerator *)(void *)clip; }

// ---- web wallpapers ----------------------------------------------------------------------------------

// The page draws when it is told to, on a clock that only we move, and its random numbers are always the same.
static NSString *const CLOCK = @"(()=>{let now=0,id=0,seed=1;const waiting=new Map();"
    "performance.now=()=>now;Date.now=()=>now;"
    "Math.random=()=>{seed=(seed*48271)%2147483647;return seed/2147483647};"
    "window.requestAnimationFrame=f=>{waiting.set(++id,f);return id};window.cancelAnimationFrame=i=>waiting.delete(i);"
    "window.wallpaperRegisterAudioListener=()=>{};"
    "window.__advance=n=>{for(let i=0;i<n;i++){now+=1000/60;const all=[...waiting.values()];waiting.clear();for(const f of all)f(now)}"
    "return document.querySelector('canvas').toDataURL('image/png').slice(22)}})()";

@interface Page : NSObject <WKNavigationDelegate> {
@public
    WKWebView *web;
    NSWindow *window;
    int loaded;
}
@end
@implementation Page
- (void)webView:(WKWebView *)w didFinishNavigation:(WKNavigation *)n { (void)w; (void)n; loaded = 1; }
- (void)webView:(WKWebView *)w didFailNavigation:(WKNavigation *)n withError:(NSError *)e { (void)w; (void)n; trailer_error = e.localizedDescription; loaded = -1; }
- (void)webView:(WKWebView *)w didFailProvisionalNavigation:(WKNavigation *)n withError:(NSError *)e { [self webView:w didFailNavigation:n withError:e]; }
@end

// Runs the main loop until `*flag` is set, 20 seconds at most.
static BOOL wait_for(int *flag) {
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:20];
    while (!*flag && end.timeIntervalSinceNow > 0) [NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
    return *flag > 0;
}

uint64_t trailer_page_open(const uint8_t *path, size_t n, uint32_t w, uint32_t h) {
    @autoreleasepool {
        [NSApplication.sharedApplication setActivationPolicy:NSApplicationActivationPolicyProhibited];
        NSURL *url = [NSURL fileURLWithPath:trailer_text(path, n)];
        WKWebViewConfiguration *c = [WKWebViewConfiguration new];
        [c.userContentController addUserScript:[[WKUserScript alloc] initWithSource:CLOCK injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
        Page *p = [Page new];
        p->window = [[NSWindow alloc] initWithContentRect:NSMakeRect(-9000, 0, w, h) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
        p->window.releasedWhenClosed = NO;
        p->web = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, w, h) configuration:c];
        p->web.navigationDelegate = p;
        p->window.contentView = p->web;
        [p->web loadFileURL:url allowingReadAccessToURL:url.URLByDeletingLastPathComponent];
        if (!wait_for(&p->loaded)) { trailer_error = trailer_error ?: @"the page did not load"; return 0; }
        return (uint64_t)(__bridge_retained void *)p;
    }
}

// Lets `steps` sixtieths of a second go by and reads the canvas.
int32_t trailer_page_advance(uint64_t page, uint32_t steps, uint32_t w, uint32_t h, uint8_t *out, size_t size) {
    @autoreleasepool {
        Page *p = (__bridge Page *)(void *)page;
        __block NSString *png = nil;
        __block int done = 0;
        [p->web evaluateJavaScript:[NSString stringWithFormat:@"__advance(%u)", steps] completionHandler:^(id r, NSError *e) {
            png = [r isKindOfClass:NSString.class] ? r : nil;
            if (!png) trailer_error = e.localizedDescription ?: @"the page has no canvas";
            done = png ? 1 : -1;
        }];
        if (!wait_for(&done)) return -1;
        NSData *d = [[NSData alloc] initWithBase64EncodedString:png options:0];
        CGImageSourceRef s = d ? CGImageSourceCreateWithData((__bridge CFDataRef)d, NULL) : NULL;
        CGImageRef im = s ? CGImageSourceCreateImageAtIndex(s, 0, NULL) : NULL;
        if (s) CFRelease(s);
        int32_t r = draw(im, NULL, w, h, out, size);
        CGImageRelease(im);
        return r;
    }
}

void trailer_page_close(uint64_t page) { @autoreleasepool { Page *p = (__bridge_transfer Page *)(void *)page; [p->window close]; } }

// ---- this computer -----------------------------------------------------------------------------------

// Such as `MacBook Pro, Apple M4 Pro, macOS 27.2.1`.
uint64_t trailer_machine(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSString *model = nil;
        io_registry_entry_t product = IORegistryEntryFromPath(kIOMainPortDefault, "IODeviceTree:/product");
        if (product) {
            NSData *d = CFBridgingRelease(IORegistryEntryCreateCFProperty(product, CFSTR("product-name"), NULL, 0));
            if ([d isKindOfClass:NSData.class]) model = [NSString stringWithUTF8String:d.bytes];
            IOObjectRelease(product);
        }
        // `MacBook Pro (14-inch, Nov 2024)`: the rest does not fit in a line.
        model = [[model componentsSeparatedByString:@" ("].firstObject copy];
        char chip[128] = "";
        size_t n = sizeof chip;
        sysctlbyname("machdep.cpu.brand_string", chip, &n, NULL, 0);
        NSOperatingSystemVersion v = NSProcessInfo.processInfo.operatingSystemVersion;
        NSString *system = [NSString stringWithFormat:v.patchVersion ? @"macOS %ld.%ld.%ld" : @"macOS %ld.%ld", (long)v.majorVersion, (long)v.minorVersion, (long)v.patchVersion];
        NSData *d = [[NSString stringWithFormat:@"%@, %s, %@", model.length ? model : @"Mac", chip, system] dataUsingEncoding:NSUTF8StringEncoding];
        size_t k = MIN(d.length, cap);
        memcpy(out, d.bytes, k);
        return k;
    }
}
