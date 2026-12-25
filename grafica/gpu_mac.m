// Metal: objects, pipelines, and the frames that Blood records as bytes.
#include "grafica.h"

// These mirror the structs of the same name in host.blood.
typedef struct { uint32_t format, width, height, depth, levels, target, compact, sampler; } GraficaTexture;
typedef struct {
    uint32_t format, blend[6], write_mask, has_depth, compare, depth_write, cull_back;
    uint32_t stride, instance_stride;
    float bias, bias_slope;
} GraficaPipeline;
typedef struct { uint32_t location, format, offset, stream; } GraficaAttribute;
typedef struct { uint32_t index, draws, skipped, presented; } GraficaResult;
typedef struct { double gpu_last, gpu_total; uint64_t frames, texture_bytes, buffer_bytes, faults; } GraficaStats;

static _Atomic uint64_t T_bytes, B_bytes;

@implementation GObject @end

@implementation GTexture
- (void)dealloc { atomic_fetch_sub(&T_bytes, counted); }
@end

void grafica_put(GTexture *t, id<MTLTexture> tex) {
    uint64_t now = tex.allocatedSize;
    atomic_fetch_add(&T_bytes, now - t->counted);
    t->counted = now;
    t->tex = tex;
}

@implementation GBuffer
- (void)dealloc { if (buf) atomic_fetch_sub(&B_bytes, buf.allocatedSize); }
@end

@implementation GSampler @end

@interface GLibrary : NSObject { @public id<MTLLibrary> lib; NSString *error; NSOperation *work; } @end
@implementation GLibrary @end

enum { P_COMPILING, P_READY, P_FAILED };

@interface GPipeline : GObject {
@public
    _Atomic int state;            // the fields below are written before it leaves P_COMPILING
    NSString *error;
    id<MTLRenderPipelineState> pipe;
    id<MTLDepthStencilState> depth;
    Format format;
    BOOL cull;
    float bias, slope;
    // By stream: bytes between elements and bytes an element reads, 0 without attributes.
    uint32_t stride[2], extent[2];
    // By stage, from Metal's reflection.
    uint32_t uniforms[2], textures[2], cubes[2], volumes[2], samplers[2];
    // What the frame being submitted decided about it.
    uint64_t seen;
    BOOL armed;
}
@end
@implementation GPipeline @end

typedef enum { W_TEXTURE, W_BUFFER, W_CLEAR, W_MIPS } WorkKind;
@interface GWork : NSObject {
@public
    WorkKind kind;
    GTexture *texture;
    GBuffer *buffer;
    id<MTLBuffer> bytes;
    uint32_t level;
    uint64_t offset, length;
}
@end
@implementation GWork @end

@implementation GGpu
- (void)dealloc { free(slots); free(reused); free(vacant); }
@end

static const MTLPixelFormat PIXELS[F_COUNT] = {
    MTLPixelFormatRGBA8Unorm, MTLPixelFormatBGRA8Unorm, MTLPixelFormatR8Unorm, MTLPixelFormatRG8Unorm,
    MTLPixelFormatRGBA16Float, MTLPixelFormatDepth32Float, MTLPixelFormatBC1_RGBA, MTLPixelFormatBC2_RGBA, MTLPixelFormatBC3_RGBA};

static uint32_t side_at(uint32_t side, uint32_t level) { return MAX(side >> level, 1u); }

static uint64_t row_bytes(Format f, uint32_t width) {
    static const uint8_t TEXEL[F_COUNT] = {4, 4, 1, 2, 8, 4, 0, 0, 0};
    if (f >= F_BC1) return (uint64_t)(width + 3) / 4 * (f == F_BC1 ? 8 : 16);
    return (uint64_t)width * TEXEL[f];
}

static uint64_t row_count(Format f, uint32_t height) { return f >= F_BC1 ? (height + 3) / 4 : height; }

// Bytes of all the slices of a level: more would be a mistake, not a color table.
static const uint64_t MAX_VOLUME_BYTES = 1u << 28;

static int32_t failed(GGpu *g, NSString *why) { g->message = why; return -1; }

// ---- objects -----------------------------------------------------------------------------------

uint32_t grafica_add(GGpu *g, GObject *o, Kind kind) {
    uint32_t slot;
    if (g->vacantCount) {
        slot = g->vacant[--g->vacantCount];
    } else {
        if (g->count == 0xFFFFF) { failed(g, @"too many GPU objects"); return 0; }
        if (g->count == g->capacity) {
            uint32_t cap = MAX(g->capacity * 2, 64u);
            GObject *__strong *slots = (GObject *__strong *)calloc(cap, sizeof *slots);
            if (g->count) memcpy((void *)slots, (void *)g->slots, g->count * sizeof *slots);
            free((void *)g->slots);
            g->slots = slots;
            g->reused = realloc(g->reused, cap * sizeof *g->reused);
            g->vacant = realloc(g->vacant, cap * sizeof *g->vacant);
            g->capacity = cap;
        }
        g->reused[g->count] = 0;
        slot = ++g->count;
    }
    o->ident = (uint32_t)g->reused[slot - 1] << 20 | slot;
    o->kind = kind;
    g->slots[slot - 1] = o;
    return o->ident;
}

void grafica_drop(GGpu *g, uint32_t ident) {
    uint32_t slot = ident & 0xFFFFF;
    if (!slot || slot > g->count || !g->slots[slot - 1] || g->slots[slot - 1]->ident != ident) return;
    g->slots[slot - 1] = nil;
    // A slot whose numbers ran out stays empty: an old handle must never name a new object.
    if (++g->reused[slot - 1] < 0xFFF) g->vacant[g->vacantCount++] = slot;
}

void grafica_free(uint64_t host, uint32_t ident) { @autoreleasepool { grafica_drop(G(host), ident); } }

static BOOL in_use(GGpu *g, uint64_t used) { return used > atomic_load(&g->completed); }

static id<MTLTexture> white(GGpu *g, MTLTextureDescriptor *d, uint32_t faces) {
    id<MTLTexture> t = [g->device newTextureWithDescriptor:d];
    uint32_t white = 0xFFFFFFFF;
    for (uint32_t i = 0; i < faces; i++)
        [t replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 slice:i withBytes:&white bytesPerRow:4 bytesPerImage:4];
    return t;
}

// Answers the color it is asked with, so a missing color table changes nothing. The first and last
// texels hold the ends of the range, which linear filtering would not reach.
static id<MTLTexture> same_color(GGpu *g) {
    enum { N = 32 };
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = MTLTextureType3D;
    d.pixelFormat = MTLPixelFormatRGBA8Unorm;
    d.width = d.height = d.depth = N;
    id<MTLTexture> t = [g->device newTextureWithDescriptor:d];
    uint8_t ramp[N], slice[N][N][4];
    for (int i = 0; i < N; i++) ramp[i] = i == 0 ? 0 : i == N - 1 ? 255 : (uint8_t)lround((i + 0.5) / N * 255);
    for (int z = 0; z < N; z++) {
        for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
            slice[y][x][0] = ramp[x]; slice[y][x][1] = ramp[y]; slice[y][x][2] = ramp[z]; slice[y][x][3] = 255;
        }
        [t replaceRegion:MTLRegionMake3D(0, 0, z, N, N, 1) mipmapLevel:0 slice:0 withBytes:slice bytesPerRow:N * 4 bytesPerImage:sizeof slice];
    }
    return t;
}

uint64_t grafica_open(void) {
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) return 0;
        GGpu *g = [GGpu new];
        g->device = device;
        g->queue = [device newCommandQueue];
        g->pending = [NSMutableArray new];
        g->slotsFree = dispatch_semaphore_create(MAX_FRAMES);
        g->spare = [NSMutableArray new];
        g->compiler = [NSOperationQueue new];
        g->compiler.maxConcurrentOperationCount = MAX(2, NSProcessInfo.processInfo.activeProcessorCount / 2);
        g->compiler.qualityOfService = NSQualityOfServiceUserInitiated;
        g->libraries = [NSMutableDictionary new];
        g->videos = [NSMutableArray new];
        g->lock = [NSLock new];
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
        g->white = white(g, d, 1);
        g->whiteCube = white(g, [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm size:1 mipmapped:NO], 6);
        g->sameColor = same_color(g);
        MTLSamplerDescriptor *linear = [MTLSamplerDescriptor new];
        linear.minFilter = linear.magFilter = MTLSamplerMinMagFilterLinear;
        g->plain = [device newSamplerStateWithDescriptor:linear];
        return (uint64_t)(__bridge_retained void *)g;
    }
}

// Waits for the completion handlers too, which `waitUntilCompleted` does not.
static void idle(GGpu *g) {
    for (int i = 0; i < MAX_FRAMES; i++) dispatch_semaphore_wait(g->slotsFree, DISPATCH_TIME_FOREVER);
    for (int i = 0; i < MAX_FRAMES; i++) dispatch_semaphore_signal(g->slotsFree);
}

void grafica_idle(uint64_t host) { @autoreleasepool { idle(G(host)); } }

void grafica_close(uint64_t host) {
    @autoreleasepool {
        GGpu *g = (__bridge_transfer GGpu *)(void *)host;
        idle(g);
        [g->compiler waitUntilAllOperationsAreFinished];
        for (GVideo *v in g->videos) grafica_video_end(v);
        for (uint32_t i = 0; i < g->count; i++) g->slots[i] = nil;
    }
}

uint64_t grafica_message(uint64_t host, uint8_t *out, size_t cap) {
    @autoreleasepool {
        NSData *d = [G(host)->message ?: @"" dataUsingEncoding:NSUTF8StringEncoding];
        size_t n = MIN(d.length, cap);
        memcpy(out, d.bytes, n);
        return n;
    }
}

// Moves the last GPU fault to the message. 1 if there was one.
int32_t grafica_fault(uint64_t host) {
    GGpu *g = G(host);
    [g->lock lock];
    NSString *f = g->fault;
    g->fault = nil;
    [g->lock unlock];
    if (f) g->message = f;
    return f != nil;
}

void grafica_stats(uint64_t host, GraficaStats *s) {
    GGpu *g = G(host);
    [g->lock lock];
    *s = (GraficaStats){g->gpuLast, g->gpuTotal, g->frames, atomic_load(&T_bytes), atomic_load(&B_bytes), g->faults};
    [g->lock unlock];
}

// ---- textures ----------------------------------------------------------------------------------

uint32_t grafica_texture(uint64_t host, const GraficaTexture *d) {
    @autoreleasepool {
        GGpu *g = G(host);
        BOOL volume = d->depth > 1;
        uint32_t longest = MAX(MAX(d->width, d->height), d->depth);
        if (d->format >= F_COUNT || !d->width || !d->height || !d->depth || longest > (volume ? MAX_VOLUME_SIDE : MAX_SIDE) || !d->levels ||
            d->levels > 32 - (uint32_t)__builtin_clz(longest) || (d->format == F_DEPTH32F && !d->target) || (d->format >= F_BC1 && d->target) ||
            (volume && (d->target || d->format >= F_DEPTH32F || row_bytes(d->format, d->width) * d->height * d->depth > MAX_VOLUME_BYTES)))
            { failed(g, @"bad texture size or format"); return 0; }
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:PIXELS[d->format] width:d->width height:d->height mipmapped:NO];
        if (volume) { t.textureType = MTLTextureType3D; t.depth = d->depth; }
        t.mipmapLevelCount = d->levels;
        t.usage = MTLTextureUsageShaderRead | (d->target ? MTLTextureUsageRenderTarget : 0);
        // Shared memory takes pixels without a staging copy; targets are compressed only when private.
        t.storageMode = d->target ? MTLStorageModePrivate : MTLStorageModeShared;
        // Half the memory, where the GPU has it.
        if (d->target && d->compact && [g->device supportsFamily:MTLGPUFamilyApple8]) t.compressionType = MTLTextureCompressionTypeLossy;
        GTexture *o = [GTexture new];
        grafica_put(o, [g->device newTextureWithDescriptor:t]);
        if (!o->tex) { failed(g, @"not enough memory for a texture"); return 0; }
        o->format = d->format; o->width = d->width; o->height = d->height; o->depth = d->depth; o->levels = d->levels; o->isTarget = d->target != 0;
        o->sampler = find(g, d->sampler, K_SAMPLER);
        if (o->isTarget) {
            GWork *w = [GWork new];
            w->kind = W_CLEAR; w->texture = o;
            [g->pending addObject:w];
        }
        return grafica_add(g, o, K_TEXTURE);
    }
}

// `bytes` are exactly the rows of the level, slice after slice.
int32_t grafica_texture_write(uint64_t host, uint32_t ident, uint32_t level, const uint8_t *bytes, size_t n) {
    @autoreleasepool {
        GGpu *g = G(host);
        GTexture *t = find(g, ident, K_TEXTURE);
        if (!t) return failed(g, @"the texture is not alive");
        if (t->layer || t->format == F_DEPTH32F || level >= t->levels) return failed(g, @"the texture has no such pixels");
        uint32_t w = side_at(t->width, level), h = side_at(t->height, level), z = side_at(t->depth, level);
        uint64_t row = row_bytes(t->format, w), slice = row * row_count(t->format, h);
        if (n != slice * z) return failed(g, @"the pixels do not match the size of the texture");
        NSIndexSet *older = [g->pending indexesOfObjectsPassingTest:^BOOL(GWork *p, NSUInteger i, BOOL *stop) {
            (void)i; (void)stop;
            return p->kind == W_TEXTURE && p->texture == t && p->level == level;
        }];
        if (older.count) [g->pending removeObjectsAtIndexes:older];
        if (!t->isTarget && !in_use(g, t->used)) {
            [t->tex replaceRegion:MTLRegionMake3D(0, 0, 0, w, h, z) mipmapLevel:level slice:0 withBytes:bytes bytesPerRow:row bytesPerImage:t->depth > 1 ? slice : 0];
            return 0;
        }
        GWork *p = [GWork new];
        p->kind = W_TEXTURE; p->texture = t; p->level = level; p->length = row;
        p->bytes = [g->device newBufferWithBytes:bytes length:n options:MTLResourceStorageModeShared];
        if (!p->bytes) return failed(g, @"not enough memory for an upload");
        [g->pending addObject:p];
        return 0;
    }
}

int32_t grafica_mipmaps(uint64_t host, uint32_t ident) {
    @autoreleasepool {
        GGpu *g = G(host);
        GTexture *t = find(g, ident, K_TEXTURE);
        if (!t || t->layer || t->format >= F_DEPTH32F) return failed(g, @"the texture cannot have mipmaps");
        if (t->levels == 1) return 0;
        GWork *p = [GWork new];
        p->kind = W_MIPS; p->texture = t;
        [g->pending addObject:p];
        return 0;
    }
}

uint32_t grafica_layer(uint64_t host, uint64_t layer, uint32_t w, uint32_t h) {
    @autoreleasepool {
        GGpu *g = G(host);
        CAMetalLayer *l = (__bridge CAMetalLayer *)(void *)layer;
        if (!layer || ![l isKindOfClass:CAMetalLayer.class] || !w || !h || MAX(w, h) > MAX_SIDE) { failed(g, @"not a layer, or a bad size"); return 0; }
        l.device = g->device;
        l.pixelFormat = MTLPixelFormatBGRA8Unorm;
        l.framebufferOnly = YES;
        l.opaque = YES;
        l.maximumDrawableCount = 2;
        l.allowsNextDrawableTimeout = YES;
        l.drawableSize = CGSizeMake(w, h);
        GTexture *o = [GTexture new];
        o->layer = l; o->format = F_BGRA8; o->width = w; o->height = h; o->depth = 1; o->levels = 1; o->isTarget = YES;
        return grafica_add(g, o, K_TEXTURE);
    }
}

int32_t grafica_layer_resize(uint64_t host, uint32_t ident, uint32_t w, uint32_t h) {
    @autoreleasepool {
        GGpu *g = G(host);
        GTexture *t = find(g, ident, K_TEXTURE);
        if (!t || !t->layer || !w || !h || MAX(w, h) > MAX_SIDE) return failed(g, @"not a layer, or a bad size");
        t->layer.drawableSize = CGSizeMake(w, h);
        t->width = w; t->height = h;
        return 0;
    }
}

uint32_t grafica_sampler(uint64_t host, uint32_t linear, uint32_t mip_linear, uint32_t repeat) {
    @autoreleasepool {
        GGpu *g = G(host);
        MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
        d.minFilter = d.magFilter = linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        d.mipFilter = mip_linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
        d.sAddressMode = d.tAddressMode = d.rAddressMode = repeat ? MTLSamplerAddressModeRepeat : MTLSamplerAddressModeClampToEdge;
        GSampler *s = [GSampler new];
        s->state = [g->device newSamplerStateWithDescriptor:d];
        return grafica_add(g, s, K_SAMPLER);
    }
}

// ---- buffers -----------------------------------------------------------------------------------

static int32_t largest(const uint8_t *bytes, uint64_t count) {
    uint16_t most = 0;
    for (uint64_t i = 0; i < count; i++) {
        uint16_t v;
        memcpy(&v, bytes + i * 2, 2);
        if (v > most) most = v;
    }
    return most;
}

uint32_t grafica_buffer(uint64_t host, const uint8_t *bytes, size_t n, uint32_t is_index) {
    @autoreleasepool {
        GGpu *g = G(host);
        if (!n || n > 1u << 30) { failed(g, @"bad buffer size"); return 0; }
        GBuffer *b = [GBuffer new];
        b->buf = [g->device newBufferWithBytes:bytes length:n options:MTLResourceStorageModeShared];
        if (!b->buf) { failed(g, @"not enough memory for a buffer"); return 0; }
        atomic_fetch_add(&B_bytes, b->buf.allocatedSize);
        b->length = n;
        b->maxIndex = is_index ? largest(bytes, n / 2) : -1;
        return grafica_add(g, b, K_BUFFER);
    }
}

int32_t grafica_buffer_write(uint64_t host, uint32_t ident, uint64_t offset, const uint8_t *bytes, size_t n) {
    @autoreleasepool {
        GGpu *g = G(host);
        GBuffer *b = find(g, ident, K_BUFFER);
        if (!b || b->maxIndex >= 0) return failed(g, @"not a live vertex buffer");
        if (offset > b->length || n > b->length - offset) return failed(g, @"the bytes do not fit in the buffer");
        if (offset % 4 || n % 4) return failed(g, @"buffers are written in multiples of 4 bytes");
        if (!n) return 0;
        BOOL queued = NO;
        for (GWork *p in g->pending) queued |= p->kind == W_BUFFER && p->buffer == b;
        if (!queued && !in_use(g, b->used)) {
            memcpy((uint8_t *)b->buf.contents + offset, bytes, n);
            return 0;
        }
        GWork *p = [GWork new];
        p->kind = W_BUFFER; p->buffer = b; p->offset = offset; p->length = n;
        p->bytes = [g->device newBufferWithBytes:bytes length:n options:MTLResourceStorageModeShared];
        if (!p->bytes) return failed(g, @"not enough memory for an upload");
        [g->pending addObject:p];
        return 0;
    }
}

// ---- pipelines ---------------------------------------------------------------------------------

static const uint8_t ATTRIBUTE_BYTES[] = {4, 8, 12, 16, 16};

// Reads what the shader binds. Anything outside the conventions is an error.
static NSString *reflect(GPipeline *p, int stage, NSArray<id<MTLBinding>> *bindings) {
    for (id<MTLBinding> b in bindings) {
        if (!b.used) continue;
        NSUInteger i = b.index;
        if (b.type == MTLBindingTypeBuffer) {
            // Vertex data arrives as [[stage_in]], which the vertex layout already covers.
            if (stage == 0 && i >= STREAM_INSTANCE && i <= STREAM_VERTEX && p->stride[STREAM_VERTEX - i]) continue;
            if (i != 0) return [NSString stringWithFormat:@"the shader reads buffer %lu, which nothing fills", (unsigned long)i];
            p->uniforms[stage] = (uint32_t)MAX(((id<MTLBufferBinding>)b).bufferDataSize, 1);
        } else if (b.type == MTLBindingTypeTexture) {
            MTLTextureType type = ((id<MTLTextureBinding>)b).textureType;
            if (i >= MAX_SLOTS || (type != MTLTextureType2D && type != MTLTextureTypeCube && type != MTLTextureType3D))
                return [NSString stringWithFormat:@"texture %lu is not a 2D, 3D or cube texture under %d", (unsigned long)i, MAX_SLOTS];
            p->textures[stage] |= 1u << i;
            if (type == MTLTextureTypeCube) p->cubes[stage] |= 1u << i;
            if (type == MTLTextureType3D) p->volumes[stage] |= 1u << i;
        } else if (b.type == MTLBindingTypeSampler) {
            if (i >= MAX_SLOTS) return [NSString stringWithFormat:@"sampler %lu is past %d", (unsigned long)i, MAX_SLOTS];
            p->samplers[stage] |= 1u << i;
        } else {
            return @"the shader binds something other than buffers, textures and samplers";
        }
    }
    return nil;
}

static NSString *build(GGpu *g, GPipeline *p, GLibrary *l, MTLRenderPipelineDescriptor *d, NSString *vs, NSString *fs) {
    if (!l->lib) return l->error;
    @try {
        d.vertexFunction = [l->lib newFunctionWithName:vs];
        d.fragmentFunction = [l->lib newFunctionWithName:fs];
        if (!d.vertexFunction || d.vertexFunction.functionType != MTLFunctionTypeVertex) return [NSString stringWithFormat:@"no vertex function `%@`", vs];
        if (!d.fragmentFunction || d.fragmentFunction.functionType != MTLFunctionTypeFragment) return [NSString stringWithFormat:@"no fragment function `%@`", fs];
        NSError *e = nil;
        MTLRenderPipelineReflection *r = nil;
        id<MTLRenderPipelineState> made = [g->device newRenderPipelineStateWithDescriptor:d
            options:MTLPipelineOptionBindingInfo | MTLPipelineOptionBufferTypeInfo reflection:&r error:&e];
        if (!made) return e.localizedDescription ?: @"Metal refused the pipeline";
        NSString *bad = reflect(p, 0, r.vertexBindings) ?: reflect(p, 1, r.fragmentBindings);
        if (!bad) p->pipe = made;
        return bad;
    } @catch (NSException *x) {
        return x.reason ?: @"Metal refused the pipeline";
    }
}

static GLibrary *library(GGpu *g, NSString *source) {
    GLibrary *l = g->libraries[source];
    if (l) return l;
    l = [GLibrary new];
    id<MTLDevice> device = g->device;
    // The library holds its operation, so the operation must not hold it back. `libraries` keeps it
    // alive until every operation has finished.
    __weak GLibrary *unheld = l;
    l->work = [NSBlockOperation blockOperationWithBlock:^{ @autoreleasepool {
        GLibrary *l = unheld;
        if (!l) return;
        MTLCompileOptions *o = [MTLCompileOptions new];
        o.languageVersion = MTLLanguageVersion3_0;
        // Shaders divide by zero and test for it, so infinities and NaN must survive.
        if (@available(macOS 15.0, *)) o.mathMode = MTLMathModeRelaxed;
        NSError *e = nil;
        l->lib = [device newLibraryWithSource:source options:o error:&e];
        if (!l->lib) l->error = e.localizedDescription ?: @"Metal refused the shader";
    } }];
    g->libraries[source] = l;
    [g->compiler addOperation:l->work];
    return l;
}

uint32_t grafica_pipeline(uint64_t host, const uint8_t *msl, size_t msl_n, const uint8_t *vs, size_t vs_n, const uint8_t *fs, size_t fs_n,
                          const GraficaPipeline *c, const GraficaAttribute *attributes, size_t count) {
    @autoreleasepool {
        static const MTLBlendFactor FACTORS[] = {
            MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorSourceColor, MTLBlendFactorOneMinusSourceColor, MTLBlendFactorSourceAlpha,
            MTLBlendFactorOneMinusSourceAlpha, MTLBlendFactorDestinationColor, MTLBlendFactorOneMinusDestinationColor,
            MTLBlendFactorDestinationAlpha, MTLBlendFactorOneMinusDestinationAlpha};
        static const MTLBlendOperation OPS[] = {MTLBlendOperationAdd, MTLBlendOperationSubtract, MTLBlendOperationReverseSubtract, MTLBlendOperationMin, MTLBlendOperationMax};
        static const MTLCompareFunction COMPARES[] = {MTLCompareFunctionAlways, MTLCompareFunctionLessEqual, MTLCompareFunctionLess, MTLCompareFunctionNever};
        static const MTLVertexFormat FORMATS[] = {MTLVertexFormatFloat, MTLVertexFormatFloat2, MTLVertexFormatFloat3, MTLVertexFormatFloat4, MTLVertexFormatUInt4};
        GGpu *g = G(host);
        GPipeline *p = [GPipeline new];
        NSString *bad = nil;
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        if (c->format >= F_DEPTH32F) bad = @"not a format to draw to";
        else {
            MTLRenderPipelineColorAttachmentDescriptor *a = d.colorAttachments[0];
            p->format = c->format;
            a.pixelFormat = PIXELS[c->format];
            const uint32_t *b = c->blend;
            a.blendingEnabled = !(b[0] == 1 && b[1] == 0 && b[2] == 0 && b[3] == 1 && b[4] == 0 && b[5] == 0);
            a.sourceRGBBlendFactor = FACTORS[b[0]]; a.destinationRGBBlendFactor = FACTORS[b[1]]; a.rgbBlendOperation = OPS[b[2]];
            a.sourceAlphaBlendFactor = FACTORS[b[3]]; a.destinationAlphaBlendFactor = FACTORS[b[4]]; a.alphaBlendOperation = OPS[b[5]];
            a.writeMask = ((c->write_mask & 1) ? MTLColorWriteMaskRed : 0) | ((c->write_mask & 2) ? MTLColorWriteMaskGreen : 0) |
                          ((c->write_mask & 4) ? MTLColorWriteMaskBlue : 0) | ((c->write_mask & 8) ? MTLColorWriteMaskAlpha : 0);
        }
        if (c->has_depth) {
            d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
            MTLDepthStencilDescriptor *s = [MTLDepthStencilDescriptor new];
            s.depthCompareFunction = COMPARES[c->compare];
            s.depthWriteEnabled = c->depth_write != 0;
            p->depth = [g->device newDepthStencilStateWithDescriptor:s];
            p->bias = c->bias; p->slope = c->bias_slope;
        }
        p->cull = c->cull_back != 0;
        if (count) {
            uint32_t strides[2] = {c->stride, c->instance_stride};
            MTLVertexDescriptor *v = [MTLVertexDescriptor new];
            for (size_t i = 0; i < count && !bad; i++) {
                GraficaAttribute a = attributes[i];
                uint32_t stride = strides[a.stream], size = ATTRIBUTE_BYTES[a.format];
                if (a.location > 30 || a.offset % 4 || stride % 4 || stride > 4096 || a.offset > stride || size > stride - a.offset) {
                    bad = [NSString stringWithFormat:@"attribute %u does not fit in its stride", a.location];
                    break;
                }
                v.attributes[a.location].format = FORMATS[a.format];
                v.attributes[a.location].offset = a.offset;
                v.attributes[a.location].bufferIndex = STREAM_VERTEX - a.stream;
                p->stride[a.stream] = stride;
                p->extent[a.stream] = MAX(p->extent[a.stream], a.offset + size);
            }
            for (uint32_t s = 0; s < 2; s++) if (p->stride[s]) {
                v.layouts[STREAM_VERTEX - s].stride = p->stride[s];
                v.layouts[STREAM_VERTEX - s].stepFunction = s ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
            }
            d.vertexDescriptor = v;
        }
        uint32_t ident = grafica_add(g, p, K_PIPELINE);
        if (!ident) return 0;
        if (bad) {
            p->error = bad;
            atomic_store(&p->state, P_FAILED);
            return ident;
        }
        GLibrary *l = library(g, text(msl, msl_n));
        NSString *vertex = text(vs, vs_n), *fragment = text(fs, fs_n);
        NSOperation *work = [NSBlockOperation blockOperationWithBlock:^{ @autoreleasepool {
            NSString *why = build(g, p, l, d, vertex, fragment);
            p->error = why;
            atomic_store(&p->state, why ? P_FAILED : P_READY);
        } }];
        [work addDependency:l->work];
        [g->compiler addOperation:work];
        return ident;
    }
}

// 0 compiling, 1 ready, 2 failed with the log as the message, -1 not a pipeline.
int32_t grafica_pipeline_state(uint64_t host, uint32_t ident) {
    GGpu *g = G(host);
    GPipeline *p = find(g, ident, K_PIPELINE);
    if (!p) return failed(g, @"the pipeline is not alive");
    int s = atomic_load(&p->state);
    if (s == P_FAILED) g->message = p->error;
    return s;
}

// Also forgets the sources and libraries, which only save work while a scene loads.
void grafica_pipelines_wait(uint64_t host) {
    @autoreleasepool {
        [G(host)->compiler waitUntilAllOperationsAreFinished];
        [G(host)->libraries removeAllObjects];
    }
}

// ---- frames ------------------------------------------------------------------------------------

// Commands are 32-bit words: the operation and then its arguments. Mirrors frame.blood.
enum { C_BEGIN = 1, C_END, C_VIEWPORT, C_SCISSOR, C_PIPELINE, C_TEXTURE, C_SAMPLER, C_UNIFORMS, C_BYTES, C_BUFFER,
       C_INDICES, C_INDEX_BUFFER, C_DRAW, C_DRAW_INDEXED, C_COPY, C_MIPS, C_COUNT };
static const uint8_t ARGUMENTS[C_COUNT] = {0, 10, 0, 4, 4, 1, 3, 3, 3, 3, 3, 2, 1, 4, 4, 2, 1};
enum { MAX_WORDS = 11 };

typedef struct { __unsafe_unretained GBuffer *buffer; uint64_t offset, length; BOOL isSet; } Span;

// What the commands so far have bound in the current pass.
typedef struct {
    __unsafe_unretained GTexture *color, *depth;
    __unsafe_unretained GPipeline *pipe;
    __unsafe_unretained GTexture *textures[2][MAX_SLOTS];
    __unsafe_unretained GSampler *samplers[2][MAX_SLOTS];
    Span uniforms[2], streams[2], indices;
    BOOL isClipped;   // the scissor is empty
} Bound;

static float number(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }

static uint64_t index_bytes(const Bound *b) { return b->indices.buffer ? b->indices.buffer->length : b->indices.length; }

static const uint8_t *index_data(const Bound *b, const uint8_t *data) {
    return b->indices.buffer ? (const uint8_t *)b->indices.buffer->buf.contents : data + b->indices.offset;
}

// Follows a command that only binds things. The answer is why it is wrong, or NULL.
static const char *follow(GGpu *g, Bound *b, const uint32_t *w, uint64_t data_n) {
    uint32_t first = w[1] == 1 ? 1 : 0, last = w[1] == 0 ? 0 : 1;   // stages
    switch (w[0]) {
    case C_PIPELINE:
        if (!(b->pipe = find(g, w[1], K_PIPELINE))) return "the pipeline is not alive";
        return NULL;
    case C_TEXTURE: {
        GTexture *t = find(g, w[3], K_TEXTURE);
        if (!t) return "the texture is not alive";
        if (t->layer) return "a layer cannot be read";
        if (w[1] > 2 || w[2] >= MAX_SLOTS) return "no such texture slot";
        for (uint32_t s = first; s <= last; s++) { b->textures[s][w[2]] = t; b->samplers[s][w[2]] = t->sampler; }
        return NULL;
    }
    case C_SAMPLER: {
        GSampler *t = find(g, w[3], K_SAMPLER);
        if (!t) return "the sampler is not alive";
        if (w[1] > 2 || w[2] >= MAX_SLOTS) return "no such sampler slot";
        for (uint32_t s = first; s <= last; s++) b->samplers[s][w[2]] = t;
        return NULL;
    }
    case C_UNIFORMS:
    case C_BYTES: {
        if (w[1] > 2 || (w[0] == C_BYTES && w[1] > 1)) return "no such stage";
        if (w[2] % 32 || w[2] > data_n || w[3] > data_n - w[2]) return "the bytes are outside of the frame's data";
        Span s = {nil, w[2], w[3], YES};
        if (w[0] == C_BYTES) b->streams[w[1]] = s;
        else for (uint32_t i = first; i <= last; i++) b->uniforms[i] = s;
        return NULL;
    }
    case C_BUFFER: {
        GBuffer *o = find(g, w[2], K_BUFFER);
        if (w[1] > 1) return "no such stream";
        if (!o || o->maxIndex >= 0) return "not a live vertex buffer";
        if (w[3] % 4 || w[3] > o->length) return "the offset is outside of the buffer";
        b->streams[w[1]] = (Span){o, w[3], o->length - w[3], YES};
        return NULL;
    }
    case C_INDICES:
        if (w[1] % 32 || w[1] > data_n || (uint64_t)w[2] * 2 > data_n - w[1]) return "the indices are outside of the frame's data";
        b->indices = (Span){nil, w[1], (uint64_t)w[2] * 2, YES};
        return NULL;
    case C_INDEX_BUFFER: {
        GBuffer *o = find(g, w[1], K_BUFFER);
        if (!o || o->maxIndex < 0) return "not a live index buffer";
        b->indices = (Span){o, 0, o->length, YES};
        return NULL;
    }
    }
    return "unknown command";
}

// Whether `count` elements from `first` on end inside the stream.
static BOOL covers(const GPipeline *p, const Bound *b, int stream, uint64_t first, uint64_t count) {
    if (!p->stride[stream]) return YES;
    const Span *s = &b->streams[stream];
    return s->isSet && (first + count - 1) * p->stride[stream] + p->extent[stream] <= s->length;
}

static const char *check_draw(GGpu *g, const Bound *b, const uint32_t *w, const uint8_t *data, GraficaResult *r) {
    GPipeline *p = b->pipe;
    if (!p) return "no pipeline is set";
    // It can become ready at any moment: the frame sticks to what it saw first.
    if (p->seen != g->serial) { p->seen = g->serial; p->armed = atomic_load(&p->state) == P_READY; }
    if (!p->armed) { r->skipped++; return NULL; }
    if (p->format != b->color->format) return "the pipeline draws to another format";
    if ((p->depth != nil) != (b->depth != nil)) return "the pipeline and the pass do not agree about depth";
    for (int s = 0; s < 2; s++) {
        if (p->uniforms[s] && (!b->uniforms[s].isSet || b->uniforms[s].length < p->uniforms[s])) return "the uniforms are shorter than the shader's block";
        for (uint32_t m = p->textures[s]; m; m &= m - 1) {
            int i = __builtin_ctz(m);
            GTexture *t = b->textures[s][i];
            if (!t) continue;
            if (t == b->color || t == b->depth) return "a target is read by its own pass";
            if (p->cubes[s] >> i & 1) continue;
            BOOL volume = p->volumes[s] >> i & 1;
            if (volume && t->depth == 1) return "a 2D texture is in a 3D slot";
            if (!volume && t->depth > 1) return "a 3D texture is in a 2D slot";
        }
    }
    uint64_t instances = w[4];
    if (!w[2] || !instances) return NULL;
    if (w[0] == C_DRAW) {
        if (!covers(p, b, 0, w[1], w[2])) return "the vertices end before the draw";
        if (!covers(p, b, 1, w[3], instances)) return "the instances end before the draw";
    } else {
        if (!b->indices.isSet || ((uint64_t)w[1] + w[2]) * 2 > index_bytes(b)) return "the indices end before the draw";
        if (!covers(p, b, 1, 0, instances)) return "the instances end before the draw";
        // The largest index of the whole buffer usually answers; otherwise look at the ones drawn.
        if (p->stride[0] && !(b->indices.buffer && covers(p, b, 0, w[3], (uint64_t)b->indices.buffer->maxIndex + 1)) &&
            !covers(p, b, 0, w[3], (uint64_t)largest(index_data(b, data) + (uint64_t)w[1] * 2, w[2]) + 1))
            return "an index is past the last vertex";
    }
    r->draws++;
    return NULL;
}

static const char *check_begin(GGpu *g, Bound *b, const uint32_t *w) {
    GTexture *c = find(g, w[1], K_TEXTURE), *d = w[7] ? find(g, w[7], K_TEXTURE) : nil;
    if (!c) return "the target is not alive";
    if (!c->isTarget || c->format == F_DEPTH32F) return "the texture is not a colour target";
    if (w[2] > 2 || w[8] > 2) return "no such load action";
    if (w[7]) {
        if (!d) return "the depth target is not alive";
        if (d->format != F_DEPTH32F) return "the depth target has no depth";
        if (d->width != c->width || d->height != c->height) return "the depth target has another size";
    }
    *b = (Bound){.color = c, .depth = d};
    return NULL;
}

static const char *check_copy(GGpu *g, const uint32_t *w) {
    GTexture *a = find(g, w[1], K_TEXTURE), *b = find(g, w[2], K_TEXTURE);
    if (!a || !b) return "a texture of the copy is not alive";
    if (a == b || a->layer || b->layer || a->format != b->format || a->format >= F_BC1 || a->depth > 1 || b->depth > 1) return "these textures cannot be copied";
    return NULL;
}

// Looks at the whole frame without touching Metal.
static const char *check(GGpu *g, const uint8_t *cmds, size_t n, const uint8_t *data, size_t data_n, GraficaResult *r) {
    Bound b = {0};
    if (n % 4) return "the commands are cut";
    if (data_n > 1u << 28) return "the frame has too much data";
    for (size_t at = 0; at < n; r->index++) {
        uint32_t w[MAX_WORDS] = {0};
        memcpy(w, cmds + at, 4);
        if (!w[0] || w[0] >= C_COUNT) return "unknown command";
        size_t bytes = 4 + 4 * (size_t)ARGUMENTS[w[0]];
        if (bytes > n - at) return "the commands are cut";
        memcpy(w, cmds + at, bytes);
        at += bytes;
        BOOL outside = w[0] == C_BEGIN || w[0] == C_COPY || w[0] == C_MIPS;
        if (outside && b.color) return "the pass before has not ended";
        if (!outside && !b.color) return "there is no pass";
        const char *bad = NULL;
        switch (w[0]) {
        case C_BEGIN: bad = check_begin(g, &b, w); break;
        case C_END: b.color = nil; break;
        case C_VIEWPORT: if (MAX(w[1], w[2]) > MAX_SIDE || MAX(w[3], w[4]) > MAX_SIDE) bad = "the viewport is too large"; break;
        case C_SCISSOR:
            if ((uint64_t)w[1] + w[3] > b.color->width || (uint64_t)w[2] + w[4] > b.color->height) bad = "the scissor is outside of the target";
            break;
        case C_DRAW: case C_DRAW_INDEXED: bad = check_draw(g, &b, w, data, r); break;
        case C_COPY: bad = check_copy(g, w); break;
        case C_MIPS: {
            GTexture *t = find(g, w[1], K_TEXTURE);
            if (!t || t->layer || t->format >= F_DEPTH32F) bad = "the texture cannot have mipmaps";
            break;
        }
        default: bad = follow(g, &b, w, data_n);
        }
        if (bad) return bad;
    }
    return b.color ? "the last pass has not ended" : NULL;
}

static id<MTLBuffer> frame_buffer(GGpu *g, size_t n) {
    [g->lock lock];
    id<MTLBuffer> found = nil;
    if (g->spare.count) { found = g->spare.lastObject; [g->spare removeLastObject]; }
    [g->lock unlock];
    if (found.length >= n) return found;
    size_t size = 65536;
    while (size < n) size *= 2;
    return [g->device newBufferWithLength:size options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
}

static void do_pending(GGpu *g, id<MTLCommandBuffer> cb) {
    id<MTLBlitCommandEncoder> blit = nil;
    for (GWork *p in g->pending) {
        GTexture *t = p->texture;
        if (t) t->used = g->serial; else p->buffer->used = g->serial;
        if (p->kind == W_CLEAR) {
            [blit endEncoding];
            blit = nil;
            for (uint32_t i = 0; i < t->levels; i++) {
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                MTLRenderPassAttachmentDescriptor *a = t->format == F_DEPTH32F ? (id)rp.depthAttachment : (id)rp.colorAttachments[0];
                a.texture = t->tex;
                a.level = i;
                a.loadAction = MTLLoadActionClear;
                a.storeAction = MTLStoreActionStore;
                if (t->format == F_DEPTH32F) rp.depthAttachment.clearDepth = 0;
                else rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
                [[cb renderCommandEncoderWithDescriptor:rp] endEncoding];
            }
            continue;
        }
        if (!blit) blit = [cb blitCommandEncoder];
        if (p->kind == W_MIPS) [blit generateMipmapsForTexture:t->tex];
        else if (p->kind == W_BUFFER) [blit copyFromBuffer:p->bytes sourceOffset:0 toBuffer:p->buffer->buf destinationOffset:p->offset size:p->length];
        else {
            MTLSize size = MTLSizeMake(side_at(t->width, p->level), side_at(t->height, p->level), side_at(t->depth, p->level));
            [blit copyFromBuffer:p->bytes sourceOffset:0 sourceBytesPerRow:p->length sourceBytesPerImage:p->bytes.length / size.depth sourceSize:size
                       toTexture:t->tex destinationSlice:0 destinationLevel:p->level destinationOrigin:MTLOriginMake(0, 0, 0)];
        }
    }
    [blit endEncoding];
    [g->pending removeAllObjects];
}

// What the encoder has, so that nothing is set twice.
typedef struct {
    __unsafe_unretained GPipeline *pipe;
    __unsafe_unretained id textures[2][MAX_SLOTS], samplers[2][MAX_SLOTS], buffers[2][3];
    uint64_t offsets[2][3];
} Encoded;

static void set_buffer(id<MTLRenderCommandEncoder> e, Encoded *was, int stage, int slot, NSUInteger index, id<MTLBuffer> b, uint64_t offset) {
    if (was->buffers[stage][slot] == b) {
        if (was->offsets[stage][slot] == offset) return;
        if (stage) [e setFragmentBufferOffset:offset atIndex:index]; else [e setVertexBufferOffset:offset atIndex:index];
    } else if (stage) [e setFragmentBuffer:b offset:offset atIndex:index];
    else [e setVertexBuffer:b offset:offset atIndex:index];
    was->buffers[stage][slot] = b;
    was->offsets[stage][slot] = offset;
}

static void encode_draw(GGpu *g, id<MTLRenderCommandEncoder> e, const Bound *b, Encoded *was, const uint32_t *w, id<MTLBuffer> data) {
    GPipeline *p = b->pipe;
    if (!p->armed || !w[2] || !w[4] || b->isClipped) return;
    if (was->pipe != p) {
        [e setRenderPipelineState:p->pipe];
        [e setCullMode:p->cull ? MTLCullModeBack : MTLCullModeNone];
        if (p->depth) {
            [e setDepthStencilState:p->depth];
            [e setDepthBias:p->bias slopeScale:p->slope clamp:0];
        }
        was->pipe = p;
    }
    for (int s = 0; s < 2; s++) {
        if (p->uniforms[s]) set_buffer(e, was, s, 0, 0, data, b->uniforms[s].offset);
        for (uint32_t m = p->textures[s]; m; m &= m - 1) {
            int i = __builtin_ctz(m);
            BOOL cube = p->cubes[s] >> i & 1;
            GTexture *t = cube ? nil : b->textures[s][i];
            if (t) t->used = g->serial;
            id<MTLTexture> tex = t ? t->tex : cube ? g->whiteCube : p->volumes[s] >> i & 1 ? g->sameColor : g->white;
            if (was->textures[s][i] == tex) continue;
            was->textures[s][i] = tex;
            if (s) [e setFragmentTexture:tex atIndex:i]; else [e setVertexTexture:tex atIndex:i];
        }
        for (uint32_t m = p->samplers[s]; m; m &= m - 1) {
            int i = __builtin_ctz(m);
            id<MTLSamplerState> state = b->samplers[s][i] ? b->samplers[s][i]->state : g->plain;
            if (was->samplers[s][i] == state) continue;
            was->samplers[s][i] = state;
            if (s) [e setFragmentSamplerState:state atIndex:i]; else [e setVertexSamplerState:state atIndex:i];
        }
        if (p->stride[s]) {
            const Span *v = &b->streams[s];
            if (v->buffer) v->buffer->used = g->serial;
            set_buffer(e, was, 0, 1 + s, STREAM_VERTEX - s, v->buffer ? v->buffer->buf : data, v->offset);
        }
    }
    if (w[0] == C_DRAW) {
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:w[1] vertexCount:w[2] instanceCount:w[4] baseInstance:w[3]];
        return;
    }
    GBuffer *i = b->indices.buffer;
    if (i) i->used = g->serial;
    [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:w[2] indexType:MTLIndexTypeUInt16 indexBuffer:i ? i->buf : data
           indexBufferOffset:b->indices.offset + (uint64_t)w[1] * 2 instanceCount:w[4] baseVertex:w[3] baseInstance:0];
}

static id<MTLRenderCommandEncoder> encode_begin(GGpu *g, id<MTLCommandBuffer> cb, const Bound *b, const uint32_t *w, NSMutableArray<GTexture *> *layers) {
    static const MTLLoadAction LOADS[] = {MTLLoadActionLoad, MTLLoadActionClear, MTLLoadActionDontCare};
    GTexture *c = b->color, *d = b->depth;
    id<MTLTexture> target = c->tex;
    if (c->layer) {
        if (!c->drawable) {
            c->drawable = [c->layer nextDrawable];
            // The layer can still have a drawable of the size before.
            if (c->drawable.texture.width != c->width || c->drawable.texture.height != c->height) c->drawable = nil;
            if (!c->drawable) return nil;
            [layers addObject:c];
        }
        target = c->drawable.texture;
    }
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = target;
    rp.colorAttachments[0].loadAction = LOADS[w[2]];
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(number(w[3]), number(w[4]), number(w[5]), number(w[6]));
    if (d) {
        rp.depthAttachment.texture = d->tex;
        rp.depthAttachment.loadAction = LOADS[w[8]];
        rp.depthAttachment.storeAction = w[10] ? MTLStoreActionStore : MTLStoreActionDontCare;
        rp.depthAttachment.clearDepth = number(w[9]);
        d->used = g->serial;
    }
    c->used = g->serial;
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
    [e setFrontFacingWinding:MTLWindingCounterClockwise];
    return e;
}

static void encode(GGpu *g, id<MTLCommandBuffer> cb, const uint8_t *cmds, size_t n, id<MTLBuffer> data, size_t data_n, NSMutableArray<GTexture *> *layers, GraficaResult *r) {
    Bound b = {0};
    Encoded was = {0};
    id<MTLRenderCommandEncoder> e = nil;
    id<MTLBlitCommandEncoder> blit = nil;
    for (size_t at = 0; at < n;) {
        uint32_t w[MAX_WORDS];
        memcpy(w, cmds + at, 4);
        size_t bytes = 4 + 4 * (size_t)ARGUMENTS[w[0]];
        memcpy(w, cmds + at, bytes);
        at += bytes;
        switch (w[0]) {
        case C_BEGIN:
            [blit endEncoding];
            blit = nil;
            check_begin(g, &b, w);
            was = (Encoded){0};
            e = encode_begin(g, cb, &b, w, layers);
            if (!e) r->presented = 0;
            break;
        case C_END: [e endEncoding]; e = nil; break;
        case C_VIEWPORT: [e setViewport:(MTLViewport){w[1], w[2], w[3], w[4], 0, 1}]; break;
        case C_SCISSOR:
            b.isClipped = !w[3] || !w[4];
            if (!b.isClipped) [e setScissorRect:(MTLScissorRect){w[1], w[2], w[3], w[4]}];
            break;
        // Without a drawable `e` is nil, and the pass goes nowhere.
        case C_DRAW: case C_DRAW_INDEXED: if (e) encode_draw(g, e, &b, &was, w, data); break;
        case C_COPY: {
            GTexture *from = find(g, w[1], K_TEXTURE), *to = find(g, w[2], K_TEXTURE);
            if (!blit) blit = [cb blitCommandEncoder];
            [blit copyFromTexture:from->tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(MIN(from->width, to->width), MIN(from->height, to->height), 1)
                        toTexture:to->tex destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            from->used = to->used = g->serial;
            break;
        }
        case C_MIPS: {
            GTexture *t = find(g, w[1], K_TEXTURE);
            if (t->levels == 1) break;
            if (!blit) blit = [cb blitCommandEncoder];
            [blit generateMipmapsForTexture:t->tex];
            t->used = g->serial;
            break;
        }
        default: follow(g, &b, w, data_n);
        }
    }
    [blit endEncoding];
}

// Ends a command buffer: when the GPU is done, `data` can be used again and `old` can go.
static void commit(GGpu *g, id<MTLCommandBuffer> cb, id<MTLBuffer> data, NSArray *old) {
    uint64_t serial = g->serial;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
        (void)old;
        [g->lock lock];
        g->gpuLast = done.GPUEndTime - done.GPUStartTime;
        g->gpuTotal += g->gpuLast;
        g->frames++;
        if (done.error) { g->faults++; g->fault = done.error.localizedDescription; }
        if (data && g->spare.count < MAX_FRAMES) [g->spare addObject:data];
        [g->lock unlock];
        atomic_store(&g->completed, serial);
        dispatch_semaphore_signal(g->slotsFree);
    }];
    [cb commit];
}

static id<MTLCommandBuffer> start(GGpu *g) {
    dispatch_semaphore_wait(g->slotsFree, DISPATCH_TIME_FOREVER);
    return [g->queue commandBuffer];
}

int32_t grafica_submit(uint64_t host, const uint8_t *cmds, size_t n, const uint8_t *data, size_t data_n, GraficaResult *r) {
    @autoreleasepool {
        GGpu *g = G(host);
        *r = (GraficaResult){.presented = 1};
        g->serial++;
        const char *bad = check(g, cmds, n, data, data_n, r);
        if (bad) return failed(g, @(bad));
        NSMutableArray *old = [NSMutableArray new];
        id<MTLCommandBuffer> cb = start(g);
        id<MTLBuffer> bytes = nil;
        if (data_n) {
            bytes = frame_buffer(g, data_n);
            if (!bytes) { dispatch_semaphore_signal(g->slotsFree); return failed(g, @"not enough memory for the frame"); }
            memcpy(bytes.contents, data, data_n);
        }
        do_pending(g, cb);
        grafica_videos_show(g, old);
        NSMutableArray<GTexture *> *layers = [NSMutableArray new];
        encode(g, cb, cmds, n, bytes, data_n, layers, r);
        for (GTexture *t in layers) {
            [cb presentDrawable:t->drawable];
            t->drawable = nil;
        }
        commit(g, cb, bytes, old);
        return 0;
    }
}

// The Metal texture, borrowed, once the GPU has finished everything asked so far. 0 for a layer.
uint64_t grafica_native(uint64_t host, uint32_t ident) {
    @autoreleasepool {
        GGpu *g = G(host);
        GTexture *t = find(g, ident, K_TEXTURE);
        if (!t || t->layer) return 0;
        // Uploads and the zeros of new targets wait for the next frame, which may never come.
        if (g->pending.count) {
            g->serial++;
            id<MTLCommandBuffer> cb = start(g);
            do_pending(g, cb);
            commit(g, cb, nil, nil);
        }
        idle(g);
        return (uint64_t)(__bridge void *)t->tex;
    }
}

// Rows of level 0 without padding, after everything submitted so far.
int32_t grafica_read(uint64_t host, uint32_t ident, uint8_t *out, size_t n) {
    @autoreleasepool {
        GGpu *g = G(host);
        GTexture *t = find(g, ident, K_TEXTURE);
        if (!t || t->layer || t->format >= F_DEPTH32F) return failed(g, @"the texture cannot be read back");
        uint64_t row = row_bytes(t->format, t->width);
        if (n != row * t->height * t->depth) return failed(g, @"the buffer does not match the size of the texture");
        id<MTLBuffer> copy = [g->device newBufferWithLength:n options:MTLResourceStorageModeShared];
        if (!copy) return failed(g, @"not enough memory to read a texture");
        g->serial++;
        NSMutableArray *old = [NSMutableArray new];
        id<MTLCommandBuffer> cb = start(g);
        do_pending(g, cb);
        grafica_videos_show(g, old);
        if (t->tex.width != t->width || t->tex.height != t->height) {
            // A video before its first frame.
            memset(copy.contents, 0, n);
        } else {
            id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
            [blit copyFromTexture:t->tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(t->width, t->height, t->depth)
                         toBuffer:copy destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:row * t->height];
            [blit endEncoding];
        }
        t->used = g->serial;
        commit(g, cb, nil, old);
        idle(g);
        if (cb.error) return failed(g, cb.error.localizedDescription);
        memcpy(out, copy.contents, n);
        return 0;
    }
}
