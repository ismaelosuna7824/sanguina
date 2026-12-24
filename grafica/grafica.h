// Objects and tables shared by the three Objective-C files. Blood knows objects by a number: the
// slot in the low 20 bits, and above it how many times the slot was reused.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <stdatomic.h>

enum { MAX_SIDE = 16384, MAX_VOLUME_SIDE = 2048, MAX_SLOTS = 16, MAX_FRAMES = 2, STREAM_VERTEX = 30, STREAM_INSTANCE = 29 };

typedef enum { K_TEXTURE = 1, K_SAMPLER, K_BUFFER, K_PIPELINE, K_FONT, K_VIDEO } Kind;

// Same order as `Format` in textures.blood.
typedef enum { F_RGBA8, F_BGRA8, F_R8, F_RG8, F_RGBA16F, F_DEPTH32F, F_BC1, F_BC2, F_BC3, F_COUNT } Format;

@class GVideo;

@interface GObject : NSObject { @public uint32_t ident; Kind kind; } @end

@interface GSampler : GObject { @public id<MTLSamplerState> state; } @end

@interface GTexture : GObject {
@public
    id<MTLTexture> tex;
    Format format;
    uint32_t width, height, depth, levels;   // more than one slice: a 3D texture
    BOOL isTarget;
    GSampler *sampler;            // its own, for slots that get no other
    uint64_t used;                // last frame that uses it
    CAMetalLayer *layer;          // of a texture that stands for a layer
    id<CAMetalDrawable> drawable; // only while a frame is encoded
    id backing;                   // of a video frame: keeps its pixels
    uint64_t counted;             // bytes of `tex` in the statistics
}
@end

@interface GBuffer : GObject {
@public
    id<MTLBuffer> buf;
    uint64_t length, used;
    int32_t maxIndex;             // -1: not an index buffer
}
@end

@interface GGpu : NSObject {
@public
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    NSString *message;            // why the last call failed
    // Slots.
    GObject *__strong *slots;
    uint16_t *reused;
    uint32_t count, capacity;
    uint32_t *vacant, vacantCount;
    // Work for the start of the next frame: uploads to things in use, clears and mipmaps.
    NSMutableArray *pending;
    // Frames.
    dispatch_semaphore_t slotsFree;
    NSMutableArray<id<MTLBuffer>> *spare;
    uint64_t serial;
    _Atomic uint64_t completed;
    // Shaders.
    NSOperationQueue *compiler;
    NSMutableDictionary<NSString *, id> *libraries;
    // What slots nobody filled read.
    id<MTLTexture> white, whiteCube, sameColor;
    id<MTLSamplerState> plain;
    NSMutableArray<GVideo *> *videos;
    // Written by completion handlers.
    NSLock *lock;
    NSString *fault;
    double gpuLast, gpuTotal;
    uint64_t frames, faults;
}
@end

static inline GGpu *G(uint64_t host) { return (__bridge GGpu *)(void *)host; }

static inline NSString *text(const uint8_t *p, size_t n) {
    return [[NSString alloc] initWithBytes:p length:n encoding:NSUTF8StringEncoding] ?: @"";
}

// The object, if the number is of this kind and still alive.
static inline id find(GGpu *g, uint32_t ident, Kind kind) {
    uint32_t slot = ident & 0xFFFFF;
    if (!slot || slot > g->count) return nil;
    GObject *o = g->slots[slot - 1];
    return o && o->ident == ident && o->kind == kind ? o : nil;
}

uint32_t grafica_add(GGpu *g, GObject *o, Kind kind);  // 0 with a message when full
void grafica_drop(GGpu *g, uint32_t ident);
void grafica_put(GTexture *t, id<MTLTexture> tex);     // changes the Metal texture and the statistics

// video_mac.m
void grafica_videos_show(GGpu *g, NSMutableArray *old);
void grafica_video_end(GVideo *v);
