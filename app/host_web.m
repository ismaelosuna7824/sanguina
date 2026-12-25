// WKWebView wallpapers: one page per display, served from its own folder over frame://localhost/.
#import "host.h"
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <WebKit/WebKit.h>
#include <sys/stat.h>

// Media loaders ask for `bytes=0-` of files that can be gigabytes long; they ask for the rest later.
static const uint64_t MAX_RANGE = 8ull << 20, MAX_WHOLE = 64ull << 20;

@interface FondoWeb : NSObject <WKURLSchemeHandler, WKScriptMessageHandler, WKNavigationDelegate>
@property NSString *root;  // canonical
@property NSString *entry;
@property NSData *page;    // served as the entry when the wallpaper has no page of its own
@property NSString *preload;
@property NSMutableArray<NSArray *> *inbox;  // display and text
@property NSMutableSet<id<WKURLSchemeTask>> *live;
@property dispatch_queue_t io;
@property BOOL redirects, wasRefused, wentAway;
@end

static FondoWeb *W;

static NSString *mime(NSString *path) {
    NSString *ext = path.pathExtension.lowercaseString;
    NSDictionary *fixed = @{@"html": @"text/html; charset=utf-8", @"htm": @"text/html; charset=utf-8",
        @"js": @"application/javascript; charset=utf-8", @"mjs": @"application/javascript; charset=utf-8",
        @"css": @"text/css; charset=utf-8", @"json": @"application/json; charset=utf-8",
        @"glsl": @"text/plain; charset=utf-8", @"vert": @"text/plain; charset=utf-8", @"frag": @"text/plain; charset=utf-8",
        @"txt": @"text/plain; charset=utf-8", @"wasm": @"application/wasm", @"webm": @"video/webm", @"ogg": @"audio/ogg",
        @"woff": @"font/woff", @"woff2": @"font/woff2", @"ico": @"image/x-icon"};
    return fixed[ext] ?: [UTType typeWithFilenameExtension:ext].preferredMIMEType ?: @"application/octet-stream";
}

// The canonical path of `relative`, or nil when it is missing; *forbidden when it leaves the folder.
static NSString *resolve(NSString *root, NSString *relative, BOOL *forbidden) {
    for (NSString *part in [relative componentsSeparatedByString:@"/"])
        if ([part isEqualToString:@".."]) { *forbidden = YES; return nil; }
    char real[PATH_MAX];
    if (!realpath([root stringByAppendingPathComponent:relative].fileSystemRepresentation, real)) return nil;
    NSString *path = [NSFileManager.defaultManager stringWithFileSystemRepresentation:real length:strlen(real)];
    if (![path hasPrefix:[root stringByAppendingString:@"/"]]) { *forbidden = YES; return nil; }
    return path;
}

static BOOL parse_range(NSString *value, uint64_t length, uint64_t *start, uint64_t *end) {
    unsigned long long a = 0, b = 0;
    int used = 0;
    const char *s = value.UTF8String;
    if (!s || !length) return NO;
    if (sscanf(s, "bytes=%llu-%llu%n", &a, &b, &used) == 2 && !s[used]) { *start = a; *end = MIN(b, length - 1); }
    else if (used = 0, sscanf(s, "bytes=%llu-%n", &a, &used) == 1 && used && !s[used]) { *start = a; *end = length - 1; }
    else if (used = 0, sscanf(s, "bytes=-%llu%n", &b, &used) == 1 && used && !s[used]) { *start = b > length ? 0 : length - b; *end = length - 1; }
    else return NO;
    return *start <= *end;
}

@implementation FondoWeb
- (void)reply:(id<WKURLSchemeTask>)task status:(NSInteger)code headers:(NSDictionary *)h body:(NSData *)body {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (![self.live containsObject:task]) return;  // stopped meanwhile: answering would throw
        [self.live removeObject:task];
        NSMutableDictionary *all = [@{@"Access-Control-Allow-Origin": @"*", @"Content-Length": @(body.length).stringValue} mutableCopy];
        [all addEntriesFromDictionary:h];
        [task didReceiveResponse:[[NSHTTPURLResponse alloc] initWithURL:task.request.URL statusCode:code HTTPVersion:@"HTTP/1.1" headerFields:all]];
        [task didReceiveData:body];
        [task didFinish];
    });
}
- (void)webView:(WKWebView *)v startURLSchemeTask:(id<WKURLSchemeTask>)task {
    (void)v;
    [self.live addObject:task];
    NSString *path = task.request.URL.path ?: @"/", *range = [task.request valueForHTTPHeaderField:@"Range"];
    while ([path hasPrefix:@"/"]) path = [path substringFromIndex:1];
    if (!path.length) path = @"index.html";
    if (self.page && [path isEqualToString:self.entry]) {
        [self reply:task status:200 headers:@{@"Content-Type": @"text/html; charset=utf-8"} body:self.page];
        return;
    }
    dispatch_async(self.io, ^{
        BOOL forbidden = NO;
        NSString *file = resolve(self.root, path, &forbidden);
        struct stat st;
        // Checked before opening: opening a named pipe blocks until something writes to it.
        if (!file || stat(file.fileSystemRepresentation, &st) || !S_ISREG(st.st_mode)) {
            [self reply:task status:forbidden ? 403 : 404 headers:@{} body:NSData.data];
            return;
        }
        uint64_t length = (uint64_t)st.st_size, a = 0, b = 0;
        BOOL part = range && parse_range(range, length, &a, &b);
        if (!part && length > MAX_WHOLE) { part = YES; a = 0; b = length - 1; }
        NSMutableDictionary *h = [@{@"Content-Type": mime(file), @"Accept-Ranges": @"bytes"} mutableCopy];
        NSFileHandle *f = [NSFileHandle fileHandleForReadingAtPath:file];
        NSData *body = nil;
        if (part) {
            b = MIN(b, a + MAX_RANGE - 1);
            if ([f seekToOffset:a error:nil]) body = [f readDataUpToLength:(NSUInteger)(b - a + 1) error:nil];
            h[@"Content-Range"] = [NSString stringWithFormat:@"bytes %llu-%llu/%llu", a, b, length];
        } else {
            body = [f readDataUpToLength:(NSUInteger)length error:nil];
        }
        [f closeAndReturnError:nil];
        [self reply:task status:body ? (part ? 206 : 200) : 404 headers:body ? h : @{} body:body ?: NSData.data];
    });
}
- (void)webView:(WKWebView *)v stopURLSchemeTask:(id<WKURLSchemeTask>)task { (void)v; [self.live removeObject:task]; }
- (void)userContentController:(WKUserContentController *)c didReceiveScriptMessage:(WKScriptMessage *)m {
    (void)c;
    // Bounded: a page that floods messages must not grow our memory.
    if ([m.body isKindOfClass:NSString.class] && self.inbox.count < 256) [self.inbox addObject:@[@(fondo_display_of(m.webView)), m.body]];
    fondo_signal();
}
// The page stays where it is unless the user lets wallpapers go to other sites.
- (void)webView:(WKWebView *)v decidePolicyForNavigationAction:(WKNavigationAction *)a decisionHandler:(void (^)(WKNavigationActionPolicy))decide {
    (void)v;
    NSString *scheme = a.request.URL.scheme.lowercaseString;
    BOOL own = !a.targetFrame.mainFrame || [@[@"frame", @"about", @"blob", @"data"] containsObject:scheme ?: @""];
    BOOL away = !own && [scheme isEqualToString:@"https"] && self.redirects;
    if (away) self.wentAway = YES;
    if (!own && !away) self.wasRefused = YES;
    decide(own || away ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)v { [v reload]; }
@end

NSView *fondo_web_view(NSRect frame) {
    WKWebViewConfiguration *c = [WKWebViewConfiguration new];
    c.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
    c.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
    [c setURLSchemeHandler:W forURLScheme:@"frame"];
    [c.userContentController addScriptMessageHandler:W name:@"ipc"];
    if (fondo_page_clock.length)
        [c.userContentController addUserScript:[[WKUserScript alloc] initWithSource:fondo_page_clock injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:NO]];
    NSString *ipc = @"window.ipc={postMessage:function(s){window.webkit.messageHandlers.ipc.postMessage(String(s));}};\n";
    [c.userContentController addUserScript:[[WKUserScript alloc] initWithSource:[ipc stringByAppendingString:W.preload]
                                                                  injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
    WKWebView *v = [[WKWebView alloc] initWithFrame:frame configuration:c];
    v.underPageBackgroundColor = NSColor.blackColor;
    v.navigationDelegate = W;
    NSURLComponents *u = [NSURLComponents new];
    u.scheme = @"frame";
    u.host = @"localhost";
    u.path = [@"/" stringByAppendingString:W.entry];
    [v loadRequest:[NSURLRequest requestWithURL:u.URL]];
    return v;
}

// Whether pages may go to other sites. 1 if the pages already went, or tried to, the other way.
int32_t fondo_web_redirects(int32_t on) {
    if (!W) W = [FondoWeb new];
    W.redirects = on != 0;
    return on ? W.wasRefused : W.wentAway;
}

// `page`, when not empty, is served as the entry instead of a file.
int32_t fondo_web(const uint8_t *root, size_t nr, const uint8_t *entry, size_t ne, const uint8_t *page, size_t np,
                  const uint8_t *preload, size_t nj) {
    @autoreleasepool {
        char real[PATH_MAX];
        if (!realpath(fondo_string(root, nr).fileSystemRepresentation, real)) return 7;
        if (!W) W = [FondoWeb new];
        W.root = [NSFileManager.defaultManager stringWithFileSystemRepresentation:real length:strlen(real)];
        W.entry = fondo_string(entry, ne);
        W.page = np ? [NSData dataWithBytes:page length:np] : nil;
        W.preload = fondo_string(preload, nj);
        W.inbox = [NSMutableArray array];
        W.live = [NSMutableSet set];
        W.io = dispatch_queue_create("fondo.web", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_CONCURRENT, QOS_CLASS_UTILITY, 0));
        BOOL forbidden = NO;
        if (!W.page && !resolve(W.root, W.entry, &forbidden)) return 7;
        fondo_show_web();
        return 0;
    }
}

// Copies the next page message, tells whose it is, and returns its length; 0 when there is none.
size_t fondo_web_message(uint32_t *ident, uint8_t *out, size_t cap) {
    @autoreleasepool {
        while (W.inbox.count) {
            NSData *d = [W.inbox[0][1] dataUsingEncoding:NSUTF8StringEncoding];
            *ident = [W.inbox[0][0] unsignedIntValue];
            [W.inbox removeObjectAtIndex:0];
            if (!d.length || d.length > cap) continue;
            memcpy(out, d.bytes, d.length);
            return d.length;
        }
        return 0;
    }
}

void fondo_web_run(uint32_t ident, const uint8_t *js, size_t n) {
    @autoreleasepool {
        NSView *v = fondo_view(ident);
        if ([v isKindOfClass:WKWebView.class]) [(WKWebView *)v evaluateJavaScript:fondo_string(js, n) completionHandler:nil];
    }
}
