// Video textures: AVFoundation decodes on a queue of its own, only up to the moment asked for.
// Sound tracks are never opened.
#import <AVFoundation/AVFoundation.h>
#include "grafica.h"

// Further ahead than this, opening the file again at the new place is cheaper than decoding.
static const double FAR = 1.0;
static const int64_t OPEN_TIMEOUT = 15, WAIT_TIMEOUT = 2;

@interface GVideo : GObject {
@public
    NSString *path;
    AVURLAsset *asset;
    AVAssetTrack *track;
    double duration;
    uint32_t width, height;
    GTexture *texture;
    CVMetalTextureCacheRef cache;
    dispatch_queue_t queue;
    dispatch_group_t work;
    // Only on the queue.
    AVAssetReader *reader;
    AVAssetReaderTrackOutput *output;
    CMSampleBufferRef next;
    double shownAt, nextAt;
    // Under the lock.
    NSLock *lock;
    double wanted;
    BOOL isScheduled, isOver;
    CVPixelBufferRef fresh;       // decoded and not shown yet
    _Atomic BOOL hasStarted;
}
@end

@implementation GVideo
- (void)dealloc {
    if (next) CFRelease(next);
    if (fresh) CVPixelBufferRelease(fresh);
    if (cache) CFRelease(cache);
    if (path) unlink(path.fileSystemRepresentation);
}
@end

static void advance(GVideo *v) {
    if (v->next) CFRelease(v->next);
    v->next = [v->output copyNextSampleBuffer];
    // Samples without a picture mark cuts in the file.
    while (v->next && !CMSampleBufferGetImageBuffer(v->next)) { CFRelease(v->next); v->next = [v->output copyNextSampleBuffer]; }
    v->nextAt = v->next ? CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(v->next)) : INFINITY;
}

static BOOL reopen(GVideo *v, double at) {
    [v->reader cancelReading];
    v->reader = [AVAssetReader assetReaderWithAsset:v->asset error:nil];
    NSDictionary *pixels = @{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA), (id)kCVPixelBufferMetalCompatibilityKey: @YES,
                             (id)kCVPixelBufferWidthKey: @(v->width), (id)kCVPixelBufferHeightKey: @(v->height)};
    v->output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:v->track outputSettings:pixels];
    v->output.alwaysCopiesSampleData = NO;
    if (!v->reader || ![v->reader canAddOutput:v->output]) return NO;
    [v->reader addOutput:v->output];
    v->reader.timeRange = CMTimeRangeMake(CMTimeMakeWithSeconds(at, 60000), kCMTimePositiveInfinity);
    if (![v->reader startReading]) return NO;
    advance(v);
    v->shownAt = -1;
    return v->next != NULL;
}

static void step(GVideo *v) {
    @autoreleasepool {
        [v->lock lock];
        double wanted = v->wanted;
        BOOL over = v->isOver;
        v->isScheduled = NO;
        [v->lock unlock];
        if (over) return;
        if ((!v->reader || wanted < v->shownAt || wanted > MIN(v->nextAt, v->duration) + FAR) && !reopen(v, wanted)) return;
        CVPixelBufferRef newest = NULL;
        while (v->next && (v->nextAt <= wanted || (v->shownAt < 0 && !newest))) {
            if (newest) CVPixelBufferRelease(newest);
            newest = CVPixelBufferRetain(CMSampleBufferGetImageBuffer(v->next));
            // The first picture stands for the moment asked for, even if it starts a little later.
            v->shownAt = MIN(v->nextAt, wanted);
            advance(v);
        }
        if (!newest) return;
        [v->lock lock];
        CVPixelBufferRef before = v->fresh;
        v->fresh = newest;
        [v->lock unlock];
        if (before) CVPixelBufferRelease(before);
        atomic_store(&v->hasStarted, YES);
    }
}

// Two parts: the file is opened first, and Blood decides the size from what it says.
uint32_t grafica_video(uint64_t host, const uint8_t *bytes, size_t n, uint32_t *width, uint32_t *height, double *seconds) {
    @autoreleasepool {
        GGpu *g = G(host);
        GVideo *v = [GVideo new];
        // AVFoundation reads files only. The name is unique, and the file goes with the video.
        v->path = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"grafica-%d-%@.mp4", getpid(), NSUUID.UUID.UUIDString]];
        if (![[NSData dataWithBytesNoCopy:(void *)bytes length:n freeWhenDone:NO] writeToFile:v->path options:NSDataWritingWithoutOverwriting error:nil]) {
            g->message = @"cannot write the temporary file";
            return 0;
        }
        v->asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:v->path] options:@{AVURLAssetReferenceRestrictionsKey: @(AVAssetReferenceRestrictionForbidAll)}];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block AVAssetTrack *track = nil;
        __block NSError *error = nil;
        [v->asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *t, NSError *e) {
            track = t.firstObject;
            error = e;
            [track loadValuesAsynchronouslyForKeys:@[@"naturalSize", @"timeRange"] completionHandler:^{ dispatch_semaphore_signal(done); }];
            if (!track) dispatch_semaphore_signal(done);
        }];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, OPEN_TIMEOUT * NSEC_PER_SEC))) {
            g->message = @"the video took too long to open";
            return 0;
        }
        double length = track ? CMTimeGetSeconds(CMTimeRangeGetEnd(track.timeRange)) : 0;
        CGSize size = track.naturalSize;
        if (!(length > 0) || isinf(length) || !(size.width >= 1) || !(size.height >= 1) || size.width > MAX_SIDE || size.height > MAX_SIDE) {
            g->message = error.localizedDescription ?: @"macOS cannot play this video";
            return 0;
        }
        v->track = track;
        *seconds = v->duration = length;
        *width = (uint32_t)size.width;
        *height = (uint32_t)size.height;
        v->lock = [NSLock new];
        v->work = dispatch_group_create();
        v->queue = dispatch_queue_create("grafica.video", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
        return grafica_add(g, v, K_VIDEO);
    }
}

int32_t grafica_video_start(uint64_t host, uint32_t ident, uint32_t texture, uint32_t width, uint32_t height) {
    @autoreleasepool {
        GGpu *g = G(host);
        GVideo *v = find(g, ident, K_VIDEO);
        GTexture *t = find(g, texture, K_TEXTURE);
        if (!v || !t || v->texture || t->layer || t->isTarget || t->depth != 1 || !width || !height || MAX(width, height) > MAX_SIDE) { g->message = @"not a new video"; return -1; }
        if (CVMetalTextureCacheCreate(NULL, NULL, g->device, NULL, &v->cache)) { g->message = @"no texture cache"; return -1; }
        v->width = width;
        v->height = height;
        v->texture = t;
        t->format = F_BGRA8;
        t->width = width;
        t->height = height;
        [g->videos addObject:v];
        return 0;
    }
}

void grafica_video_request(uint64_t host, uint32_t ident, double seconds) {
    GVideo *v = find(G(host), ident, K_VIDEO);
    if (!v || !v->texture) return;
    [v->lock lock];
    v->wanted = seconds;
    BOOL schedule = !v->isScheduled;
    v->isScheduled = YES;
    [v->lock unlock];
    if (schedule) dispatch_group_async(v->work, v->queue, ^{ step(v); });
}

int32_t grafica_video_started(uint64_t host, uint32_t ident) {
    GVideo *v = find(G(host), ident, K_VIDEO);
    return v && atomic_load(&v->hasStarted);
}

void grafica_videos_wait(uint64_t host) {
    dispatch_time_t end = dispatch_time(DISPATCH_TIME_NOW, WAIT_TIMEOUT * NSEC_PER_SEC);
    for (GVideo *v in G(host)->videos) dispatch_group_wait(v->work, end);
}

// Puts the newest frames in their textures. The ones before go to `old`: the GPU may be reading them.
void grafica_videos_show(GGpu *g, NSMutableArray *old) {
    for (GVideo *v in g->videos) {
        [v->lock lock];
        CVPixelBufferRef fresh = v->fresh;
        v->fresh = NULL;
        [v->lock unlock];
        if (!fresh) continue;
        CVMetalTextureRef made = NULL;
        CVMetalTextureCacheCreateTextureFromImage(NULL, v->cache, fresh, NULL, MTLPixelFormatBGRA8Unorm, v->width, v->height, 0, &made);
        CVPixelBufferRelease(fresh);
        if (!made) continue;
        GTexture *t = v->texture;
        if (t->backing) [old addObject:t->backing];
        t->backing = CFBridgingRelease(made);
        grafica_put(t, CVMetalTextureGetTexture(made));
        CVMetalTextureCacheFlush(v->cache, 0);
    }
}

void grafica_video_end(GVideo *v) {
    unlink(v->path.fileSystemRepresentation);
    [v->lock lock];
    v->isOver = YES;
    [v->lock unlock];
    dispatch_async(v->queue, ^{ [v->reader cancelReading]; v->reader = nil; });
}

void grafica_video_free(uint64_t host, uint32_t ident) {
    @autoreleasepool {
        GGpu *g = G(host);
        GVideo *v = find(g, ident, K_VIDEO);
        if (!v) return;
        [g->videos removeObjectIdenticalTo:v];
        grafica_video_end(v);
        grafica_drop(g, ident);
    }
}
