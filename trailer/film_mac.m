// The film: frames and sound go into an MP4 with AVAssetWriter.
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#include "trailer.h"

NSString *trailer_error;

uint64_t trailer_message(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSData *d = [trailer_error ?: @"" dataUsingEncoding:NSUTF8StringEncoding];
        size_t n = MIN(d.length, cap);
        memcpy(out, d.bytes, n);
        return n;
    }
}

@interface Film : NSObject {
@public
    AVAssetWriter *writer;
    AVAssetWriterInput *video, *audio;
    AVAssetWriterInputPixelBufferAdaptor *pixels;
    CMAudioFormatDescriptionRef format;
    NSData *sound;
    size_t sent;
    uint32_t width, height, fps, rate;
}
@end
@implementation Film
- (void)dealloc { if (format) CFRelease(format); }
@end

static int32_t failed(Film *f, NSString *what) {
    trailer_error = [NSString stringWithFormat:@"%@: %@", what, f->writer.error.localizedDescription ?: @"unknown reason"];
    return -1;
}

// `samples`: the whole sound, left and right in turns.
uint64_t trailer_film_open(const uint8_t *path, size_t n, uint32_t width, uint32_t height, uint32_t fps, uint32_t bits, uint32_t rate, const float *samples, size_t count) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:trailer_text(path, n)];
        [NSFileManager.defaultManager removeItemAtURL:url error:nil];
        Film *f = [Film new];
        f->width = width; f->height = height; f->fps = fps; f->rate = rate;
        NSError *e = nil;
        f->writer = [AVAssetWriter assetWriterWithURL:url fileType:AVFileTypeMPEG4 error:&e];
        if (!f->writer) { trailer_error = e.localizedDescription; return 0; }
        f->writer.shouldOptimizeForNetworkUse = YES;
        NSDictionary *color = @{AVVideoColorPrimariesKey: AVVideoColorPrimaries_ITU_R_709_2, AVVideoTransferFunctionKey: AVVideoTransferFunction_ITU_R_709_2, AVVideoYCbCrMatrixKey: AVVideoYCbCrMatrix_ITU_R_709_2};
        f->video = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:@{
            AVVideoCodecKey: AVVideoCodecTypeH264, AVVideoWidthKey: @(width), AVVideoHeightKey: @(height), AVVideoColorPropertiesKey: color,
            AVVideoCompressionPropertiesKey: @{AVVideoAverageBitRateKey: @(bits), AVVideoProfileLevelKey: AVVideoProfileLevelH264HighAutoLevel, AVVideoExpectedSourceFrameRateKey: @(fps),
                                               AVVideoMaxKeyFrameIntervalKey: @(fps * 2), AVVideoAllowFrameReorderingKey: @YES, AVVideoH264EntropyModeKey: AVVideoH264EntropyModeCABAC}}];
        f->pixels = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:f->video sourcePixelBufferAttributes:@{
            (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA), (id)kCVPixelBufferWidthKey: @(width), (id)kCVPixelBufferHeightKey: @(height)}];
        f->audio = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:@{
            AVFormatIDKey: @(kAudioFormatMPEG4AAC), AVSampleRateKey: @(rate), AVNumberOfChannelsKey: @2, AVEncoderBitRateKey: @192000}];
        AudioStreamBasicDescription d = {.mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
                                         .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8, .mChannelsPerFrame = 2, .mBitsPerChannel = 32};
        CMAudioFormatDescriptionCreate(NULL, &d, 0, NULL, 0, NULL, NULL, &f->format);
        f->sound = [NSData dataWithBytes:samples length:count * sizeof *samples];
        f->video.expectsMediaDataInRealTime = f->audio.expectsMediaDataInRealTime = NO;
        [f->writer addInput:f->video];
        [f->writer addInput:f->audio];
        if (![f->writer startWriting]) { failed(f, @"the film cannot start"); return 0; }
        [f->writer startSessionAtSourceTime:kCMTimeZero];
        return (uint64_t)(__bridge_retained void *)f;
    }
}

static BOOL writing(Film *f) { return f->writer.status == AVAssetWriterStatusWriting; }

// Sends the sound up to a sample, a tenth of a second at a time, while the encoder takes it.
static BOOL send_sound(Film *f, size_t until) {
    until = MIN(until, f->sound.length / 8);
    BOOL ok = YES;
    while (ok && f->sent < until && f->audio.readyForMoreMediaData) {
        size_t frames = MIN(until - f->sent, f->rate / 10), bytes = frames * 8;
        CMBlockBufferRef block = NULL;
        CMSampleBufferRef sample = NULL;
        CMBlockBufferCreateWithMemoryBlock(NULL, NULL, bytes, NULL, NULL, 0, bytes, kCMBlockBufferAssureMemoryNowFlag, &block);
        CMBlockBufferReplaceDataBytes((const char *)f->sound.bytes + f->sent * 8, block, 0, bytes);
        CMAudioSampleBufferCreateReadyWithPacketDescriptions(NULL, block, f->format, (CMItemCount)frames, CMTimeMake((int64_t)f->sent, (int32_t)f->rate), NULL, &sample);
        ok = sample && [f->audio appendSampleBuffer:sample];
        if (sample) CFRelease(sample);
        if (block) CFRelease(block);
        f->sent += frames;
    }
    return ok;
}

// Waits until the encoder takes a frame. The writer keeps both tracks together, so that it may be waiting for sound.
static BOOL ready(Film *f) {
    while (!f->video.readyForMoreMediaData && writing(f)) {
        if (!send_sound(f, SIZE_MAX)) return NO;
        usleep(500);
    }
    return writing(f);
}

// Rows of RGBA8. The numbers are kept as they are: only the matrix of BT.709 turns them into luma and chroma.
int32_t trailer_film_frame(uint64_t film, uint64_t index, const uint8_t *rgba, size_t n) {
    @autoreleasepool {
        Film *f = (__bridge Film *)(void *)film;
        if (n != (size_t)f->width * f->height * 4) { trailer_error = @"a frame of the wrong size"; return -1; }
        if (!ready(f)) return failed(f, @"the film stopped");
        CVPixelBufferRef b = NULL;
        if (CVPixelBufferPoolCreatePixelBuffer(NULL, f->pixels.pixelBufferPool, &b)) return failed(f, @"no memory for a frame");
        CVBufferSetAttachment(b, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(b, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(b, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVPixelBufferLockBaseAddress(b, 0);
        uint8_t *to = CVPixelBufferGetBaseAddress(b);
        size_t row = CVPixelBufferGetBytesPerRow(b);
        for (uint32_t y = 0; y < f->height; y++) {
            const uint32_t *in = (const uint32_t *)(const void *)(rgba + (size_t)y * f->width * 4);
            uint32_t *out = (uint32_t *)(void *)(to + y * row);
            for (uint32_t x = 0; x < f->width; x++) out[x] = (in[x] & 0xff00ff00u) | (in[x] & 0xffu) << 16 | (in[x] >> 16 & 0xffu);
        }
        CVPixelBufferUnlockBaseAddress(b, 0);
        BOOL ok = [f->pixels appendPixelBuffer:b withPresentationTime:CMTimeMake((int64_t)index, (int32_t)f->fps)];
        CVPixelBufferRelease(b);
        if (!ok || !send_sound(f, (size_t)((index + 1) * f->rate / f->fps))) return failed(f, @"a frame was refused");
        return 0;
    }
}

int32_t trailer_film_close(uint64_t film, uint64_t frames) {
    @autoreleasepool {
        Film *f = (__bridge_transfer Film *)(void *)film;
        [f->video markAsFinished];
        while (f->sent < f->sound.length / 8 && writing(f)) {
            if (!send_sound(f, SIZE_MAX)) return failed(f, @"the sound was refused");
            usleep(500);
        }
        [f->audio markAsFinished];
        [f->writer endSessionAtSourceTime:CMTimeMake((int64_t)frames, (int32_t)f->fps)];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [f->writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        return f->writer.status == AVAssetWriterStatusCompleted ? 0 : failed(f, @"the film cannot be finished");
    }
}
