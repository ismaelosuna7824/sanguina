// What the lock screen needs of macOS: whether it saves power, and its wallpaper program.
#import "host.h"
#import <IOKit/ps/IOPowerSources.h>
#import <libproc.h>
#import <pwd.h>

int32_t gestor_lock_saves_power(void) {
    @autoreleasepool {
        if (NSProcessInfo.processInfo.lowPowerModeEnabled) return 1;
        CFTypeRef info = IOPSCopyPowerSourcesInfo();
        if (!info) return 0;
        CFStringRef from = IOPSGetProvidingPowerSourceType(info);
        int32_t battery = from && CFEqual(from, CFSTR(kIOPMBatteryPowerKey));
        CFRelease(info);
        return battery;
    }
}

// Asks `WallpaperAgent` of this user to end; launchd starts it again and it reads its files. Only when `root` is
// the folder that it really uses. SIGTERM and never SIGKILL, after which it may bring the old choice back.
int32_t gestor_lock_refresh(const uint8_t *root, size_t len) {
    @autoreleasepool {
        struct passwd *me = getpwuid(getuid());
        if (!me || !me->pw_dir) return 0;
        NSString *real = [[NSString stringWithUTF8String:me->pw_dir] stringByAppendingString:@"/Library/Application Support/com.apple.wallpaper"];
        if (![gestor_text(root, len) isEqualToString:real]) return 0;
        pid_t all[4096];
        int n = proc_listpids(PROC_UID_ONLY, getuid(), all, sizeof all) / (int)sizeof(pid_t);
        int32_t found = 0;
        for (int i = 0; i < n; i++) {
            char path[PROC_PIDPATHINFO_MAXSIZE] = "";
            if (all[i] <= 1 || proc_pidpath(all[i], path, sizeof path) <= 0) continue;
            if (!strncmp(path, "/System/", 8) && !strcmp(strrchr(path, '/'), "/WallpaperAgent")) found += kill(all[i], SIGTERM) == 0;
        }
        return found;
    }
}
