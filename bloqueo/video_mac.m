// Video: the hardware encoder, files read frame by frame, and new frames between two others.
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include "host.h"

// ---- encoder --------------------------------------------------------------------------------------

@interface Press : NSObject {
@public
    VTCompressionSessionRef session;
    NSCondition *turn;
    NSMutableArray *done;      // compressed frames, in decoding order
    NSData *header;            // hvcC
    NSString *why;
    size_t inside, most;
    uint32_t tick, scale;
}
@end
@implementation Press
- (void)dealloc {
    if (!session) return;
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
}
@end

static void pressed(Press *p, OSStatus status, CMSampleBufferRef sample) {
    CMBlockBufferRef block = sample ? CMSampleBufferGetDataBuffer(sample) : NULL;
    NSMutableData *bytes = block ? [NSMutableData dataWithLength:CMBlockBufferGetDataLength(block)] : nil;
    if (bytes && CMBlockBufferCopyDataBytes(block, 0, bytes.length, bytes.mutableBytes)) bytes = nil;
    NSData *header = nil;
    int64_t index = 0;
    if (bytes) {
        CMTime at = CMTimeConvertScale(CMSampleBufferGetPresentationTimeStamp(sample), (int32_t)p->scale, kCMTimeRoundingMethod_RoundHalfAwayFromZero);
        index = at.value / p->tick;
        if (!p->header) {
            NSDictionary *atoms = (__bridge NSDictionary *)CMFormatDescriptionGetExtension(CMSampleBufferGetFormatDescription(sample), kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
            header = [atoms[@"hvcC"] isKindOfClass:NSData.class] ? atoms[@"hvcC"] : nil;
        }
    }
    [p->turn lock];
    p->inside--;
    if (header) p->header = header;
    if (bytes) [p->done addObject:@[bytes, @(index)]];
    else if (!p->why) p->why = [NSString stringWithFormat:@"the video encoder failed (%d)", (int)status];
    [p->turn broadcast];
    [p->turn unlock];
}

// `most`: frames inside at once, which bounds the memory.
uint64_t bloqueo_press(uint32_t width, uint32_t height, uint32_t tick, uint32_t scale, uint32_t bits, uint32_t most, int32_t srgb) {
    @autoreleasepool {
        Press *p = [Press new];
        p->turn = [NSCondition new];
        p->done = [NSMutableArray new];
        p->most = most; p->tick = tick; p->scale = scale;
        NSDictionary *need = @{(id)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder: @YES};
        OSStatus status = VTCompressionSessionCreate(NULL, (int32_t)width, (int32_t)height, kCMVideoCodecType_HEVC, (__bridge CFDictionaryRef)need, NULL, NULL, NULL, NULL, &p->session);
        if (!status) {
            NSDictionary *how = @{
                (id)kVTCompressionPropertyKey_ProfileLevel: (id)kVTProfileLevel_HEVC_Main10_AutoLevel,
                (id)kVTCompressionPropertyKey_RealTime: @NO,
                (id)kVTCompressionPropertyKey_AverageBitRate: @(bits),
                (id)kVTCompressionPropertyKey_ExpectedFrameRate: @240,
                // The caller asks for every keyframe, so that all of them fall on the pattern of levels. A closed group
                // makes each one a place to start from, and leaves no frame before it that cannot be a switch point.
                (id)kVTCompressionPropertyKey_MaxKeyFrameInterval: @(1 << 20),
                (id)kVTCompressionPropertyKey_AllowOpenGOP: @NO,
                (id)kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality: @YES,
                // Less than the hardware can do: it answers with the most levels it has, four.
                (id)kVTCompressionPropertyKey_BaseLayerFrameRate: @15,
                (id)kVTCompressionPropertyKey_ColorPrimaries: (id)kCVImageBufferColorPrimaries_ITU_R_709_2,
                (id)kVTCompressionPropertyKey_TransferFunction: (id)(srgb ? kCVImageBufferTransferFunction_sRGB : kCVImageBufferTransferFunction_ITU_R_709_2),
                (id)kVTCompressionPropertyKey_YCbCrMatrix: (id)kCVImageBufferYCbCrMatrix_ITU_R_709_2,
            };
            for (id key in how) {
                status = VTSessionSetProperty(p->session, (__bridge CFStringRef)key, (__bridge CFTypeRef)how[key]);
                if (status) break;
            }
        }
        if (!status) status = VTCompressionSessionPrepareToEncodeFrames(p->session);
        if (!status) return (uint64_t)(__bridge_retained void *)p;
        bloqueo_error = [NSString stringWithFormat:@"this Mac has no encoder for this video (%d)", (int)status];
        return 0;
    }
}

// Waits while the encoder is full.
int32_t bloqueo_press_add(uint64_t press, uint64_t picture, uint64_t index, int32_t key) {
    @autoreleasepool {
        Press *p = (__bridge Press *)(void *)press;
        [p->turn lock];
        while (p->inside >= p->most && !p->why) [p->turn wait];
        NSString *why = p->why;
        if (!why) p->inside++;
        [p->turn unlock];
        if (why) { bloqueo_error = why; return -1; }
        NSDictionary *how = key ? @{(id)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES} : nil;
        OSStatus status = VTCompressionSessionEncodeFrameWithOutputHandler(p->session, (CVPixelBufferRef)(void *)picture, CMTimeMake((int64_t)(index * p->tick), (int32_t)p->scale),
            CMTimeMake(p->tick, (int32_t)p->scale), (__bridge CFDictionaryRef)how, NULL, ^(OSStatus s, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
                (void)flags;
                @autoreleasepool { pressed(p, s, sample); }
            });
        if (!status) return 0;
        [p->turn lock];
        p->inside--;
        [p->turn unlock];
        bloqueo_error = [NSString stringWithFormat:@"the video encoder refused a frame (%d)", (int)status];
        return -1;
    }
}

// Waits until every frame is out.
int32_t bloqueo_press_end(uint64_t press) {
    @autoreleasepool {
        Press *p = (__bridge Press *)(void *)press;
        OSStatus status = VTCompressionSessionCompleteFrames(p->session, kCMTimeInvalid);
        [p->turn lock];
        NSString *why = p->why;
        [p->turn unlock];
        if (!status && !why) return 0;
        bloqueo_error = why ?: [NSString stringWithFormat:@"the video encoder did not finish (%d)", (int)status];
        return -1;
    }
}

// The size of the next compressed frame, or -1 when none waits.
int64_t bloqueo_press_next(uint64_t press, uint64_t *index) {
    @autoreleasepool {
        Press *p = (__bridge Press *)(void *)press;
        [p->turn lock];
        NSArray *first = p->done.firstObject;
        [p->turn unlock];
        if (!first) return -1;
        *index = [first[1] unsignedLongLongValue];
        return (int64_t)[(NSData *)first[0] length];
    }
}

void bloqueo_press_take(uint64_t press, uint8_t *out, size_t n) {
    @autoreleasepool {
        Press *p = (__bridge Press *)(void *)press;
        [p->turn lock];
        NSData *bytes = p->done.firstObject[0];
        [p->done removeObjectAtIndex:0];
        [p->turn unlock];
        memcpy(out, bytes.bytes, MIN(n, bytes.length));
    }
}

uint64_t bloqueo_press_header(uint64_t press, uint8_t *out, size_t cap) {
    @autoreleasepool {
        Press *p = (__bridge Press *)(void *)press;
        [p->turn lock];
        NSData *h = p->header;
        [p->turn unlock];
        memcpy(out, h.bytes, MIN(cap, h.length));
        return h.length;
    }
}

void bloqueo_press_close(uint64_t press) {
    @autoreleasepool { (void)(__bridge_transfer Press *)(void *)press; }
}

// ---- files ----------------------------------------------------------------------------------------

enum { OPEN_TIMEOUT = 20 };

@interface Reel : NSObject {
@public
    AVURLAsset *asset;
    AVAssetTrack *track;
    NSMutableData *times, *segments;
}
@end
@implementation Reel
@end

@interface Running : NSObject {
@public
    AVAssetReader *reader;
    AVAssetReaderVideoCompositionOutput *output;
}
@end
@implementation Running
- (void)dealloc { [reader cancelReading]; }
@end

// `about`: width, height, the six numbers of the transform, seconds, how many times, how many segments.
uint64_t bloqueo_reel(const uint8_t *path, size_t n, double *about, size_t count) {
    @autoreleasepool {
        if (count != 11) return 0;
        Reel *r = [Reel new];
        r->asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:bloqueo_text(path, n)]
                                       options:@{AVURLAssetReferenceRestrictionsKey: @(AVAssetReferenceRestrictionForbidAll), AVURLAssetPreferPreciseDurationAndTimingKey: @YES}];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block AVAssetTrack *track = nil;
        __block NSError *error = nil;
        [r->asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *t, NSError *e) {
            track = t.firstObject;
            error = e;
            [track loadValuesAsynchronouslyForKeys:@[@"naturalSize", @"timeRange", @"preferredTransform", @"segments"] completionHandler:^{ dispatch_semaphore_signal(done); }];
            if (!track) dispatch_semaphore_signal(done);
        }];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, OPEN_TIMEOUT * NSEC_PER_SEC))) { bloqueo_error = @"the video took too long to open"; return 0; }
        AVAssetReader *reader = track ? [AVAssetReader assetReaderWithAsset:r->asset error:&error] : nil;
        AVAssetReaderTrackOutput *output = track ? [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:nil] : nil;
        if (reader && [reader canAddOutput:output]) [reader addOutput:output];
        if (!reader.outputs.count || ![reader startReading]) {
            bloqueo_error = reader.error.localizedDescription ?: error.localizedDescription ?: @"the file has no video that macOS can play";
            return 0;
        }
        r->track = track;
        r->times = [NSMutableData new];
        r->segments = [NSMutableData new];
        for (;;) {
            @autoreleasepool {
                CMSampleBufferRef s = [output copyNextSampleBuffer];
                if (!s) break;
                double at = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(s));
                if (CMSampleBufferGetNumSamples(s) > 0 && isfinite(at)) [r->times appendBytes:&at length:sizeof at];
                CFRelease(s);
            }
        }
        for (AVAssetTrackSegment *s in track.segments) {
            if (s.empty) continue;
            CMTimeMapping m = s.timeMapping;
            double four[4] = {CMTimeGetSeconds(m.source.start), CMTimeGetSeconds(m.source.duration), CMTimeGetSeconds(m.target.start), CMTimeGetSeconds(m.target.duration)};
            if (isfinite(four[0] + four[1] + four[2] + four[3])) [r->segments appendBytes:four length:sizeof four];
        }
        CGSize size = track.naturalSize;
        CGAffineTransform t = track.preferredTransform;
        double all[11] = {size.width, size.height, t.a, t.b, t.c, t.d, t.tx, t.ty, CMTimeGetSeconds(CMTimeRangeGetEnd(track.timeRange)),
                          (double)(r->times.length / sizeof(double)), (double)(r->segments.length / (4 * sizeof(double)))};
        memcpy(about, all, sizeof all);
        return (uint64_t)(__bridge_retained void *)r;
    }
}

void bloqueo_reel_times(uint64_t reel, double *times, size_t n, double *segments, size_t m) {
    Reel *r = (__bridge Reel *)(void *)reel;
    memcpy(times, r->times.bytes, MIN(n * sizeof(double), r->times.length));
    memcpy(segments, r->segments.bytes, MIN(m * sizeof(double), r->segments.length));
}

void bloqueo_reel_close(uint64_t reel) {
    @autoreleasepool { (void)(__bridge_transfer Reel *)(void *)reel; }
}

// Every frame shown from `from` seconds on, drawn through `fit` on a black canvas in half floats, with the numbers of
// BT.709 or those of sRGB.
uint64_t bloqueo_run(uint64_t reel, double from, const double *fit, size_t six, uint32_t width, uint32_t height, int32_t srgb) {
    @autoreleasepool {
        Reel *r = (__bridge Reel *)(void *)reel;
        if (six != 6) return 0;
        AVMutableVideoCompositionLayerInstruction *layer = [AVMutableVideoCompositionLayerInstruction videoCompositionLayerInstructionWithAssetTrack:r->track];
        [layer setTransform:CGAffineTransformMake(fit[0], fit[1], fit[2], fit[3], fit[4], fit[5]) atTime:kCMTimeZero];
        AVMutableVideoCompositionInstruction *whole = [AVMutableVideoCompositionInstruction videoCompositionInstruction];
        whole.timeRange = CMTimeRangeMake(kCMTimeZero, CMTimeRangeGetEnd(r->track.timeRange));
        whole.layerInstructions = @[layer];
        AVMutableVideoComposition *canvas = [AVMutableVideoComposition videoComposition];
        canvas.renderSize = CGSizeMake(width, height);
        // Every frame of the file comes once, at its own time.
        canvas.sourceTrackIDForFrameTiming = r->track.trackID;
        canvas.frameDuration = CMTimeMake(1, 240);
        canvas.instructions = @[whole];
        canvas.colorPrimaries = AVVideoColorPrimaries_ITU_R_709_2;
        canvas.colorTransferFunction = srgb ? AVVideoTransferFunction_IEC_sRGB : AVVideoTransferFunction_ITU_R_709_2;
        canvas.colorYCbCrMatrix = AVVideoYCbCrMatrix_ITU_R_709_2;
        Running *g = [Running new];
        NSError *error = nil;
        g->reader = [AVAssetReader assetReaderWithAsset:r->asset error:&error];
        g->output = [AVAssetReaderVideoCompositionOutput assetReaderVideoCompositionOutputWithVideoTracks:@[r->track] videoSettings:@{
            (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_64RGBAHalf), (id)kCVPixelBufferIOSurfacePropertiesKey: @{}, (id)kCVPixelBufferMetalCompatibilityKey: @YES}];
        g->output.videoComposition = canvas;
        g->output.alwaysCopiesSampleData = NO;
        if (g->reader && [g->reader canAddOutput:g->output]) {
            [g->reader addOutput:g->output];
            g->reader.timeRange = CMTimeRangeMake(CMTimeMakeWithSeconds(from, 240000), kCMTimePositiveInfinity);
        }
        if (!g->reader.outputs.count || ![g->reader startReading]) {
            bloqueo_error = g->reader.error.localizedDescription ?: error.localizedDescription ?: @"the video cannot be read";
            return 0;
        }
        return (uint64_t)(__bridge_retained void *)g;
    }
}

// 1 with a picture, 0 at the end, -1 when reading failed.
int32_t bloqueo_run_next(uint64_t run, uint64_t *picture, double *at) {
    @autoreleasepool {
        Running *g = (__bridge Running *)(void *)run;
        CMSampleBufferRef s;
        while ((s = [g->output copyNextSampleBuffer])) {
            CVPixelBufferRef b = CMSampleBufferGetImageBuffer(s);
            if (b) {
                *picture = (uint64_t)(void *)CVPixelBufferRetain(b);
                *at = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(s));
            }
            CFRelease(s);
            if (b) return 1;
        }
        if (g->reader.status != AVAssetReaderStatusFailed) return 0;
        bloqueo_error = g->reader.error.localizedDescription ?: @"the video is damaged";
        return -1;
    }
}

void bloqueo_run_close(uint64_t run) {
    @autoreleasepool { (void)(__bridge_transfer Running *)(void *)run; }
}

// ---- frames between frames ------------------------------------------------------------------------

@interface Between : NSObject {
@public
    VTFrameProcessor *processor;
    CVPixelBufferPoolRef pool;
}
@end
@implementation Between
- (void)dealloc { CVPixelBufferPoolRelease(pool); }
@end

// 0 when this Mac cannot do it.
uint64_t bloqueo_between(uint32_t width, uint32_t height) {
    @autoreleasepool {
        if (@available(macOS 15.4, *)) {
            if (!VTFrameRateConversionConfiguration.isSupported) { bloqueo_error = @"this Mac does not make frames"; return 0; }
            VTFrameRateConversionConfiguration *how = [[VTFrameRateConversionConfiguration alloc] initWithFrameWidth:width frameHeight:height usePrecomputedFlow:NO
                qualityPrioritization:VTFrameRateConversionConfigurationQualityPrioritizationNormal revision:VTFrameRateConversionConfiguration.defaultRevision];
            Between *m = [Between new];
            m->processor = [VTFrameProcessor new];
            NSError *error = nil;
            NSMutableDictionary *pixels = [how.destinationPixelBufferAttributes mutableCopy];
            pixels[(id)kCVPixelBufferMetalCompatibilityKey] = @YES;
            if (how && !CVPixelBufferPoolCreate(NULL, NULL, (__bridge CFDictionaryRef)pixels, &m->pool) && [m->processor startSessionWithConfiguration:how error:&error])
                return (uint64_t)(__bridge_retained void *)m;
            bloqueo_error = error.localizedDescription ?: @"this Mac does not make frames of this size";
        } else {
            bloqueo_error = @"making frames needs macOS 15.4";
        }
        return 0;
    }
}

// Fills `out` with the pictures at `first`, `first` + 1... of the `step` steps from `a` to `b`. `mode`: 1 for any two
// pictures, 2 when `a` was the `b` of the last call, 3 when both are the same as then.
int32_t bloqueo_between_make(uint64_t between, uint64_t a, uint64_t b, uint64_t first, uint64_t step, int32_t mode, uint64_t *out, size_t n) {
    @autoreleasepool {
        Between *m = (__bridge Between *)(void *)between;
        if (@available(macOS 15.4, *)) {
            memset(out, 0, n * sizeof *out);
            NSMutableArray *to = [NSMutableArray new], *phases = [NSMutableArray new];
            BOOL ok = YES;
            for (size_t i = 0; i < n && ok; i++) {
                CVPixelBufferRef p = NULL;
                ok = !CVPixelBufferPoolCreatePixelBuffer(NULL, m->pool, &p);
                out[i] = (uint64_t)(void *)p;
                VTFrameProcessorFrame *f = ok ? [[VTFrameProcessorFrame alloc] initWithBuffer:p presentationTimeStamp:CMTimeMake((int64_t)(first + i), 240)] : nil;
                ok = f != nil;
                if (f) [to addObject:f];
                [phases addObject:@((float)(first + i) / (float)step)];
            }
            VTFrameProcessorFrame *from = [[VTFrameProcessorFrame alloc] initWithBuffer:(CVPixelBufferRef)(void *)a presentationTimeStamp:kCMTimeZero];
            VTFrameProcessorFrame *next = [[VTFrameProcessorFrame alloc] initWithBuffer:(CVPixelBufferRef)(void *)b presentationTimeStamp:CMTimeMake((int64_t)step, 240)];
            VTFrameRateConversionParametersSubmissionMode how = mode == 3 ? VTFrameRateConversionParametersSubmissionModeSequentialReferencesUnchanged
                : mode == 2 ? VTFrameRateConversionParametersSubmissionModeSequential : VTFrameRateConversionParametersSubmissionModeRandom;
            VTFrameRateConversionParameters *job = ok && from && next ? [[VTFrameRateConversionParameters alloc] initWithSourceFrame:from nextFrame:next opticalFlow:nil
                interpolationPhase:phases submissionMode:how destinationFrames:to] : nil;
            NSError *error = nil;
            if (job && [m->processor processWithParameters:job error:&error]) return 0;
            for (size_t i = 0; i < n; i++) CVPixelBufferRelease((CVPixelBufferRef)(void *)out[i]);
            memset(out, 0, n * sizeof *out);
            bloqueo_error = error.localizedDescription ?: @"the frames between two others cannot be made";
        }
        return -1;
    }
}

void bloqueo_between_close(uint64_t between) {
    @autoreleasepool {
        Between *m = (__bridge_transfer Between *)(void *)between;
        if (@available(macOS 15.4, *)) [m->processor endSession];
    }
}
