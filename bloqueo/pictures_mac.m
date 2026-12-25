// Pictures: Metal textures, rows and image files in, 10-bit video frames out. A picture is a retained
// CVPixelBuffer, which `bloqueo_drop` gives back.
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>
#import <sys/xattr.h>
#include "host.h"

NSString *bloqueo_error;

uint64_t bloqueo_message(uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSData *d = [bloqueo_error ?: @"" dataUsingEncoding:NSUTF8StringEncoding];
        size_t n = MIN(d.length, cap);
        memcpy(out, d.bytes, n);
        return n;
    }
}

void bloqueo_tag(CVPixelBufferRef b, BOOL srgb) {
    CVBufferSetAttachment(b, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(b, kCVImageBufferTransferFunctionKey, srgb ? kCVImageBufferTransferFunction_sRGB : kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(b, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
}

@interface Easel : NSObject {
@public
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLComputePipelineState> video, rows;
    id<MTLBuffer> out;
    CVMetalTextureCacheRef cache;
    CVPixelBufferPoolRef frames;
    size_t width, height;
}
@end
@implementation Easel
- (void)dealloc {
    if (cache) CFRelease(cache);
    CVPixelBufferPoolRelease(frames);
}
@end

uint64_t bloqueo_easel(const uint8_t *msl, size_t n) {
    @autoreleasepool {
        Easel *e = [Easel new];
        NSError *why = nil;
        e->device = MTLCreateSystemDefaultDevice();
        id<MTLLibrary> library = [e->device newLibraryWithSource:bloqueo_text(msl, n) options:nil error:&why];
        if (library) e->video = [e->device newComputePipelineStateWithFunction:[library newFunctionWithName:@"to_video"] error:&why];
        if (e->video) e->rows = [e->device newComputePipelineStateWithFunction:[library newFunctionWithName:@"to_rows"] error:&why];
        e->queue = [e->device newCommandQueue];
        if (!e->rows || !e->queue || CVMetalTextureCacheCreate(NULL, NULL, e->device, NULL, &e->cache)) {
            bloqueo_error = why.localizedDescription ?: @"this Mac has no Metal device";
            return 0;
        }
        return (uint64_t)(__bridge_retained void *)e;
    }
}

void bloqueo_easel_close(uint64_t easel) {
    @autoreleasepool { (void)(__bridge_transfer Easel *)(void *)easel; }
}

void bloqueo_drop(uint64_t picture) { CVPixelBufferRelease((CVPixelBufferRef)(void *)picture); }

uint64_t bloqueo_keep(uint64_t picture) { return (uint64_t)(void *)CVPixelBufferRetain((CVPixelBufferRef)(void *)picture); }

static CVPixelBufferRef surface(OSType format, size_t width, size_t height) {
    NSDictionary *how = @{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}, (id)kCVPixelBufferMetalCompatibilityKey: @YES};
    CVPixelBufferRef b = NULL;
    if (CVPixelBufferCreate(NULL, width, height, format, (__bridge CFDictionaryRef)how, &b)) bloqueo_error = @"no memory for a picture";
    return b;
}

uint64_t bloqueo_rows(uint32_t width, uint32_t height, const uint8_t *rgba, size_t n) {
    @autoreleasepool {
        if (!width || !height || n != (size_t)width * height * 4) { bloqueo_error = @"rows of the wrong size"; return 0; }
        CVPixelBufferRef b = surface(kCVPixelFormatType_32BGRA, width, height);
        if (!b) return 0;
        CVPixelBufferLockBaseAddress(b, 0);
        uint8_t *to = CVPixelBufferGetBaseAddress(b);
        size_t row = CVPixelBufferGetBytesPerRow(b);
        for (size_t y = 0; y < height; y++) {
            for (size_t x = 0; x < width; x++) {
                const uint8_t *in = rgba + (y * width + x) * 4;
                uint8_t *o = to + y * row + x * 4;
                o[0] = in[2]; o[1] = in[1]; o[2] = in[0]; o[3] = in[3];
            }
        }
        CVPixelBufferUnlockBaseAddress(b, 0);
        return (uint64_t)(void *)b;
    }
}

// An image file, upright, at most `side` pixels long, over black.
uint64_t bloqueo_load(const uint8_t *path, size_t n, uint32_t side) {
    @autoreleasepool {
        CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:bloqueo_text(path, n)], NULL);
        NSDictionary *how = @{(id)kCGImageSourceCreateThumbnailFromImageAlways: @YES, (id)kCGImageSourceCreateThumbnailWithTransform: @YES,
                              (id)kCGImageSourceThumbnailMaxPixelSize: @(side)};
        CGImageRef image = source ? CGImageSourceCreateThumbnailAtIndex(source, 0, (__bridge CFDictionaryRef)how) : NULL;
        if (source) CFRelease(source);
        if (!image) { bloqueo_error = @"macOS cannot read this picture"; return 0; }
        size_t width = CGImageGetWidth(image), height = CGImageGetHeight(image);
        CVPixelBufferRef b = surface(kCVPixelFormatType_64RGBAHalf, width, height);
        if (b) {
            CVPixelBufferLockBaseAddress(b, 0);
            size_t row = CVPixelBufferGetBytesPerRow(b);
            memset(CVPixelBufferGetBaseAddress(b), 0, row * height);
            CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceExtendedSRGB);
            CGContextRef c = CGBitmapContextCreate(CVPixelBufferGetBaseAddress(b), width, height, 16, row, space,
                                                   (uint32_t)kCGImageAlphaPremultipliedLast | (uint32_t)kCGBitmapFloatComponents | (uint32_t)kCGBitmapByteOrder16Little);
            if (c) CGContextDrawImage(c, CGRectMake(0, 0, width, height), image);
            CVPixelBufferUnlockBaseAddress(b, 0);
            CGColorSpaceRelease(space);
            if (c) CGContextRelease(c);
            else { CVPixelBufferRelease(b); b = NULL; bloqueo_error = @"macOS cannot draw this picture"; }
        }
        CGImageRelease(image);
        return (uint64_t)(void *)b;
    }
}

static id<MTLTexture> plane(Easel *e, CVPixelBufferRef b, size_t index, MTLPixelFormat format, NSMutableArray *keep) {
    BOOL planar = CVPixelBufferIsPlanar(b);
    size_t width = planar ? CVPixelBufferGetWidthOfPlane(b, index) : CVPixelBufferGetWidth(b);
    size_t height = planar ? CVPixelBufferGetHeightOfPlane(b, index) : CVPixelBufferGetHeight(b);
    CVMetalTextureRef t = NULL;
    NSDictionary *how = @{(id)kCVMetalTextureUsage: @(MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite)};
    if (CVMetalTextureCacheCreateTextureFromImage(NULL, e->cache, b, (__bridge CFDictionaryRef)how, format, width, height, index, &t)) return nil;
    id<MTLTexture> texture = CVMetalTextureGetTexture(t);
    [keep addObject:(__bridge_transfer id)t];
    return texture;
}

// What a shader reads of a picture, or of a texture of somebody else. Numbers are kept as they are written.
static id<MTLTexture> readable(Easel *e, BOOL isTexture, uint64_t from, NSMutableArray *keep) {
    if (isTexture) {
        id<MTLTexture> t = (__bridge id<MTLTexture>)(void *)from;
        if (t.device != e->device || !(t.usage & MTLTextureUsageShaderRead) || t.textureType != MTLTextureType2D) {
            bloqueo_error = @"the texture is not a flat one that shaders can read";
            return nil;
        }
        if (t.pixelFormat == MTLPixelFormatBGRA8Unorm_sRGB) return [t newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm];
        if (t.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB) return [t newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm];
        return t;
    }
    CVPixelBufferRef b = (CVPixelBufferRef)(void *)from;
    OSType f = CVPixelBufferGetPixelFormatType(b);
    MTLPixelFormat format = f == kCVPixelFormatType_32BGRA ? MTLPixelFormatBGRA8Unorm : f == kCVPixelFormatType_64RGBAHalf ? MTLPixelFormatRGBA16Float : MTLPixelFormatInvalid;
    id<MTLTexture> t = format == MTLPixelFormatInvalid ? nil : plane(e, b, 0, format, keep);
    if (!t) bloqueo_error = @"a picture that is neither BGRA nor half floats";
    return t;
}

void bloqueo_size(int32_t isTexture, uint64_t from, uint32_t *width, uint32_t *height) {
    if (isTexture) {
        id<MTLTexture> t = (__bridge id<MTLTexture>)(void *)from;
        *width = (uint32_t)t.width; *height = (uint32_t)t.height;
    } else {
        *width = (uint32_t)CVPixelBufferGetWidth((CVPixelBufferRef)(void *)from);
        *height = (uint32_t)CVPixelBufferGetHeight((CVPixelBufferRef)(void *)from);
    }
}

typedef struct {
    float part[4];      // x, y, width and height of the piece of the source to show, 0 to 1
    float part2[4];     // the same of the second source
    float rows[3][4];   // the user's colours: a matrix, and in the last column what is added
    uint32_t size[2];   // of the result
    float weight;       // of the second source
    uint32_t two;
    float power;        // of the curve before the matrix; 0 without colours
    float unused[3];
} Job;

// `look`: nothing, or the exponent, the matrix by rows and what is added.
static BOOL set_look(Job *job, const float *look, size_t n) {
    if (n && n != 11) { bloqueo_error = @"colours that are not eleven numbers"; return NO; }
    if (n) {
        job->power = look[0];
        for (int i = 0; i < 9; i++) job->rows[i / 3][i % 3] = look[1 + i];
        for (int i = 0; i < 3; i++) job->rows[i][3] = look[10];
    }
    return YES;
}

static BOOL run(id<MTLCommandBuffer> work) {
    [work commit];
    [work waitUntilCompleted];
    if (work.status == MTLCommandBufferStatusCompleted) return YES;
    bloqueo_error = work.error.localizedDescription ?: @"the GPU failed";
    return NO;
}

// One frame of 10-bit video. `second` may be 0. The sources can be reused as soon as this returns.
uint64_t bloqueo_frame(uint64_t easel, int32_t isTexture, uint64_t first, uint64_t second, float weight, const float *parts, size_t eight,
                       const float *look, size_t colours, uint32_t width, uint32_t height, int32_t srgb) {
    @autoreleasepool {
        Easel *e = (__bridge Easel *)(void *)easel;
        if (eight != 8) return 0;
        if (!e->frames || e->width != width || e->height != height) {
            CVPixelBufferPoolRelease(e->frames);
            e->frames = NULL;
            NSDictionary *how = @{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange), (id)kCVPixelBufferWidthKey: @(width),
                                  (id)kCVPixelBufferHeightKey: @(height), (id)kCVPixelBufferIOSurfacePropertiesKey: @{}, (id)kCVPixelBufferMetalCompatibilityKey: @YES};
            if (CVPixelBufferPoolCreate(NULL, NULL, (__bridge CFDictionaryRef)how, &e->frames)) { bloqueo_error = @"no memory for frames"; return 0; }
            e->width = width; e->height = height;
        }
        NSMutableArray *keep = [NSMutableArray new];
        id<MTLTexture> a = readable(e, isTexture, first, keep);
        id<MTLTexture> b = second ? readable(e, isTexture, second, keep) : a;
        if (!a || !b) return 0;
        CVPixelBufferRef out = NULL;
        if (CVPixelBufferPoolCreatePixelBuffer(NULL, e->frames, &out)) { bloqueo_error = @"no memory for a frame"; return 0; }
        bloqueo_tag(out, srgb);
        id<MTLTexture> luma = plane(e, out, 0, MTLPixelFormatR16Unorm, keep), chroma = plane(e, out, 1, MTLPixelFormatRG16Unorm, keep);
        Job job = {.size = {width, height}, .weight = weight, .two = second != 0};
        if (!set_look(&job, look, colours)) { CVPixelBufferRelease(out); return 0; }
        memcpy(job.part, parts, sizeof job.part);
        memcpy(job.part2, parts + 4, sizeof job.part2);
        id<MTLCommandBuffer> work = [e->queue commandBuffer];
        id<MTLComputeCommandEncoder> c = [work computeCommandEncoder];
        [c setComputePipelineState:e->video];
        [c setTexture:a atIndex:0];
        [c setTexture:b atIndex:1];
        [c setTexture:luma atIndex:2];
        [c setTexture:chroma atIndex:3];
        [c setBytes:&job length:sizeof job atIndex:0];
        [c dispatchThreads:MTLSizeMake(width / 2, height / 2, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
        [c endEncoding];
        if (luma && chroma && run(work)) return (uint64_t)(void *)out;
        CVPixelBufferRelease(out);
        return 0;
    }
}

// The same picture as RGBA8 rows of another size.
int32_t bloqueo_read(uint64_t easel, int32_t isTexture, uint64_t from, const float *part, size_t four, const float *look, size_t colours,
                     uint32_t width, uint32_t height, uint8_t *rgba, size_t n) {
    @autoreleasepool {
        Easel *e = (__bridge Easel *)(void *)easel;
        NSMutableArray *keep = [NSMutableArray new];
        id<MTLTexture> t = readable(e, isTexture, from, keep);
        if (!t || four != 4 || n != (size_t)width * height * 4) return -1;
        if (e->out.length < n) e->out = [e->device newBufferWithLength:n options:MTLResourceStorageModeShared];
        Job job = {.size = {width, height}};
        if (!set_look(&job, look, colours)) return -1;
        memcpy(job.part, part, sizeof job.part);
        id<MTLCommandBuffer> work = [e->queue commandBuffer];
        id<MTLComputeCommandEncoder> c = [work computeCommandEncoder];
        [c setComputePipelineState:e->rows];
        [c setTexture:t atIndex:0];
        [c setBytes:&job length:sizeof job atIndex:0];
        [c setBuffer:e->out offset:0 atIndex:1];
        [c dispatchThreads:MTLSizeMake(width, height, 1) threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
        [c endEncoding];
        if (!run(work)) return -1;
        memcpy(rgba, e->out.contents, n);
        return 0;
    }
}

int32_t bloqueo_png(const uint8_t *path, size_t n, uint32_t width, uint32_t height, const uint8_t *rgba, size_t bytes, int32_t srgb) {
    @autoreleasepool {
        if (bytes != (size_t)width * height * 4) { bloqueo_error = @"rows of the wrong size"; return -1; }
        // The space in which macOS shows such a video, which is not the one that Core Graphics calls BT.709.
        NSDictionary *video = @{(id)kCVImageBufferColorPrimariesKey: (id)kCVImageBufferColorPrimaries_ITU_R_709_2, (id)kCVImageBufferTransferFunctionKey: (id)kCVImageBufferTransferFunction_ITU_R_709_2,
                                (id)kCVImageBufferYCbCrMatrixKey: (id)kCVImageBufferYCbCrMatrix_ITU_R_709_2};
        CGColorSpaceRef space = srgb ? CGColorSpaceCreateWithName(kCGColorSpaceSRGB) : CVImageBufferCreateColorSpaceFromAttachments((__bridge CFDictionaryRef)video);
        CGDataProviderRef data = CGDataProviderCreateWithData(NULL, rgba, bytes, NULL);
        CGImageRef image = CGImageCreate(width, height, 8, 32, (size_t)width * 4, space, (uint32_t)kCGImageAlphaNoneSkipLast, data, NULL, false, kCGRenderingIntentDefault);
        CGImageDestinationRef to = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:bloqueo_text(path, n)], CFSTR("public.png"), 1, NULL);
        BOOL ok = NO;
        if (image && to) {
            CGImageDestinationAddImage(to, image, NULL);
            ok = CGImageDestinationFinalize(to);
        }
        if (to) CFRelease(to);
        CGImageRelease(image);
        CGDataProviderRelease(data);
        CGColorSpaceRelease(space);
        if (!ok) bloqueo_error = @"the picture cannot be written";
        return ok ? 0 : -1;
    }
}

int32_t bloqueo_mark(const uint8_t *path, size_t n, const uint8_t *name, size_t m, const uint8_t *value, size_t size) {
    @autoreleasepool {
        if (!setxattr(bloqueo_text(path, n).fileSystemRepresentation, bloqueo_text(name, m).UTF8String, value, size, 0, 0)) return 0;
        bloqueo_error = @(strerror(errno));
        return -1;
    }
}

int64_t bloqueo_marked(const uint8_t *path, size_t n, const uint8_t *name, size_t m, uint8_t *out, size_t cap) {
    @autoreleasepool { return getxattr(bloqueo_text(path, n).fileSystemRepresentation, bloqueo_text(name, m).UTF8String, out, cap, 0, 0); }
}
