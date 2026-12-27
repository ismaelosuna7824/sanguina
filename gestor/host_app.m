// The application's life outside its window: events, menus, hotkeys, panels and what the system knows.
#import "host.h"
#import <Carbon/Carbon.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <mach-o/dyld.h>
#import <stdatomic.h>
#import <sys/sysctl.h>

@interface GestorEvent : NSObject
@property int kind;
@property uint64_t number;
@property(strong) NSData *payload;
@end
@implementation GestorEvent
@end

@interface GestorDelegate : NSObject <NSApplicationDelegate>
@end

static NSMutableArray<GestorEvent *> *queue;
static NSStatusItem *statusItem;
static GestorDelegate *delegate;
static NSString *appName;
static atomic_bool woken;
static EventHotKeyRef hotkeys[3];
static NSString *pokeName(const uint8_t *id, size_t len) { return [gestor_text(id, len) stringByAppendingString:@".show"]; }

NSString *gestor_text(const uint8_t *bytes, size_t len) {
    if (!len) return @"";
    return [[NSString alloc] initWithBytes:bytes length:len encoding:NSUTF8StringEncoding] ?: @"";
}

NSArray<NSString *> *gestor_parts(const uint8_t *bytes, size_t len) {
    NSMutableArray *out = [NSMutableArray array];
    size_t from = 0;
    for (size_t i = 0; i < len; i++) {
        if (bytes[i]) continue;
        [out addObject:gestor_text(bytes + from, i - from)];
        from = i + 1;
    }
    return out;
}

NSData *gestor_joined(NSArray<NSString *> *parts) {
    NSMutableData *out = [NSMutableData data];
    for (NSString *p in parts) {
        [out appendData:[p dataUsingEncoding:NSUTF8StringEncoding]];
        [out appendBytes:"" length:1];
    }
    return out;
}

uint64_t gestor_copy(NSString *s, uint8_t *out, size_t cap) {
    NSData *d = [s dataUsingEncoding:NSUTF8StringEncoding];
    size_t n = MIN(d.length, cap);
    if (n) memcpy(out, d.bytes, n);
    return n;
}

// ---- events ----------------------------------------------------------------------------------------

void gestor_post(int kind, uint64_t number, NSData *payload) {
    GestorEvent *e = [GestorEvent new];
    e.kind = kind;
    e.number = number;
    e.payload = payload ?: [NSData data];
    [queue addObject:e];
}

void gestor_wake(void) {
    if (atomic_exchange(&woken, true)) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0
                                       windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:YES];
    });
}

void gestor_app_wait(double seconds) {
    @autoreleasepool {
        NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
        while (!queue.count && !atomic_load(&woken)) {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            [NSApp sendEvent:e];
        }
        // What the system sent meanwhile, so that drawing never waits for us.
        for (NSEvent *e; (e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]);) [NSApp sendEvent:e];
        atomic_store(&woken, false);
        [NSApp updateWindows];
    }
}

int64_t gestor_event_next(int32_t *kind, uint64_t *number) {
    GestorEvent *e = queue.firstObject;
    if (!e) return -1;
    *kind = e.kind;
    *number = e.number;
    return (int64_t)e.payload.length;
}

// Removes the event that `gestor_event_next` described.
void gestor_event_take(uint8_t *out, size_t len) {
    GestorEvent *e = queue.firstObject;
    [e.payload getBytes:out length:len];
    [queue removeObjectAtIndex:0];
}

@implementation GestorDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    (void)app;
    // The program ends in its own order.
    gestor_post(GestorQuit, 0, nil);
    gestor_wake();
    return NSTerminateCancel;
}
- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
    (void)app;
    (void)visible;
    gestor_post(GestorActivated, 0, nil);
    return NO;
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
    (void)app;
    return NO;
}
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)app {
    (void)app;
    return YES;
}
- (void)poked:(NSNotification *)n {
    (void)n;
    gestor_post(GestorActivated, 0, nil);
    gestor_wake();
}
- (void)displaysChanged:(NSNotification *)n {
    (void)n;
    gestor_post(GestorDisplays, 0, nil);
    gestor_wake();
}
- (void)chosen:(NSMenuItem *)item {
    gestor_post(GestorMenu, 0, [item.representedObject dataUsingEncoding:NSUTF8StringEncoding]);
}
@end

// A screen with a drawing of hills and the sun, like the application's icon. The system gives it the colour of the menu bar.
static NSImage *menuBarImage(void) {
    NSImage *image = [NSImage imageWithSize:NSMakeSize(18, 18) flipped:NO drawingHandler:^BOOL(NSRect rect) {
        [NSColor.blackColor set];
        NSBezierPath *line = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(1.75, 5.25, 14.5, 10.5) xRadius:1 yRadius:1];
        [line moveToPoint:NSMakePoint(2, 7.5)];
        [line lineToPoint:NSMakePoint(6, 11.5)];
        [line lineToPoint:NSMakePoint(9, 8.5)];
        [line lineToPoint:NSMakePoint(11, 10)];
        [line lineToPoint:NSMakePoint(15.5, 7)];
        [line moveToPoint:NSMakePoint(6.5, 2.5)];
        [line lineToPoint:NSMakePoint(11.5, 2.5)];
        line.lineWidth = 1.5;
        line.lineCapStyle = NSLineCapStyleRound;
        line.lineJoinStyle = NSLineJoinStyleRound;
        [line stroke];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(11.5, 11.8, 2.2, 2.2)] fill];
        return YES;
    }];
    image.template = YES;
    return image;
}

// Tells the program that runs with the data folder `root` to show its window.
void gestor_app_poke(const uint8_t *id, size_t idLen, const uint8_t *root, size_t len) {
    @autoreleasepool {
        [NSDistributedNotificationCenter.defaultCenter postNotificationName:pokeName(id, idLen) object:gestor_text(root, len) userInfo:nil deliverImmediately:YES];
    }
}

void gestor_app_start(const uint8_t *name, size_t nameLen, const uint8_t *id, size_t idLen, const uint8_t *root, size_t rootLen) {
    @autoreleasepool {
        queue = [NSMutableArray array];
        appName = gestor_text(name, nameLen);
        delegate = [GestorDelegate new];
        [NSApplication sharedApplication];
        NSApp.delegate = delegate;
        // In the Dock only while the window is open.
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        [NSDistributedNotificationCenter.defaultCenter addObserver:delegate selector:@selector(poked:) name:pokeName(id, idLen) object:gestor_text(root, rootLen)
                                                suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        [NSNotificationCenter.defaultCenter addObserver:delegate selector:@selector(displaysChanged:) name:NSApplicationDidChangeScreenParametersNotification object:nil];
        statusItem = [NSStatusBar.systemStatusBar statusItemWithLength:NSSquareStatusItemLength];
        NSImage *image = menuBarImage();
        image.accessibilityDescription = appName;
        statusItem.button.image = image;
    }
}

// ---- menus -----------------------------------------------------------------------------------------

void gestor_menu_set(const uint8_t *items, size_t len, const uint8_t *tip, size_t tipLen, int32_t paused) {
    @autoreleasepool {
        NSArray<NSString *> *parts = gestor_parts(items, len);
        NSMenu *menu = [NSMenu new];
        for (NSUInteger i = 0; i + 1 < parts.count; i += 2) {
            if (!parts[i].length) {
                [menu addItem:NSMenuItem.separatorItem];
                continue;
            }
            NSMenuItem *item = [menu addItemWithTitle:parts[i + 1] action:@selector(chosen:) keyEquivalent:@""];
            item.target = delegate;
            item.representedObject = parts[i];
        }
        statusItem.menu = menu;
        statusItem.button.toolTip = gestor_text(tip, tipLen);
        statusItem.button.appearsDisabled = paused != 0;
    }
}

static void addTo(NSMenu *menu, NSString *title, SEL action, NSString *key) { [menu addItemWithTitle:title action:action keyEquivalent:key]; }

// `titles`: quit, edit, undo, redo, cut, copy, paste, select all, window, minimize, close.
void gestor_main_menu_set(const uint8_t *titles, size_t len) {
    @autoreleasepool {
        NSArray<NSString *> *t = gestor_parts(titles, len);
        if (t.count != 11) return;
        NSMenu *app = [[NSMenu alloc] initWithTitle:appName], *edit = [[NSMenu alloc] initWithTitle:t[1]], *window = [[NSMenu alloc] initWithTitle:t[8]];
        addTo(app, t[0], @selector(terminate:), @"q");
        addTo(edit, t[2], NSSelectorFromString(@"undo:"), @"z");
        addTo(edit, t[3], NSSelectorFromString(@"redo:"), @"Z");
        [edit addItem:NSMenuItem.separatorItem];
        addTo(edit, t[4], @selector(cut:), @"x");
        addTo(edit, t[5], @selector(copy:), @"c");
        addTo(edit, t[6], @selector(paste:), @"v");
        addTo(edit, t[7], @selector(selectAll:), @"a");
        addTo(window, t[9], @selector(performMiniaturize:), @"m");
        addTo(window, t[10], @selector(performClose:), @"w");
        NSMenu *bar = [NSMenu new];
        for (NSMenu *m in @[ app, edit, window ]) [bar addItemWithTitle:m.title action:nil keyEquivalent:@""].submenu = m;
        NSApp.mainMenu = bar;
        NSApp.windowsMenu = window;
    }
}

// ---- hotkeys ---------------------------------------------------------------------------------------

static OSStatus onHotkey(EventHandlerCallRef call, EventRef event, void *data) {
    (void)call;
    (void)data;
    EventHotKeyID which = {0};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, NULL, sizeof which, NULL, &which) != noErr) return eventNotHandledErr;
    if (which.signature != 'Sang') return eventNotHandledErr;
    gestor_post(GestorHotkey, which.id, nil);
    gestor_wake();
    return noErr;
}

// Control and Option with P, M and N, in the order of `HOTKEYS`. Needs no permission. One bit for each that
// another application has; the others work.
int32_t gestor_hotkeys_set(int32_t on) {
    static EventHandlerRef handler;
    for (int i = 0; i < 3; i++) {
        if (hotkeys[i]) UnregisterEventHotKey(hotkeys[i]);
        hotkeys[i] = NULL;
    }
    if (!on) return 0;
    if (!handler) {
        EventTypeSpec pressed = {kEventClassKeyboard, kEventHotKeyPressed};
        if (InstallApplicationEventHandler(onHotkey, 1, &pressed, NULL, &handler) != noErr) return 7;
    }
    int32_t taken = 0;
    UInt32 keys[3] = {kVK_ANSI_P, kVK_ANSI_M, kVK_ANSI_N};
    for (UInt32 i = 0; i < 3; i++) {
        EventHotKeyID which = {'Sang', i};
        if (RegisterEventHotKey(keys[i], controlKey | optionKey, which, GetApplicationEventTarget(), 0, &hotkeys[i]) != noErr) taken |= 1 << i;
    }
    return taken;
}

// ---- panels ----------------------------------------------------------------------------------------

void gestor_pick(uint64_t tag, int32_t folder, const uint8_t *title, size_t titleLen, const uint8_t *button, size_t buttonLen, const uint8_t *extensions,
                 size_t extLen) {
    @autoreleasepool {
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.message = gestor_text(title, titleLen);
        panel.prompt = gestor_text(button, buttonLen);
        panel.canChooseDirectories = folder != 0;
        panel.canChooseFiles = folder == 0;
        NSMutableArray<UTType *> *types = [NSMutableArray array];
        for (NSString *e in gestor_parts(extensions, extLen)) {
            UTType *t = [UTType typeWithFilenameExtension:e];
            if (t) [types addObject:t];
        }
        if (types.count) panel.allowedContentTypes = types;
        void (^done)(NSModalResponse) = ^(NSModalResponse r) {
            NSString *path = r == NSModalResponseOK ? panel.URL.path : nil;
            gestor_post(GestorPicked, tag, path ? gestor_joined(@[ path ]) : nil);
            gestor_wake();
        };
        NSWindow *owner = NSApp.keyWindow ?: NSApp.mainWindow;
        if (owner) [panel beginSheetModalForWindow:owner completionHandler:done];
        else [panel beginWithCompletionHandler:done];
    }
}

// ---- the system --------------------------------------------------------------------------------------

// One display per line: id, x, y, width, height, pixel width, pixel height, main.
uint64_t gestor_displays(uint8_t *out, size_t cap) {
    @autoreleasepool {
        CGDirectDisplayID ids[32];
        uint32_t count = 0;
        if (CGGetActiveDisplayList(32, ids, &count) != kCGErrorSuccess) return 0;
        NSMutableString *text = [NSMutableString string];
        for (uint32_t i = 0; i < count; i++) {
            CGRect r = CGDisplayBounds(ids[i]);
            CGDisplayModeRef mode = CGDisplayCopyDisplayMode(ids[i]);
            size_t pw = mode ? CGDisplayModeGetPixelWidth(mode) : (size_t)r.size.width, ph = mode ? CGDisplayModeGetPixelHeight(mode) : (size_t)r.size.height;
            if (mode) CGDisplayModeRelease(mode);
            [text appendFormat:@"%u %d %d %d %d %zu %zu %d\n", ids[i], (int)r.origin.x, (int)r.origin.y, (int)r.size.width, (int)r.size.height, pw, ph, CGDisplayIsMain(ids[i]) ? 1 : 0];
        }
        return gestor_copy(text, out, cap);
    }
}

uint64_t gestor_machine(uint8_t *out, size_t cap) {
    @autoreleasepool {
        char name[256] = "";
        size_t n = sizeof name;
        if (sysctlbyname("machdep.cpu.brand_string", name, &n, NULL, 0)) return 0;
        return gestor_copy(@(name), out, cap);
    }
}

// The user's languages, one per line, the preferred one first.
uint64_t gestor_system_languages(uint8_t *out, size_t cap) {
    @autoreleasepool { return gestor_copy([NSLocale.preferredLanguages componentsJoinedByString:@"\n"], out, cap); }
}

// For this process only: nothing is saved in the user's defaults.
void gestor_set_language(const uint8_t *code, size_t len) {
    @autoreleasepool {
        NSUserDefaults *d = NSUserDefaults.standardUserDefaults;
        NSMutableDictionary *given = [[d volatileDomainForName:NSArgumentDomain] ?: @{} mutableCopy];
        given[@"AppleLanguages"] = @[ gestor_text(code, len) ];
        [d removeVolatileDomainForName:NSArgumentDomain];
        [d setVolatileDomain:given forName:NSArgumentDomain];
    }
}

// Applications with a Dock icon but this one, one per line: bundle id, tab, name.
uint64_t gestor_running_apps(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSMutableString *text = [NSMutableString string];
        NSCharacterSet *breaks = [NSCharacterSet characterSetWithCharactersInString:@"\t\n"];
        for (NSRunningApplication *a in NSWorkspace.sharedWorkspace.runningApplications) {
            if (a.activationPolicy != NSApplicationActivationPolicyRegular || !a.bundleIdentifier || a.processIdentifier == getpid()) continue;
            NSString *name = [[a.localizedName ?: @"" componentsSeparatedByCharactersInSet:breaks] componentsJoinedByString:@" "];
            [text appendFormat:@"%@\t%@\n", a.bundleIdentifier, name];
        }
        return gestor_copy(text, out, cap);
    }
}

int32_t gestor_open_url(const uint8_t *url, size_t len) {
    @autoreleasepool {
        NSURL *u = [NSURL URLWithString:gestor_text(url, len)];
        return u && [NSWorkspace.sharedWorkspace openURL:u] ? 1 : 0;
    }
}

// Shows the folder in the Finder. Opening it could start a folder that is an application.
int32_t gestor_open_folder(const uint8_t *path, size_t len) {
    @autoreleasepool {
        NSString *p = gestor_text(path, len);
        BOOL dir = NO;
        if (![NSFileManager.defaultManager fileExistsAtPath:p isDirectory:&dir] || !dir) return 0;
        [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[ [NSURL fileURLWithPath:p isDirectory:YES] ]];
        return 1;
    }
}

uint64_t gestor_executable(uint8_t *out, size_t cap) {
    char raw[4096], real[PATH_MAX];
    uint32_t size = sizeof raw;
    if (_NSGetExecutablePath(raw, &size) != 0 || !realpath(raw, real)) return 0;
    size_t n = strlen(real);
    if (n > cap) return 0;
    memcpy(out, real, n);
    return n;
}
