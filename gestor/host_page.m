// The window and the web view that draws the interface.
#import "host.h"
#import <AVFoundation/AVFoundation.h>
#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>

// The address of the interface, from the first page that is opened.
static NSURL *home;
// The same limit as `MAX_REQUEST_BYTES`.
static const NSUInteger maxMessage = 8388608;

@interface GestorPage : NSObject <WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler, WKURLSchemeHandler, NSWindowDelegate>
@end

// Takes files that are dropped anywhere on the page.
@interface GestorView : WKWebView
@end

static NSWindow *window;
static GestorView *view;
static GestorPage *page;
static NSMutableDictionary<NSNumber *, id<WKURLSchemeTask>> *waiting;
static uint64_t lastRequest;
static dispatch_queue_t readers;

static BOOL isOurs(NSURL *u) { return [u.scheme isEqualToString:home.scheme] && [u.host isEqualToString:home.host]; }

@implementation GestorView
static NSArray<NSURL *> *filesIn(id<NSDraggingInfo> info) {
    return [info.draggingPasteboard readObjectsForClasses:@[ NSURL.class ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}] ?: @[];
}
static void dragging(BOOL over) {
    static BOOL last;
    if (over == last) return;
    last = over;
    gestor_post(GestorDragging, over, nil);
    gestor_wake();
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
    if (!filesIn(info).count) return [super draggingEntered:info];
    dragging(YES);
    return NSDragOperationCopy;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info { return filesIn(info).count ? NSDragOperationCopy : [super draggingUpdated:info]; }
- (void)draggingExited:(id<NSDraggingInfo>)info {
    dragging(NO);
    [super draggingExited:info];
}
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)info { return filesIn(info).count ? YES : [super prepareForDragOperation:info]; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    NSMutableArray<NSString *> *paths = [NSMutableArray array];
    for (NSURL *u in filesIn(info)) if (u.path) [paths addObject:u.path];
    dragging(NO);
    if (!paths.count) return [super performDragOperation:info];
    gestor_post(GestorDropped, 0, gestor_joined(paths));
    gestor_wake();
    return YES;
}
@end

@implementation GestorPage
- (void)userContentController:(WKUserContentController *)c didReceiveScriptMessage:(WKScriptMessage *)m {
    (void)c;
    if (!m.frameInfo.isMainFrame || !isOurs(m.frameInfo.request.URL) || ![m.body isKindOfClass:NSString.class]) return;
    NSString *text = m.body;
    if (text.length > maxMessage) return;
    gestor_post(GestorMessage, 0, [text dataUsingEncoding:NSUTF8StringEncoding]);
    gestor_wake();
}

- (void)webView:(WKWebView *)w startURLSchemeTask:(id<WKURLSchemeTask>)task {
    (void)w;
    NSURL *u = task.request.URL;
    if (!isOurs(u) || (task.request.HTTPMethod && ![task.request.HTTPMethod isEqualToString:@"GET"])) {
        [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorUnsupportedURL userInfo:nil]];
        return;
    }
    waiting[@(++lastRequest)] = task;
    NSString *path = [NSURLComponents componentsWithURL:u resolvingAgainstBaseURL:NO].percentEncodedPath ?: @"";
    if ([path hasPrefix:@"/"]) path = [path substringFromIndex:1];
    gestor_post(GestorWanted, lastRequest, gestor_joined(@[ path, u.query ?: @"" ]));
    gestor_wake();
}
- (void)webView:(WKWebView *)w stopURLSchemeTask:(id<WKURLSchemeTask>)task {
    (void)w;
    for (NSNumber *k in [waiting allKeysForObject:task]) [waiting removeObjectForKey:k];
}

// The page never leaves its own address; other sites open in the browser, through a message.
- (void)webView:(WKWebView *)w decidePolicyForNavigationAction:(WKNavigationAction *)a decisionHandler:(void (^)(WKNavigationActionPolicy))decide {
    (void)w;
    // Nor for a file of its own: a picture is shown by the page, never opened as a document.
    BOOL page = isOurs(a.request.URL) && [a.request.URL.path isEqualToString:home.path];
    decide(page && !a.shouldPerformDownload ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (WKWebView *)webView:(WKWebView *)w createWebViewWithConfiguration:(WKWebViewConfiguration *)c forNavigationAction:(WKNavigationAction *)a windowFeatures:(WKWindowFeatures *)f {
    (void)w;
    (void)c;
    (void)a;
    (void)f;
    return nil;
}
- (void)webView:(WKWebView *)w didFinishNavigation:(WKNavigation *)n {
    (void)w;
    (void)n;
    // Shown only now: an empty window would flash.
    [window makeKeyAndOrderFront:nil];
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)w {
    (void)w;
    gestor_post(GestorPageLost, 0, nil);
    gestor_wake();
}

- (BOOL)windowShouldClose:(NSWindow *)w {
    (void)w;
    gestor_post(GestorClosed, 0, nil);
    gestor_wake();
    dispatch_async(dispatch_get_main_queue(), ^{ extern void gestor_window_close(void); gestor_window_close(); });
    return NO;
}
@end

// Ends the web view with its processes, so that a closed window costs nothing.
void gestor_window_close(void) {
    @autoreleasepool {
        if (!window) return;
        [waiting removeAllObjects];
        [view.configuration.userContentController removeAllScriptMessageHandlers];
        view.navigationDelegate = nil;
        view.UIDelegate = nil;
        [view stopLoading];
        [view removeFromSuperview];
        view = nil;
        window.delegate = nil;
        [window orderOut:nil];
        [window close];
        window = nil;
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    }
}

void gestor_window_open(const uint8_t *url, size_t urlLen, const uint8_t *title, size_t titleLen) {
    @autoreleasepool {
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp activateIgnoringOtherApps:YES];
        if (window) {
            if (window.miniaturized) [window deminiaturize:nil];
            [window makeKeyAndOrderFront:nil];
            return;
        }
        if (!page) {
            page = [GestorPage new];
            waiting = [NSMutableDictionary dictionary];
            readers = dispatch_queue_create("gestor.readers", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_CONCURRENT, QOS_CLASS_USER_INITIATED, 0));
        }
        home = [NSURL URLWithString:gestor_text(url, urlLen)];
        WKWebViewConfiguration *config = [WKWebViewConfiguration new];
        // The page keeps nothing itself.
        config.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
        [config setURLSchemeHandler:page forURLScheme:home.scheme];
        [config.userContentController addScriptMessageHandler:page name:@"gestor"];
        NSString *bridge = @"window.ipc={postMessage:t=>window.webkit.messageHandlers.gestor.postMessage(String(t))};";
        [config.userContentController addUserScript:[[WKUserScript alloc] initWithSource:bridge injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
        config.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeAudio;

        NSRect frame = NSMakeRect(0, 0, 1360, 860);
        window = [[NSWindow alloc] initWithContentRect:frame
                                             styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                               backing:NSBackingStoreBuffered defer:YES];
        window.releasedWhenClosed = NO;
        window.title = gestor_text(title, titleLen);
        window.contentMinSize = NSMakeSize(960, 600);
        window.delegate = page;
        // The interface has one look, dark on flat black, and the title bar belongs to it.
        NSColor *ground = [NSColor colorWithSRGBRed:10 / 255.0 green:10 / 255.0 blue:10 / 255.0 alpha:1];
        window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        window.titlebarAppearsTransparent = YES;
        // The page shows the name.
        window.titleVisibility = NSWindowTitleHidden;
        window.backgroundColor = ground;
        view = [[GestorView alloc] initWithFrame:frame configuration:config];
        view.navigationDelegate = page;
        view.UIDelegate = page;
        view.allowsMagnification = NO;
        view.underPageBackgroundColor = ground;
        window.contentView = view;
        [window center];
        [view loadRequest:[NSURLRequest requestWithURL:home]];
    }
}

// 0 without a window, 1 when nobody can see it, 2 when somebody can.
int32_t gestor_window_state(void) {
    if (!window) return 0;
    return window.occlusionState & NSWindowOcclusionStateVisible ? 2 : 1;
}

int64_t gestor_window_number(void) { return window ? window.windowNumber : 0; }

void gestor_run_script(const uint8_t *js, size_t len) {
    @autoreleasepool {
        [view evaluateJavaScript:gestor_text(js, len) completionHandler:nil];
    }
}

// ---- answers -----------------------------------------------------------------------------------------

static void answer(uint64_t request, NSInteger status, NSString *mime, NSString *cache, NSString *policy, NSData *body) {
    id<WKURLSchemeTask> task = waiting[@(request)];
    // The page no longer wants it.
    if (!task) return;
    [waiting removeObjectForKey:@(request)];
    NSMutableDictionary *headers = [@{
        @"Content-Type" : mime,
        @"Cache-Control" : cache,
        @"Content-Length" : [NSString stringWithFormat:@"%lu", (unsigned long)body.length],
        @"X-Content-Type-Options" : @"nosniff",
    } mutableCopy];
    if (policy.length) headers[@"Content-Security-Policy"] = policy;
    [task didReceiveResponse:[[NSHTTPURLResponse alloc] initWithURL:task.request.URL statusCode:status HTTPVersion:@"HTTP/1.1" headerFields:headers]];
    if (body.length) [task didReceiveData:body];
    [task didFinish];
}

void gestor_answer_error(uint64_t request, int32_t status) {
    @autoreleasepool {
        answer(request, status, @"text/plain; charset=utf-8", @"no-store", nil, [@"Not available" dataUsingEncoding:NSUTF8StringEncoding]);
    }
}

void gestor_answer_file(uint64_t request, const uint8_t *path, size_t pathLen, const uint8_t *mime, size_t mimeLen, const uint8_t *cache, size_t cacheLen, const uint8_t *policy, size_t policyLen, uint64_t max) {
    @autoreleasepool {
        NSString *p = gestor_text(path, pathLen), *m = gestor_text(mime, mimeLen), *c = gestor_text(cache, cacheLen), *rules = gestor_text(policy, policyLen);
        dispatch_async(readers, ^{
            NSNumber *size = [NSFileManager.defaultManager attributesOfItemAtPath:p error:nil][NSFileSize];
            NSData *body = size && size.unsignedLongLongValue <= max ? [NSData dataWithContentsOfFile:p options:NSDataReadingMappedIfSafe error:nil] : nil;
            dispatch_async(dispatch_get_main_queue(), ^{ body ? answer(request, 200, m, c, rules, body) : gestor_answer_error(request, 404); });
        });
    }
}

// A picture of at most `side` pixels, or the frame at one second of a video.
static CGImageRef smallPicture(NSString *path, CGFloat side) CF_RETURNS_RETAINED {
    NSURL *url = [NSURL fileURLWithPath:path];
    CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url, NULL);
    if (source) {
        NSDictionary *options = @{
            (id)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
            (id)kCGImageSourceCreateThumbnailWithTransform : @YES,
            (id)kCGImageSourceThumbnailMaxPixelSize : @(side),
        };
        // Animations often start with a black frame.
        size_t frames = CGImageSourceGetCount(source);
        CGImageRef image = frames ? CGImageSourceCreateThumbnailAtIndex(source, frames / 4, (__bridge CFDictionaryRef)options) : NULL;
        CFRelease(source);
        if (image) return image;
    }
    AVURLAsset *asset = [AVURLAsset assetWithURL:url];
    AVAssetImageGenerator *generator = [AVAssetImageGenerator assetImageGeneratorWithAsset:asset];
    generator.appliesPreferredTrackTransform = YES;
    generator.maximumSize = CGSizeMake(side, side);
    // Videos often start in black.
    for (NSNumber *at in @[ @1.0, @0.0 ]) {
        __block CGImageRef image = NULL;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [generator generateCGImageAsynchronouslyForTime:CMTimeMakeWithSeconds(at.doubleValue, 600)
                                      completionHandler:^(CGImageRef frame, CMTime t, NSError *e) {
                                          (void)t;
                                          (void)e;
                                          image = CGImageRetain(frame);
                                          dispatch_semaphore_signal(done);
                                      }];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        if (image) return image;
    }
    return NULL;
}

void gestor_answer_thumb(uint64_t request, const uint8_t *path, size_t pathLen, const uint8_t *cached, size_t cachedLen, const uint8_t *cache, size_t cacheLen) {
    @autoreleasepool {
        NSString *p = gestor_text(path, pathLen), *kept = gestor_text(cached, cachedLen), *c = gestor_text(cache, cacheLen);
        dispatch_async(readers, ^{
            NSData *body = [NSData dataWithContentsOfFile:kept];
            if (!body) {
                CGImageRef image = smallPicture(p, 640);
                if (image) {
                    NSMutableData *jpeg = [NSMutableData data];
                    CGImageDestinationRef to = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)jpeg, (__bridge CFStringRef)UTTypeJPEG.identifier, 1, NULL);
                    CGImageDestinationAddImage(to, image, (__bridge CFDictionaryRef) @{(id)kCGImageDestinationLossyCompressionQuality : @0.84});
                    if (CGImageDestinationFinalize(to)) body = jpeg;
                    CFRelease(to);
                    CGImageRelease(image);
                    [body writeToFile:kept options:NSDataWritingAtomic error:nil];
                }
            }
            dispatch_async(dispatch_get_main_queue(), ^{ body ? answer(request, 200, @"image/jpeg", c, nil, body) : gestor_answer_error(request, 404); });
        });
    }
}
