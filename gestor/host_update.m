// What an update needs of macOS: signatures, digests, the change of places and the restart.
#import "host.h"
#import <CommonCrypto/CommonDigest.h>
#import <Security/Security.h>
#import <sys/file.h>

// Whether `signature` (DER) is of `message` by the P-256 key `key` (X9.63).
int32_t gestor_update_verified(const uint8_t *key, size_t keyLen, const uint8_t *message, size_t len, const uint8_t *signature, size_t signatureLen) {
    @autoreleasepool {
        NSDictionary *kind = @{
            (id)kSecAttrKeyType : (id)kSecAttrKeyTypeECSECPrimeRandom,
            (id)kSecAttrKeyClass : (id)kSecAttrKeyClassPublic,
            (id)kSecAttrKeySizeInBits : @256,
        };
        SecKeyRef k = SecKeyCreateWithData((__bridge CFDataRef)[NSData dataWithBytes:key length:keyLen], (__bridge CFDictionaryRef)kind, NULL);
        if (!k) return 0;
        Boolean ok = SecKeyVerifySignature(k, kSecKeyAlgorithmECDSASignatureMessageX962SHA256, (__bridge CFDataRef)[NSData dataWithBytes:message length:len],
                                           (__bridge CFDataRef)[NSData dataWithBytes:signature length:signatureLen], NULL);
        CFRelease(k);
        return ok;
    }
}

// The SHA-256 of a file into 32 bytes; 0 when it cannot be read.
int32_t gestor_update_sha256(const uint8_t *path, size_t len, uint8_t *out, size_t cap) {
    @autoreleasepool {
        int fd = cap == CC_SHA256_DIGEST_LENGTH ? open(gestor_text(path, len).fileSystemRepresentation, O_RDONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
        if (fd < 0) return 0;
        CC_SHA256_CTX c;
        CC_SHA256_Init(&c);
        uint8_t buffer[65536];
        ssize_t n;
        while ((n = read(fd, buffer, sizeof buffer)) > 0) CC_SHA256_Update(&c, buffer, (CC_LONG)n);
        close(fd);
        CC_SHA256_Final(out, &c);
        return n == 0;
    }
}

uint64_t gestor_update_macos(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSOperatingSystemVersion v = NSProcessInfo.processInfo.operatingSystemVersion;
        return gestor_copy([NSString stringWithFormat:@"%ld.%ld.%ld", v.majorVersion, v.minorVersion, v.patchVersion], out, cap);
    }
}

// Two entries of one volume change places in one step. 0 or an errno.
int32_t gestor_update_swap(const uint8_t *a, size_t aLen, const uint8_t *b, size_t bLen) {
    @autoreleasepool {
        return renamex_np(gestor_text(a, aLen).fileSystemRepresentation, gestor_text(b, bLen).fileSystemRepresentation, RENAME_SWAP) ? errno : 0;
    }
}

// Waits until the disk that `path` is on has everything.
int32_t gestor_update_flush(const uint8_t *path, size_t len) {
    @autoreleasepool {
        int fd = open(gestor_text(path, len).fileSystemRepresentation, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return 0;
        // Volumes without such a cache refuse the first one.
        int ok = fcntl(fd, F_FULLFSYNC) == 0 || fsync(fd) == 0;
        close(fd);
        return ok;
    }
}

// ---- one program per data folder -------------------------------------------------------------------

static int held = -1;

int32_t gestor_update_hold(const uint8_t *path, size_t len) {
    @autoreleasepool {
        if (held >= 0) return 1;
        int fd = open(gestor_text(path, len).fileSystemRepresentation, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return 0;
        if (flock(fd, LOCK_EX | LOCK_NB)) {
            close(fd);
            return 0;
        }
        held = fd;
        return 1;
    }
}

void gestor_update_release(void) {
    if (held >= 0) close(held);
    held = -1;
}

// ---- the restart -----------------------------------------------------------------------------------

static NSRunningApplication *next;
static BOOL nextFailed;

void gestor_update_relaunch(const uint8_t *app, size_t len, const uint8_t *args, size_t argsLen, int32_t front) {
    @autoreleasepool {
        next = nil;
        nextFailed = NO;
        NSWorkspaceOpenConfiguration *how = [NSWorkspaceOpenConfiguration configuration];
        how.arguments = gestor_parts(args, argsLen);
        // The old one is still running, with the same identity.
        how.createsNewApplicationInstance = YES;
        how.activates = front != 0;
        how.addsToRecentItems = NO;
        [NSWorkspace.sharedWorkspace openApplicationAtURL:[NSURL fileURLWithPath:gestor_text(app, len) isDirectory:YES]
                                            configuration:how
                                        completionHandler:^(NSRunningApplication *started, NSError *e) {
                                            (void)e;
                                            dispatch_async(dispatch_get_main_queue(), ^{
                                                next = started;
                                                nextFailed = started == nil;
                                                gestor_wake();
                                            });
                                        }];
    }
}

// 0 while it is being started, 1 while it runs, 2 when it ended or never started.
int32_t gestor_update_relaunched(void) { return nextFailed || next.terminated ? 2 : next ? 1 : 0; }

void gestor_update_relaunch_end(void) {
    // A number below 2 would name other processes, or all of them.
    pid_t pid = next ? next.processIdentifier : 0;
    if (pid > 1 && !next.terminated) kill(pid, SIGKILL);
    next = nil;
}
