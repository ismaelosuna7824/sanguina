// Direct3D 11: objects, pipelines, and the frames that Blood records as bytes. The counterpart of
// gpu_mac.m, with the same checks and messages.
//
// The runtime keeps what a frame uses alive and in order, so uploads need no queue of their own here.
#include "grafica_win.h"
#include <d3dcompiler.h>
#include <math.h>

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

enum { P_COMPILING, P_READY, P_FAILED };

// A stage of a source. The first pipeline that needs it compiles it.
struct GShader {
    GShader *next;
    char *source, *entry;
    size_t source_n;
    bool is_vertex, is_done;
    char *error;
    ID3DBlob *code;               // of vertex shaders, which input layouts are checked against
    ID3D11VertexShader *vertex;
    ID3D11PixelShader *fragment;
    // From the reflection.
    uint32_t uniforms, textures, cubes, volumes, samplers;
};

typedef struct {
    GObject o;
    _Atomic int state;            // the fields below are written before it leaves P_COMPILING
    _Atomic int uses;             // the handle, and the work that compiles it
    char *error;
    ID3D11VertexShader *vertex;
    ID3D11PixelShader *fragment;
    ID3D11InputLayout *input;
    ID3D11BlendState *blend;
    ID3D11DepthStencilState *depth;
    ID3D11RasterizerState *raster;
    Format format;
    bool has_depth;
    // By stream: bytes between elements and bytes an element reads, 0 without attributes.
    uint32_t stride[2], extent[2];
    // By stage.
    uint32_t uniforms[2], textures[2], cubes[2], volumes[2], samplers[2];
    // What the frame being submitted decided about it.
    uint64_t seen;
    bool is_armed;
} GPipeline;

static const DXGI_FORMAT PIXELS[F_COUNT] = {
    DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM,
    DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC3_UNORM};

static uint32_t side_at(uint32_t side, uint32_t level) { return MAX(side >> level, 1u); }

static uint64_t row_bytes(Format f, uint32_t width) {
    static const uint8_t TEXEL[F_COUNT] = {4, 4, 1, 2, 8, 4, 0, 0, 0};
    if (f >= F_BC1) return (uint64_t)(width + 3) / 4 * (f == F_BC1 ? 8 : 16);
    return (uint64_t)width * TEXEL[f];
}

static uint64_t row_count(Format f, uint32_t height) { return f >= F_BC1 ? (height + 3) / 4 : height; }

// Bytes of all the slices of a level: more would be a mistake, not a color table.
static const uint64_t MAX_VOLUME_BYTES = 1u << 28;

int32_t grafica_failed(GGpu *g, const char *why) {
    snprintf(g->message, sizeof g->message, "%s", why);
    return -1;
}

int32_t grafica_failed_with(GGpu *g, const char *what, HRESULT hr) {
    snprintf(g->message, sizeof g->message, "%s (0x%08lx)", what, (unsigned long)hr);
    return -1;
}

// ---- objects -----------------------------------------------------------------------------------

uint32_t grafica_add(GGpu *g, void *object, Kind kind) {
    GObject *o = object;
    uint32_t slot;
    if (g->vacant_count) {
        slot = g->vacant[--g->vacant_count];
    } else {
        if (g->count == 0xFFFFF) { grafica_failed(g, "too many GPU objects"); return 0; }
        if (g->count == g->capacity) {
            uint32_t cap = MAX(g->capacity * 2, 64u);
            g->slots = realloc(g->slots, cap * sizeof *g->slots);
            g->reused = realloc(g->reused, cap * sizeof *g->reused);
            g->vacant = realloc(g->vacant, cap * sizeof *g->vacant);
            if (!g->slots || !g->reused || !g->vacant) abort();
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
    g->slots[slot - 1] = NULL;
    // A slot whose numbers ran out stays empty: an old handle must never name a new object.
    if (++g->reused[slot - 1] < 0xFFF) g->vacant[g->vacant_count++] = slot;
}

static void count_texture(GTexture *t, uint64_t now) {
    atomic_fetch_add(&T_bytes, now - t->counted);
    t->counted = now;
}

static void end_pipeline(GPipeline *p) {
    if (atomic_fetch_sub(&p->uses, 1) != 1) return;
    RELEASE(p->vertex); RELEASE(p->fragment); RELEASE(p->input); RELEASE(p->blend); RELEASE(p->depth); RELEASE(p->raster);
    free(p->error);
    free(p);
}

static void end_object(GObject *o) {
    switch (o->kind) {
    case K_TEXTURE: {
        GTexture *t = (GTexture *)o;
        count_texture(t, 0);
        RELEASE(t->srv); RELEASE(t->rtv); RELEASE(t->dsv); RELEASE(t->tex); RELEASE(t->chain);
        if (t->turn) CloseHandle(t->turn);
        // Whoever shows the swap chain has a reference of its own: the last picture stays.
        if (t->layer) { t->layer->content = NULL; t->layer->is_due = false; }
        free(t);
        break;
    }
    case K_SAMPLER: RELEASE(((GSampler *)o)->state); free(o); break;
    case K_BUFFER: {
        GBuffer *b = (GBuffer *)o;
        atomic_fetch_sub(&B_bytes, b->length);
        RELEASE(b->buf);
        free(b->indices);
        free(b);
        break;
    }
    case K_PIPELINE: end_pipeline((GPipeline *)o); break;
    case K_FONT: grafica_font_end(o); break;
    case K_VIDEO: break;   // `grafica_video_free` ends them
    }
}

void grafica_free(uint64_t host, uint32_t ident) {
    GGpu *g = G(host);
    uint32_t slot = ident & 0xFFFFF;
    if (!slot || slot > g->count) return;
    GObject *o = g->slots[slot - 1];
    if (!o || o->ident != ident || o->kind == K_VIDEO) return;
    grafica_drop(g, ident);
    end_object(o);
}

// ---- the device --------------------------------------------------------------------------------

static ID3D11ShaderResourceView *view_of(GGpu *g, ID3D11Resource *t) {
    ID3D11ShaderResourceView *v = NULL;
    if (t) ID3D11Device5_CreateShaderResourceView(g->device, t, NULL, &v);
    RELEASE(t);
    return v;
}

static ID3D11ShaderResourceView *white(GGpu *g, uint32_t faces) {
    static const uint32_t WHITE = 0xFFFFFFFF;
    D3D11_TEXTURE2D_DESC d = {1, 1, 1, faces, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, faces == 6 ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0};
    D3D11_SUBRESOURCE_DATA s[6];
    for (uint32_t i = 0; i < 6; i++) s[i] = (D3D11_SUBRESOURCE_DATA){&WHITE, 4, 4};
    ID3D11Texture2D *t = NULL;
    ID3D11Device5_CreateTexture2D(g->device, &d, s, &t);
    return view_of(g, (ID3D11Resource *)t);
}

// Answers the color it is asked with, so a missing color table changes nothing. The first and last
// texels hold the ends of the range, which linear filtering would not reach.
static ID3D11ShaderResourceView *same_color(GGpu *g) {
    enum { N = 32 };
    uint8_t (*texels)[N][N][4] = malloc(N * sizeof *texels), ramp[N];
    if (!texels) return NULL;
    for (int i = 0; i < N; i++) ramp[i] = i == 0 ? 0 : i == N - 1 ? 255 : (uint8_t)lround((i + 0.5) / N * 255);
    for (int z = 0; z < N; z++) for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
        uint8_t *p = texels[z][y][x];
        p[0] = ramp[x]; p[1] = ramp[y]; p[2] = ramp[z]; p[3] = 255;
    }
    D3D11_TEXTURE3D_DESC d = {N, N, N, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
    D3D11_SUBRESOURCE_DATA s = {texels, N * 4, N * N * 4};
    ID3D11Texture3D *t = NULL;
    ID3D11Device5_CreateTexture3D(g->device, &d, &s, &t);
    free(texels);
    return view_of(g, (ID3D11Resource *)t);
}

static ID3D11SamplerState *make_sampler(GGpu *g, bool linear, bool mip_linear, bool repeat) {
    D3D11_TEXTURE_ADDRESS_MODE mode = repeat ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_CLAMP;
    D3D11_SAMPLER_DESC d = {
        .Filter = linear ? (mip_linear ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT)
                         : (mip_linear ? D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT),
        .AddressU = mode, .AddressV = mode, .AddressW = mode, .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX};
    ID3D11SamplerState *s = NULL;
    ID3D11Device5_CreateSamplerState(g->device, &d, &s);
    return s;
}

static void end_shaders(GGpu *g);

static void end_gpu(GGpu *g) {
    grafica_videos_end(g);
    for (uint32_t i = 0; i < g->count; i++) if (g->slots[i]) end_object(g->slots[i]);
    grafica_fonts_end(g);
    end_shaders(g);
    if (g->pool) { DestroyThreadpoolEnvironment(&g->env); CloseThreadpool(g->pool); }
    if (g->compiler) FreeLibrary(g->compiler);
    for (int i = 0; i < MAX_FRAMES + 2; i++) { RELEASE(g->timers[i].span); RELEASE(g->timers[i].from); RELEASE(g->timers[i].to); }
    RELEASE(g->white); RELEASE(g->white_cube); RELEASE(g->same_color); RELEASE(g->plain);
    RELEASE(g->data); RELEASE(g->constants); RELEASE(g->fence);
    if (g->event) CloseHandle(g->event);
    if (g->ctx) { ID3D11DeviceContext4_ClearState(g->ctx); ID3D11DeviceContext4_Flush(g->ctx); }
    RELEASE(g->ctx); RELEASE(g->device);
    free(g->slots); free(g->reused); free(g->vacant);
    free(g);
}

// Of the GPUs that have a display, the one that uses the least power: on a laptop with two, the other
// one sleeps. NULL leaves the choice to Windows.
static IDXGIAdapter1 *frugal_adapter(void) {
    HMODULE library = LoadLibraryExW(L"dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HRESULT(WINAPI *create)(REFIID, void **) = library ? (void *)GetProcAddress(library, "CreateDXGIFactory1") : NULL;
    IDXGIFactory6 *factory = NULL;
    IDXGIAdapter1 *found = NULL;
    if (create) create(&IID_IDXGIFactory6, (void **)&factory);
    for (UINT i = 0; factory && !found && SUCCEEDED(IDXGIFactory6_EnumAdapterByGpuPreference(factory, i, DXGI_GPU_PREFERENCE_MINIMUM_POWER, &IID_IDXGIAdapter1, (void **)&found)); i++) {
        IDXGIOutput *display = NULL;
        IDXGIAdapter1_EnumOutputs(found, 0, &display);
        if (!display) RELEASE(found);
        RELEASE(display);
    }
    RELEASE(factory);
    return found;
}

// `GRAFICA_WARP` draws with the processor: for tests, and for systems without a GPU.
static HRESULT open_device(GGpu *g) {
    static const D3D_FEATURE_LEVEL LEVELS[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    char asked[4];
    bool warp = GetEnvironmentVariableA("GRAFICA_WARP", asked, sizeof asked) > 0;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *ctx = NULL;
    HRESULT hr = E_FAIL;
    // Loaded here because the process of the scripts, which is this same executable, cannot start with
    // libraries that need a desktop, and would pay for them.
    HMODULE library = LoadLibraryExW(L"d3d11.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    PFN_D3D11_CREATE_DEVICE create = library ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(library, "D3D11CreateDevice") : NULL;
    IDXGIAdapter1 *adapter = warp ? NULL : frugal_adapter();
    // First with what decodes the videos of a scene, which not every one has; then without; then the processor.
    for (int i = warp ? 2 : 0; i < 3 && create && FAILED(hr); i++)
        hr = create(i == 2 ? NULL : (IDXGIAdapter *)adapter, i == 2 ? D3D_DRIVER_TYPE_WARP : adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT | (i ? 0 : D3D11_CREATE_DEVICE_VIDEO_SUPPORT), LEVELS, 2, D3D11_SDK_VERSION, &device, NULL, &ctx);
    RELEASE(adapter);
    if (SUCCEEDED(hr)) hr = ID3D11Device_QueryInterface(device, &IID_ID3D11Device5, (void **)&g->device);
    if (SUCCEEDED(hr)) hr = ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext4, (void **)&g->ctx);
    RELEASE(device);
    RELEASE(ctx);
    // Uniforms of a whole frame share a buffer.
    D3D11_FEATURE_DATA_D3D11_OPTIONS o = {0};
    if (SUCCEEDED(hr)) hr = ID3D11Device5_CheckFeatureSupport(g->device, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o);
    if (SUCCEEDED(hr) && !o.ConstantBufferOffsetting) hr = DXGI_ERROR_UNSUPPORTED;
    if (SUCCEEDED(hr)) hr = ID3D11Device5_CreateFence(g->device, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&g->fence);
    return hr;
}

uint64_t grafica_open(void) {
    GGpu *g = calloc(1, sizeof *g);
    if (!g) return 0;
    InitializeSRWLock(&g->lock);
    InitializeConditionVariable(&g->changed);
    if (FAILED(open_device(g))) { end_gpu(g); return 0; }
    g->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    g->pool = CreateThreadpool(NULL);
    if (!g->event || !g->pool) { g->pool = NULL; end_gpu(g); return 0; }
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    SetThreadpoolThreadMaximum(g->pool, MAX(2, system.dwNumberOfProcessors / 2));
    InitializeThreadpoolEnvironment(&g->env);
    SetThreadpoolCallbackPool(&g->env, g->pool);
    g->white = white(g, 1);
    g->white_cube = white(g, 6);
    g->same_color = same_color(g);
    g->plain = make_sampler(g, true, false, false);
    if (!g->white || !g->white_cube || !g->same_color || !g->plain) { end_gpu(g); return 0; }
    return (uint64_t)(uintptr_t)g;
}

// Notes that the system took the GPU away, such as after a shader that never ended.
static bool is_lost(GGpu *g) {
    if (g->is_lost) return true;
    HRESULT hr = ID3D11Device5_GetDeviceRemovedReason(g->device);
    if (hr == S_OK) return false;
    g->is_lost = g->has_fault = true;
    g->faults++;
    snprintf(g->fault, sizeof g->fault, "Windows reset the GPU (0x%08lx)", (unsigned long)hr);
    return true;
}

static uint64_t completed(GGpu *g) { return MIN(ID3D11Fence_GetCompletedValue(g->fence), g->serial); }

// Waits until the GPU has finished frame `serial`.
static void wait_for(GGpu *g, uint64_t serial) {
    // What is held may not have been sent yet.
    if (ID3D11Fence_GetCompletedValue(g->fence) < serial) ID3D11DeviceContext4_Flush(g->ctx);
    while (ID3D11Fence_GetCompletedValue(g->fence) < serial && !is_lost(g)) {
        if (FAILED(ID3D11Fence_SetEventOnCompletion(g->fence, serial, g->event))) return;
        WaitForSingleObject(g->event, 1000);
    }
}

// Reads the timers of the frames that have ended.
static void read_timers(GGpu *g) {
    for (int i = 0; i < MAX_FRAMES + 2; i++) {
        GTimer *t = &g->timers[i];
        if (!t->is_open) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT span;
        uint64_t from, to;
        if (ID3D11DeviceContext4_GetData(g->ctx, (ID3D11Asynchronous *)t->span, &span, sizeof span, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        t->is_open = false;
        if (ID3D11DeviceContext4_GetData(g->ctx, (ID3D11Asynchronous *)t->from, &from, sizeof from, 0) != S_OK ||
            ID3D11DeviceContext4_GetData(g->ctx, (ID3D11Asynchronous *)t->to, &to, sizeof to, 0) != S_OK || span.Disjoint || !span.Frequency) continue;
        g->gpu_last = (double)(to - from) / (double)span.Frequency;
        g->gpu_total += g->gpu_last;
    }
}

static GTimer *start_timer(GGpu *g) {
    for (int i = 0; i < MAX_FRAMES + 2; i++) {
        GTimer *t = &g->timers[i];
        if (t->is_open) continue;
        if (!t->span) {
            D3D11_QUERY_DESC span = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, stamp = {D3D11_QUERY_TIMESTAMP, 0};
            ID3D11Device5_CreateQuery(g->device, &span, &t->span);
            ID3D11Device5_CreateQuery(g->device, &stamp, &t->from);
            ID3D11Device5_CreateQuery(g->device, &stamp, &t->to);
            if (!t->span || !t->from || !t->to) return NULL;
        }
        ID3D11DeviceContext4_Begin(g->ctx, (ID3D11Asynchronous *)t->span);
        ID3D11DeviceContext4_End(g->ctx, (ID3D11Asynchronous *)t->from);
        return t;
    }
    return NULL;
}

static void stop_timer(GGpu *g, GTimer *t) {
    if (!t) return;
    ID3D11DeviceContext4_End(g->ctx, (ID3D11Asynchronous *)t->to);
    ID3D11DeviceContext4_End(g->ctx, (ID3D11Asynchronous *)t->span);
    t->is_open = true;
}

void grafica_idle(uint64_t host) {
    wait_for(G(host), G(host)->serial);
    read_timers(G(host));
}

void grafica_pipelines_wait(uint64_t host);

void grafica_close(uint64_t host) {
    GGpu *g = G(host);
    grafica_pipelines_wait(host);
    grafica_idle(host);
    end_gpu(g);
}

uint64_t grafica_message(uint64_t host, uint8_t *out, size_t cap) {
    size_t n = MIN(strlen(G(host)->message), cap);
    memcpy(out, G(host)->message, n);
    return n;
}

// Moves the last GPU fault to the message. 1 if there was one.
int32_t grafica_fault(uint64_t host) {
    GGpu *g = G(host);
    is_lost(g);
    if (!g->has_fault) return 0;
    g->has_fault = false;
    grafica_failed(g, g->fault);
    return 1;
}

void grafica_stats(uint64_t host, GraficaStats *s) {
    GGpu *g = G(host);
    read_timers(g);
    *s = (GraficaStats){g->gpu_last, g->gpu_total, completed(g), atomic_load(&T_bytes), atomic_load(&B_bytes), g->faults};
}

// ---- textures ----------------------------------------------------------------------------------

// A target starts with zeros in all its levels.
static void clear_target(GGpu *g, GTexture *t) {
    static const float ZERO[4];
    if (t->dsv) { ID3D11DeviceContext4_ClearDepthStencilView(g->ctx, t->dsv, D3D11_CLEAR_DEPTH, 0, 0); return; }
    ID3D11DeviceContext4_ClearRenderTargetView(g->ctx, t->rtv, ZERO);
    for (uint32_t i = 1; i < t->levels; i++) {
        D3D11_RENDER_TARGET_VIEW_DESC d = {.Format = PIXELS[t->format], .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D, .Texture2D = {i}};
        ID3D11RenderTargetView *v = NULL;
        if (FAILED(ID3D11Device5_CreateRenderTargetView(g->device, t->tex, &d, &v))) return;
        ID3D11DeviceContext4_ClearRenderTargetView(g->ctx, v, ZERO);
        RELEASE(v);
    }
}

static HRESULT make_texture(GGpu *g, GTexture *o) {
    bool deep = o->format == F_DEPTH32F;
    o->has_mips = o->levels > 1 && o->depth == 1 && o->format < F_DEPTH32F;
    UINT bind = D3D11_BIND_SHADER_RESOURCE | (deep ? D3D11_BIND_DEPTH_STENCIL : o->is_target || o->has_mips ? D3D11_BIND_RENDER_TARGET : 0);
    DXGI_FORMAT format = deep ? DXGI_FORMAT_R32_TYPELESS : PIXELS[o->format];
    HRESULT hr;
    if (o->depth > 1) {
        D3D11_TEXTURE3D_DESC d = {o->width, o->height, o->depth, o->levels, format, D3D11_USAGE_DEFAULT, bind};
        hr = ID3D11Device5_CreateTexture3D(g->device, &d, NULL, (ID3D11Texture3D **)&o->tex);
    } else {
        D3D11_TEXTURE2D_DESC d = {o->width, o->height, o->levels, 1, format, {1, 0}, D3D11_USAGE_DEFAULT, bind, 0, o->has_mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0};
        hr = ID3D11Device5_CreateTexture2D(g->device, &d, NULL, (ID3D11Texture2D **)&o->tex);
    }
    if (FAILED(hr)) return hr;
    D3D11_SHADER_RESOURCE_VIEW_DESC seen = {.Format = DXGI_FORMAT_R32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {0, 1}};
    hr = ID3D11Device5_CreateShaderResourceView(g->device, o->tex, deep ? &seen : NULL, &o->srv);
    if (FAILED(hr) || !o->is_target) return hr;
    if (deep) {
        D3D11_DEPTH_STENCIL_VIEW_DESC d = {.Format = DXGI_FORMAT_D32_FLOAT, .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D};
        return ID3D11Device5_CreateDepthStencilView(g->device, o->tex, &d, &o->dsv);
    }
    return ID3D11Device5_CreateRenderTargetView(g->device, o->tex, NULL, &o->rtv);
}

uint32_t grafica_texture(uint64_t host, const GraficaTexture *d) {
    GGpu *g = G(host);
    bool volume = d->depth > 1;
    uint32_t longest = MAX(MAX(d->width, d->height), d->depth);
    if (d->format >= F_COUNT || !d->width || !d->height || !d->depth || longest > (volume ? MAX_VOLUME_SIDE : MAX_SIDE) || !d->levels ||
        d->levels > 32 - (uint32_t)__builtin_clz(longest) || (d->format == F_DEPTH32F && !d->target) || (d->format >= F_BC1 && d->target) ||
        (volume && (d->target || d->format >= F_DEPTH32F || row_bytes(d->format, d->width) * d->height * d->depth > MAX_VOLUME_BYTES)))
        { grafica_failed(g, "bad texture size or format"); return 0; }
    GTexture *o = calloc(1, sizeof *o);
    if (!o) { grafica_failed(g, "not enough memory for a texture"); return 0; }
    o->o.kind = K_TEXTURE;
    o->format = d->format; o->width = d->width; o->height = d->height; o->depth = d->depth; o->levels = d->levels; o->is_target = d->target != 0;
    o->sampler = find(g, d->sampler, K_SAMPLER);
    HRESULT hr = make_texture(g, o);
    if (FAILED(hr)) {
        end_object(&o->o);
        grafica_failed_with(g, "not enough memory for a texture", hr);
        return 0;
    }
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < d->levels; i++) bytes += row_bytes(d->format, side_at(d->width, i)) * row_count(d->format, side_at(d->height, i)) * side_at(d->depth, i);
    count_texture(o, bytes);
    if (o->is_target) clear_target(g, o);
    uint32_t ident = grafica_add(g, o, K_TEXTURE);
    if (!ident) end_object(&o->o);
    return ident;
}

// `bytes` are exactly the rows of the level, slice after slice.
int32_t grafica_texture_write(uint64_t host, uint32_t ident, uint32_t level, const uint8_t *bytes, size_t n) {
    GGpu *g = G(host);
    GTexture *t = find(g, ident, K_TEXTURE);
    if (!t) return grafica_failed(g, "the texture is not alive");
    if (t->chain || t->format == F_DEPTH32F || level >= t->levels) return grafica_failed(g, "the texture has no such pixels");
    uint32_t w = side_at(t->width, level), h = side_at(t->height, level), z = side_at(t->depth, level);
    uint64_t row = row_bytes(t->format, w), slice = row * row_count(t->format, h);
    if (n != slice * z) return grafica_failed(g, "the pixels do not match the size of the texture");
    ID3D11DeviceContext4_UpdateSubresource(g->ctx, t->tex, level, NULL, bytes, (UINT)row, (UINT)slice);
    return 0;
}

int32_t grafica_mipmaps(uint64_t host, uint32_t ident) {
    GGpu *g = G(host);
    GTexture *t = find(g, ident, K_TEXTURE);
    if (!t || t->chain || t->format >= F_DEPTH32F) return grafica_failed(g, "the texture cannot have mipmaps");
    if (t->has_mips) ID3D11DeviceContext4_GenerateMips(g->ctx, t->srv);
    return 0;
}

// ---- layers ------------------------------------------------------------------------------------

static HRESULT open_chain(GTexture *t, GGpu *g) {
    ID3D11Texture2D *back = NULL;
    HRESULT hr = IDXGISwapChain2_GetBuffer(t->chain, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (SUCCEEDED(hr)) hr = ID3D11Device5_CreateRenderTargetView(g->device, (ID3D11Resource *)back, NULL, &t->rtv);
    RELEASE(back);
    count_texture(t, (uint64_t)t->width * t->height * 4 * MAX_FRAMES);
    return hr;
}

uint32_t grafica_layer(uint64_t host, uint64_t address, uint32_t w, uint32_t h) {
    GGpu *g = G(host);
    GraficaLayer *layer = (GraficaLayer *)(uintptr_t)address;
    if (!layer || !w || !h || MAX(w, h) > MAX_SIDE) { grafica_failed(g, "not a layer, or a bad size"); return 0; }
    IDXGIDevice1 *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    IDXGISwapChain1 *made = NULL;
    HRESULT hr = ID3D11Device5_QueryInterface(g->device, &IID_IDXGIDevice1, (void **)&dxgi);
    if (SUCCEEDED(hr)) hr = IDXGIDevice1_GetAdapter(dxgi, &adapter);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    DXGI_SWAP_CHAIN_DESC1 d = {
        .Width = w, .Height = h, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = MAX_FRAMES,
        .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    if (SUCCEEDED(hr)) hr = IDXGIFactory2_CreateSwapChainForComposition(factory, (IUnknown *)g->device, &d, NULL, &made);
    GTexture *o = SUCCEEDED(hr) ? calloc(1, sizeof *o) : NULL;
    if (o) {
        o->o.kind = K_TEXTURE;
        o->format = F_BGRA8; o->width = w; o->height = h; o->depth = 1; o->levels = 1; o->is_target = true;
        hr = IDXGISwapChain1_QueryInterface(made, &IID_IDXGISwapChain2, (void **)&o->chain);
        if (SUCCEEDED(hr)) hr = IDXGISwapChain2_SetMaximumFrameLatency(o->chain, 1);
        if (SUCCEEDED(hr)) { o->turn = IDXGISwapChain2_GetFrameLatencyWaitableObject(o->chain); hr = open_chain(o, g); }
    }
    RELEASE(made); RELEASE(factory); RELEASE(adapter); RELEASE(dxgi);
    if (!o || FAILED(hr)) {
        if (o) end_object(&o->o);
        grafica_failed_with(g, "the layer cannot be drawn to", hr);
        return 0;
    }
    uint32_t ident = grafica_add(g, o, K_TEXTURE);
    if (!ident) { end_object(&o->o); return 0; }
    o->layer = layer;
    layer->content = (IUnknown *)o->chain;
    atomic_store(&layer->frames, 0);
    return ident;
}

int32_t grafica_layer_resize(uint64_t host, uint32_t ident, uint32_t w, uint32_t h) {
    GGpu *g = G(host);
    GTexture *t = find(g, ident, K_TEXTURE);
    if (!t || !t->chain || !w || !h || MAX(w, h) > MAX_SIDE) return grafica_failed(g, "not a layer, or a bad size");
    if (t->width == w && t->height == h) return 0;
    ID3D11DeviceContext4_OMSetRenderTargets(g->ctx, 0, NULL, NULL);
    RELEASE(t->rtv);
    HRESULT hr = IDXGISwapChain2_ResizeBuffers(t->chain, 0, w, h, DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    if (SUCCEEDED(hr)) { t->width = w; t->height = h; }
    HRESULT again = open_chain(t, g);
    if (FAILED(hr) || FAILED(again)) return grafica_failed_with(g, "the layer cannot be resized", FAILED(hr) ? hr : again);
    return 0;
}

uint32_t grafica_sampler(uint64_t host, uint32_t linear, uint32_t mip_linear, uint32_t repeat) {
    GGpu *g = G(host);
    GSampler *s = calloc(1, sizeof *s);
    if (!s) return 0;
    s->state = make_sampler(g, linear, mip_linear, repeat);
    return grafica_add(g, s, K_SAMPLER);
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
    GGpu *g = G(host);
    if (!n || n > 1u << 30) { grafica_failed(g, "bad buffer size"); return 0; }
    GBuffer *b = calloc(1, sizeof *b);
    if (!b) { grafica_failed(g, "not enough memory for a buffer"); return 0; }
    b->o.kind = K_BUFFER;
    D3D11_BUFFER_DESC d = {.ByteWidth = (UINT)n, .Usage = is_index ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT, .BindFlags = is_index ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER};
    D3D11_SUBRESOURCE_DATA s = {bytes};
    HRESULT hr = ID3D11Device5_CreateBuffer(g->device, &d, &s, &b->buf);
    b->max_index = -1;
    if (is_index) {
        b->max_index = largest(bytes, n / 2);
        b->indices = malloc(n);
        if (b->indices) memcpy(b->indices, bytes, n); else hr = E_OUTOFMEMORY;
    }
    if (FAILED(hr)) { end_object(&b->o); grafica_failed_with(g, "not enough memory for a buffer", hr); return 0; }
    b->length = n;
    atomic_fetch_add(&B_bytes, n);
    uint32_t ident = grafica_add(g, b, K_BUFFER);
    if (!ident) end_object(&b->o);
    return ident;
}

int32_t grafica_buffer_write(uint64_t host, uint32_t ident, uint64_t offset, const uint8_t *bytes, size_t n) {
    GGpu *g = G(host);
    GBuffer *b = find(g, ident, K_BUFFER);
    if (!b || b->max_index >= 0) return grafica_failed(g, "not a live vertex buffer");
    if (offset > b->length || n > b->length - offset) return grafica_failed(g, "the bytes do not fit in the buffer");
    if (offset % 4 || n % 4) return grafica_failed(g, "buffers are written in multiples of 4 bytes");
    if (!n) return 0;
    D3D11_BOX part = {(UINT)offset, 0, 0, (UINT)(offset + n), 1, 1};
    ID3D11DeviceContext4_UpdateSubresource(g->ctx, (ID3D11Resource *)b->buf, 0, &part, bytes, 0, 0);
    return 0;
}

// ---- pipelines ---------------------------------------------------------------------------------

static const uint8_t ATTRIBUTE_BYTES[] = {4, 8, 12, 16, 16};

static char *copy_text(const void *p, size_t n) {
    char *s = malloc(n + 1);
    if (!s) abort();
    memcpy(s, p, n);
    s[n] = 0;
    return s;
}

static char *printed(const char *format, ...) {
    char text[512];
    va_list list;
    va_start(list, format);
    vsnprintf(text, sizeof text, format, list);
    va_end(list);
    return copy_text(text, strlen(text));
}

static void end_shader(GShader *s) {
    RELEASE(s->code); RELEASE(s->vertex); RELEASE(s->fragment);
    free(s->source); free(s->entry); free(s->error);
    free(s);
}

static void end_shaders(GGpu *g) {
    while (g->shaders) { GShader *s = g->shaders; g->shaders = s->next; end_shader(s); }
}

// Reads what the shader binds. Anything outside the conventions is an error.
static char *reflect(GShader *s, ID3D11ShaderReflection *r) {
    D3D11_SHADER_DESC d;
    if (FAILED(r->lpVtbl->GetDesc(r, &d))) return printed("the shader cannot be read");
    for (UINT i = 0; i < d.BoundResources; i++) {
        D3D11_SHADER_INPUT_BIND_DESC b;
        r->lpVtbl->GetResourceBindingDesc(r, i, &b);
        if (b.Type == D3D_SIT_CBUFFER) {
            if (b.BindPoint) return printed("the shader reads buffer %u, which nothing fills", b.BindPoint);
            ID3D11ShaderReflectionConstantBuffer *c = r->lpVtbl->GetConstantBufferByName(r, b.Name);
            D3D11_SHADER_BUFFER_DESC cd;
            if (FAILED(c->lpVtbl->GetDesc(c, &cd))) return printed("the shader cannot be read");
            // The size of the block is rounded up; the last value says what it needs.
            uint32_t end = 1;
            for (UINT k = 0; k < cd.Variables; k++) {
                ID3D11ShaderReflectionVariable *v = c->lpVtbl->GetVariableByIndex(c, k);
                D3D11_SHADER_VARIABLE_DESC vd;
                if (SUCCEEDED(v->lpVtbl->GetDesc(v, &vd))) end = MAX(end, vd.StartOffset + vd.Size);
            }
            s->uniforms = end;
        } else if (b.Type == D3D_SIT_TEXTURE) {
            if (b.BindPoint >= MAX_SLOTS || (b.Dimension != D3D_SRV_DIMENSION_TEXTURE2D && b.Dimension != D3D_SRV_DIMENSION_TEXTURECUBE && b.Dimension != D3D_SRV_DIMENSION_TEXTURE3D))
                return printed("texture %u is not a 2D, 3D or cube texture under %d", b.BindPoint, MAX_SLOTS);
            s->textures |= 1u << b.BindPoint;
            if (b.Dimension == D3D_SRV_DIMENSION_TEXTURECUBE) s->cubes |= 1u << b.BindPoint;
            if (b.Dimension == D3D_SRV_DIMENSION_TEXTURE3D) s->volumes |= 1u << b.BindPoint;
        } else if (b.Type == D3D_SIT_SAMPLER) {
            if (b.BindPoint >= MAX_SLOTS) return printed("sampler %u is past %d", b.BindPoint, MAX_SLOTS);
            s->samplers |= 1u << b.BindPoint;
        } else {
            return printed("the shader binds something other than buffers, textures and samplers");
        }
    }
    return NULL;
}

static char *compile(GGpu *g, GShader *s) {
    pD3DCompile compiler = (pD3DCompile)(void *)GetProcAddress(g->compiler, "D3DCompile");
    HRESULT(WINAPI *reflector)(LPCVOID, SIZE_T, REFIID, void **) = (void *)GetProcAddress(g->compiler, "D3DReflect");
    if (!compiler || !reflector) return printed("Windows has no compiler for shaders");
    ID3DBlob *code = NULL, *log = NULL;
    HRESULT hr = E_FAIL;
    // Direct3D has no derivatives in loops that do not unroll. The second try is for shaders that
    // say what to do then. Shaders divide by zero and test for it, so infinities and NaN must survive.
    for (int again = 0; again < 2; again++) {
        D3D_SHADER_MACRO macros[] = {{s->is_vertex ? "STAGE_VERTEX" : "STAGE_FRAGMENT", "1"}, {again ? "LOOPS_WITHOUT_GRADIENTS" : NULL, "1"}, {NULL, NULL}};
        RELEASE(log);
        hr = compiler(s->source, s->source_n, "shader", macros, NULL, s->entry, s->is_vertex ? "vs_5_0" : "ps_5_0", D3DCOMPILE_IEEE_STRICTNESS, 0, &code, &log);
        if (SUCCEEDED(hr) || s->is_vertex || !strstr(s->source, "LOOPS_WITHOUT_GRADIENTS")) break;
    }
    char *bad = NULL;
    if (FAILED(hr)) bad = log ? copy_text(ID3D10Blob_GetBufferPointer(log), strnlen(ID3D10Blob_GetBufferPointer(log), ID3D10Blob_GetBufferSize(log))) : printed("Direct3D refused the shader (0x%08lx)", (unsigned long)hr);
    RELEASE(log);
    if (bad) return bad;
    const void *bytes = ID3D10Blob_GetBufferPointer(code);
    size_t n = ID3D10Blob_GetBufferSize(code);
    ID3D11ShaderReflection *r = NULL;
    hr = reflector(bytes, n, &IID_ID3D11ShaderReflection, (void **)&r);
    if (SUCCEEDED(hr)) { bad = reflect(s, r); r->lpVtbl->Release(r); }
    if (!bad && SUCCEEDED(hr)) hr = s->is_vertex ? ID3D11Device5_CreateVertexShader(g->device, bytes, n, NULL, &s->vertex) : ID3D11Device5_CreatePixelShader(g->device, bytes, n, NULL, &s->fragment);
    if (!bad && FAILED(hr)) bad = printed("Direct3D refused the shader (0x%08lx)", (unsigned long)hr);
    if (s->is_vertex && !bad) s->code = code; else RELEASE(code);
    return bad;
}

// The stage of a source, compiled by whoever asks first while the others wait.
static GShader *shader(GGpu *g, const char *source, size_t n, const char *entry, bool is_vertex) {
    AcquireSRWLockExclusive(&g->lock);
    GShader *s = g->shaders;
    while (s && !(s->is_vertex == is_vertex && s->source_n == n && !strcmp(s->entry, entry) && !memcmp(s->source, source, n))) s = s->next;
    if (s) {
        while (!s->is_done) SleepConditionVariableSRW(&g->changed, &g->lock, INFINITE, 0);
        ReleaseSRWLockExclusive(&g->lock);
        return s;
    }
    s = calloc(1, sizeof *s);
    if (!s) abort();
    s->source = copy_text(source, n);
    s->source_n = n;
    s->entry = copy_text(entry, strlen(entry));
    s->is_vertex = is_vertex;
    s->next = g->shaders;
    g->shaders = s;
    ReleaseSRWLockExclusive(&g->lock);
    char *error = compile(g, s);
    AcquireSRWLockExclusive(&g->lock);
    s->error = error;
    s->is_done = true;
    WakeAllConditionVariable(&g->changed);
    ReleaseSRWLockExclusive(&g->lock);
    return s;
}

typedef struct {
    GGpu *g;
    GPipeline *p;
    char *source, *vertex, *fragment;
    size_t source_n;
    D3D11_INPUT_ELEMENT_DESC *inputs;
    UINT count;
} Build;

static char *build(Build *b) {
    GPipeline *p = b->p;
    GShader *stages[2] = {shader(b->g, b->source, b->source_n, b->vertex, true), NULL};
    if (stages[0]->error) return copy_text(stages[0]->error, strlen(stages[0]->error));
    stages[1] = shader(b->g, b->source, b->source_n, b->fragment, false);
    if (stages[1]->error) return copy_text(stages[1]->error, strlen(stages[1]->error));
    for (int i = 0; i < 2; i++) {
        p->uniforms[i] = stages[i]->uniforms; p->textures[i] = stages[i]->textures; p->cubes[i] = stages[i]->cubes;
        p->volumes[i] = stages[i]->volumes; p->samplers[i] = stages[i]->samplers;
    }
    if (b->count) {
        HRESULT hr = ID3D11Device5_CreateInputLayout(b->g->device, b->inputs, b->count, ID3D10Blob_GetBufferPointer(stages[0]->code), ID3D10Blob_GetBufferSize(stages[0]->code), &p->input);
        if (FAILED(hr)) return printed("the attributes do not match the vertex shader (0x%08lx)", (unsigned long)hr);
    }
    p->vertex = stages[0]->vertex;
    ID3D11VertexShader_AddRef(p->vertex);
    p->fragment = stages[1]->fragment;
    ID3D11PixelShader_AddRef(p->fragment);
    return NULL;
}

static void CALLBACK build_work(PTP_CALLBACK_INSTANCE instance, void *context) {
    (void)instance;
    Build *b = context;
    GGpu *g = b->g;
    char *why = build(b);
    b->p->error = why;
    atomic_store(&b->p->state, why ? P_FAILED : P_READY);
    end_pipeline(b->p);
    free(b->source); free(b->vertex); free(b->fragment); free(b->inputs); free(b);
    AcquireSRWLockExclusive(&g->lock);
    g->compiling--;
    WakeAllConditionVariable(&g->changed);
    ReleaseSRWLockExclusive(&g->lock);
}

static HRESULT make_states(GGpu *g, GPipeline *p, const GraficaPipeline *c) {
    // Alpha has factors of its own names.
    static const D3D11_BLEND COLORS[] = {D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_SRC_ALPHA,
        D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA};
    static const D3D11_BLEND ALPHAS[] = {D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_SRC_ALPHA,
        D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA};
    static const D3D11_BLEND_OP OPS[] = {D3D11_BLEND_OP_ADD, D3D11_BLEND_OP_SUBTRACT, D3D11_BLEND_OP_REV_SUBTRACT, D3D11_BLEND_OP_MIN, D3D11_BLEND_OP_MAX};
    static const D3D11_COMPARISON_FUNC COMPARES[] = {D3D11_COMPARISON_ALWAYS, D3D11_COMPARISON_LESS_EQUAL, D3D11_COMPARISON_LESS, D3D11_COMPARISON_NEVER};
    const uint32_t *b = c->blend;
    D3D11_BLEND_DESC bd = {.RenderTarget[0] = {
        .BlendEnable = !(b[0] == 1 && b[1] == 0 && b[2] == 0 && b[3] == 1 && b[4] == 0 && b[5] == 0),
        .SrcBlend = COLORS[b[0]], .DestBlend = COLORS[b[1]], .BlendOp = OPS[b[2]],
        .SrcBlendAlpha = ALPHAS[b[3]], .DestBlendAlpha = ALPHAS[b[4]], .BlendOpAlpha = OPS[b[5]], .RenderTargetWriteMask = c->write_mask & 15}};
    HRESULT hr = ID3D11Device5_CreateBlendState(g->device, &bd, &p->blend);
    if (FAILED(hr)) return hr;
    D3D11_DEPTH_STENCIL_DESC dd = {.DepthEnable = c->has_depth != 0, .DepthWriteMask = c->depth_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO, .DepthFunc = COMPARES[c->compare]};
    hr = ID3D11Device5_CreateDepthStencilState(g->device, &dd, &p->depth);
    if (FAILED(hr)) return hr;
    D3D11_RASTERIZER_DESC rd = {.FillMode = D3D11_FILL_SOLID, .CullMode = c->cull_back ? D3D11_CULL_BACK : D3D11_CULL_NONE, .FrontCounterClockwise = TRUE,
        .DepthBias = c->has_depth ? (INT)lroundf(c->bias) : 0, .SlopeScaledDepthBias = c->has_depth ? c->bias_slope : 0, .DepthClipEnable = TRUE, .ScissorEnable = TRUE};
    return ID3D11Device5_CreateRasterizerState(g->device, &rd, &p->raster);
}

// ---- shaders of ours ---------------------------------------------------------------------------

// Blood hands on the Metal source of each shader, on both systems: these say the same in HLSL, and a change
// goes in both. They are found by the names of their entry points.
static const char HLSL_BLIT[] = {
#embed "hlsl/fullscreen.hlsl"
    ,
#embed "hlsl/blit.hlsl"
};
static const char HLSL_BLOOM[] = {
#embed "hlsl/fullscreen.hlsl"
    ,
#embed "hlsl/bloom.hlsl"
};
static const char HLSL_GLOWING[] = {
#embed "hlsl/fullscreen.hlsl"
    ,
#embed "hlsl/glowing.hlsl"
};
static const char HLSL_OCCLUSION[] = {
#embed "hlsl/fullscreen.hlsl"
    ,
#embed "hlsl/occlusion.hlsl"
};
static const char HLSL_DEPTH[] = {
#embed "hlsl/depth.hlsl"
};
static const char HLSL_PARTICLE[] = {
#embed "hlsl/particle.hlsl"
};
static const char HLSL_BACKDROP[] = {
#embed "hlsl/backdrop.hlsl"
};
static const char HLSL_MESH[] = {
#embed "hlsl/mesh.hlsl"
};
static const char HLSL_STAGE[] = {
#embed "hlsl/stage.hlsl"
};
static const char HLSL_TRACK_TEXT[] = {
#embed "hlsl/track_text.hlsl"
};
static const char HLSL_TEXT[] = {
#embed "hlsl/text.hlsl"
};
static const char HLSL_PART[] = {
#embed "hlsl/part.hlsl"
};

typedef struct { const char *vertex, *fragment, *mark, *text; size_t n; } Own;
#define OWN(vertex, fragment, mark, text) {vertex, fragment, mark, text, sizeof text}
static const Own OWNS[] = {
    OWN("fullscreen", "blit", NULL, HLSL_BLIT), OWN("fullscreen", "extract", NULL, HLSL_BLOOM), OWN("fullscreen", "glowing", NULL, HLSL_GLOWING), OWN("fullscreen", "occlusion", NULL, HLSL_OCCLUSION),
    OWN("mesh", NULL, NULL, HLSL_DEPTH), OWN("particle", NULL, NULL, HLSL_PARTICLE), OWN("particle_refract", NULL, NULL, HLSL_PARTICLE),
    OWN("backdrop_vertex", NULL, NULL, HLSL_BACKDROP), OWN("mesh_vertex", NULL, NULL, HLSL_MESH), OWN("stage_vertex", NULL, NULL, HLSL_STAGE),
    // Two packages have a shader for texts: only one takes a rectangle.
    OWN("text_vertex", NULL, "struct Place", HLSL_TRACK_TEXT), OWN("text_vertex", NULL, NULL, HLSL_TEXT), OWN("part_vs", NULL, NULL, HLSL_PART)};

static bool is_name(const uint8_t *s, size_t n, const char *name) { return !name || (strlen(name) == n && !memcmp(s, name, n)); }

// The HLSL of a shader of ours, or NULL for one that already is.
static const Own *own_shader(const uint8_t *source, size_t n, const uint8_t *vs, size_t vs_n, const uint8_t *fs, size_t fs_n) {
    char head[4096];
    size_t k = MIN(n, sizeof head - 1);
    memcpy(head, source, k);
    head[k] = 0;
    if (!strstr(head, "metal_stdlib")) return NULL;
    for (size_t i = 0; i < sizeof OWNS / sizeof *OWNS; i++)
        if (is_name(vs, vs_n, OWNS[i].vertex) && is_name(fs, fs_n, OWNS[i].fragment) && (!OWNS[i].mark || strstr(head, OWNS[i].mark))) return &OWNS[i];
    return NULL;
}

// Vertex inputs are `ATTRIBUTE<location>`: slot 0 has a step per vertex, and slot 1 per instance.
uint32_t grafica_pipeline(uint64_t host, const uint8_t *source, size_t source_n, const uint8_t *vs, size_t vs_n, const uint8_t *fs, size_t fs_n,
                          const GraficaPipeline *c, const GraficaAttribute *attributes, size_t count) {
    static const DXGI_FORMAT FORMATS[] = {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_UINT};
    GGpu *g = G(host);
    const Own *own = own_shader(source, source_n, vs, vs_n, fs, fs_n);
    if (own) { source = (const uint8_t *)own->text; source_n = own->n; }
    GPipeline *p = calloc(1, sizeof *p);
    Build *b = calloc(1, sizeof *b);
    D3D11_INPUT_ELEMENT_DESC *inputs = calloc(count + 1, sizeof *inputs);
    if (!p || !b || !inputs) abort();
    p->o.kind = K_PIPELINE;
    atomic_store(&p->uses, 2);
    p->format = c->format;
    p->has_depth = c->has_depth != 0;
    char *bad = NULL;
    if (c->format >= F_DEPTH32F) bad = printed("not a format to draw to");
    uint32_t strides[2] = {c->stride, c->instance_stride};
    for (size_t i = 0; i < count && !bad; i++) {
        GraficaAttribute a = attributes[i];
        uint32_t stride = strides[a.stream], size = ATTRIBUTE_BYTES[a.format];
        if (a.location > 30 || a.offset % 4 || stride % 4 || stride > 2048 || a.offset > stride || size > stride - a.offset) {
            bad = printed("attribute %u does not fit in its stride", a.location);
            break;
        }
        inputs[i] = (D3D11_INPUT_ELEMENT_DESC){"ATTRIBUTE", a.location, FORMATS[a.format], a.stream, a.offset, a.stream ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA, a.stream};
        p->stride[a.stream] = stride;
        p->extent[a.stream] = MAX(p->extent[a.stream], a.offset + size);
    }
    if (!bad) {
        HRESULT hr = make_states(g, p, c);
        if (FAILED(hr)) bad = printed("Direct3D refused the pipeline (0x%08lx)", (unsigned long)hr);
    }
    // Only a load needs the compiler, which takes several megabytes.
    if (!bad && !g->compiler && !(g->compiler = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32))) bad = printed("Windows has no compiler for shaders");
    uint32_t ident = grafica_add(g, p, K_PIPELINE);
    if (!ident) { free(b); free(inputs); free(bad); atomic_store(&p->uses, 1); end_pipeline(p); return 0; }
    if (!bad) {
        *b = (Build){g, p, copy_text(source, source_n), copy_text(vs, vs_n), copy_text(fs, fs_n), source_n, inputs, (UINT)count};
        AcquireSRWLockExclusive(&g->lock);
        g->compiling++;
        ReleaseSRWLockExclusive(&g->lock);
        if (TrySubmitThreadpoolCallback(build_work, b, &g->env)) return ident;
        AcquireSRWLockExclusive(&g->lock);
        g->compiling--;
        ReleaseSRWLockExclusive(&g->lock);
        free(b->source); free(b->vertex); free(b->fragment);
        bad = printed("not enough memory to compile a shader");
    }
    free(b);
    free(inputs);
    p->error = bad;
    atomic_store(&p->uses, 1);
    atomic_store(&p->state, P_FAILED);
    return ident;
}

// 0 compiling, 1 ready, 2 failed with the log as the message, -1 not a pipeline.
int32_t grafica_pipeline_state(uint64_t host, uint32_t ident) {
    GGpu *g = G(host);
    GPipeline *p = find(g, ident, K_PIPELINE);
    if (!p) return grafica_failed(g, "the pipeline is not alive");
    int s = atomic_load(&p->state);
    if (s == P_FAILED) grafica_failed(g, p->error);
    return s;
}

// Also forgets the sources and the compiler, which only save work while a scene loads.
void grafica_pipelines_wait(uint64_t host) {
    GGpu *g = G(host);
    AcquireSRWLockExclusive(&g->lock);
    while (g->compiling) SleepConditionVariableSRW(&g->changed, &g->lock, INFINITE, 0);
    ReleaseSRWLockExclusive(&g->lock);
    end_shaders(g);
    if (g->compiler) { FreeLibrary(g->compiler); g->compiler = NULL; }
}

// ---- frames ------------------------------------------------------------------------------------

// Commands are 32-bit words: the operation and then its arguments. Mirrors frame.blood.
enum { C_BEGIN = 1, C_END, C_VIEWPORT, C_SCISSOR, C_PIPELINE, C_TEXTURE, C_SAMPLER, C_UNIFORMS, C_BYTES, C_BUFFER,
       C_INDICES, C_INDEX_BUFFER, C_DRAW, C_DRAW_INDEXED, C_COPY, C_MIPS, C_COUNT };
static const uint8_t ARGUMENTS[C_COUNT] = {0, 10, 0, 4, 4, 1, 3, 3, 3, 3, 3, 2, 1, 4, 4, 2, 1};
// Uniform blocks start and end at multiples of 16 registers of 16 bytes, and have 4096 at most.
enum { MAX_WORDS = 11, BLOCK = 256, MAX_BLOCK = 65536 };

typedef struct { GBuffer *buffer; uint64_t offset, length; bool is_set; } Span;

// What the commands so far have bound in the current pass.
typedef struct {
    GTexture *color, *depth;
    GPipeline *pipe;
    GTexture *textures[2][MAX_SLOTS];
    GSampler *samplers[2][MAX_SLOTS];
    Span uniforms[2], streams[2], indices;
    bool is_clipped;              // the scissor is empty
    uint32_t constants;           // where the next uniforms go
} Bound;

static float number(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }

static uint64_t index_bytes(const Bound *b) { return b->indices.buffer ? b->indices.buffer->length : b->indices.length; }

static const uint8_t *index_data(const Bound *b, const uint8_t *data) { return b->indices.buffer ? b->indices.buffer->indices : data + b->indices.offset; }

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
        if (t->chain) return "a layer cannot be read";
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
        if (w[0] == C_BYTES) { b->streams[w[1]] = (Span){NULL, w[2], w[3], true}; return NULL; }
        if (w[3] > MAX_BLOCK) return "the uniforms take more than 64 KiB";
        for (uint32_t i = first; i <= last; i++) b->uniforms[i] = (Span){NULL, b->constants, w[3], true};
        b->constants += (w[3] + BLOCK - 1) / BLOCK * BLOCK;
        return NULL;
    }
    case C_BUFFER: {
        GBuffer *o = find(g, w[2], K_BUFFER);
        if (w[1] > 1) return "no such stream";
        if (!o || o->max_index >= 0) return "not a live vertex buffer";
        if (w[3] % 4 || w[3] > o->length) return "the offset is outside of the buffer";
        b->streams[w[1]] = (Span){o, w[3], o->length - w[3], true};
        return NULL;
    }
    case C_INDICES:
        if (w[1] % 32 || w[1] > data_n || (uint64_t)w[2] * 2 > data_n - w[1]) return "the indices are outside of the frame's data";
        b->indices = (Span){NULL, w[1], (uint64_t)w[2] * 2, true};
        return NULL;
    case C_INDEX_BUFFER: {
        GBuffer *o = find(g, w[1], K_BUFFER);
        if (!o || o->max_index < 0) return "not a live index buffer";
        b->indices = (Span){o, 0, o->length, true};
        return NULL;
    }
    }
    return "unknown command";
}

// Whether `count` elements from `first` on end inside the stream.
static bool covers(const GPipeline *p, const Bound *b, int stream, uint64_t first, uint64_t count) {
    if (!p->stride[stream]) return true;
    const Span *s = &b->streams[stream];
    return s->is_set && (first + count - 1) * p->stride[stream] + p->extent[stream] <= s->length;
}

static const char *check_draw(GGpu *g, const Bound *b, const uint32_t *w, const uint8_t *data, GraficaResult *r) {
    GPipeline *p = b->pipe;
    if (!p) return "no pipeline is set";
    // It can become ready at any moment: the frame sticks to what it saw first.
    if (p->seen != g->looks) { p->seen = g->looks; p->is_armed = atomic_load(&p->state) == P_READY; }
    if (!p->is_armed) { r->skipped++; return NULL; }
    if (p->format != b->color->format) return "the pipeline draws to another format";
    if (p->has_depth != (b->depth != NULL)) return "the pipeline and the pass do not agree about depth";
    for (int s = 0; s < 2; s++) {
        if (p->uniforms[s] && (!b->uniforms[s].is_set || b->uniforms[s].length < p->uniforms[s])) return "the uniforms are shorter than the shader's block";
        for (uint32_t m = p->textures[s]; m; m &= m - 1) {
            int i = __builtin_ctz(m);
            GTexture *t = b->textures[s][i];
            if (!t) continue;
            if (t == b->color || t == b->depth) return "a target is read by its own pass";
            if (p->cubes[s] >> i & 1) continue;
            bool volume = p->volumes[s] >> i & 1;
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
        if (!b->indices.is_set || ((uint64_t)w[1] + w[2]) * 2 > index_bytes(b)) return "the indices end before the draw";
        if (!covers(p, b, 1, 0, instances)) return "the instances end before the draw";
        // The largest index of the whole buffer usually answers; otherwise look at the ones drawn.
        if (p->stride[0] && !(b->indices.buffer && covers(p, b, 0, w[3], (uint64_t)b->indices.buffer->max_index + 1)) &&
            !covers(p, b, 0, w[3], (uint64_t)largest(index_data(b, data) + (uint64_t)w[1] * 2, w[2]) + 1))
            return "an index is past the last vertex";
    }
    r->draws++;
    return NULL;
}

static const char *check_begin(GGpu *g, Bound *b, const uint32_t *w) {
    GTexture *c = find(g, w[1], K_TEXTURE), *d = w[7] ? find(g, w[7], K_TEXTURE) : NULL;
    if (!c) return "the target is not alive";
    if (!c->is_target || c->format == F_DEPTH32F) return "the texture is not a colour target";
    if (w[2] > 2 || w[8] > 2) return "no such load action";
    if (w[7]) {
        if (!d) return "the depth target is not alive";
        if (d->format != F_DEPTH32F) return "the depth target has no depth";
        if (d->width != c->width || d->height != c->height) return "the depth target has another size";
    }
    *b = (Bound){.color = c, .depth = d, .constants = b->constants};
    return NULL;
}

static const char *check_copy(GGpu *g, const uint32_t *w) {
    GTexture *a = find(g, w[1], K_TEXTURE), *b = find(g, w[2], K_TEXTURE);
    if (!a || !b) return "a texture of the copy is not alive";
    if (a == b || a->chain || b->chain || a->format != b->format || a->format >= F_BC1 || a->depth > 1 || b->depth > 1) return "these textures cannot be copied";
    return NULL;
}

// Looks at the whole frame without touching Direct3D. `constants` gets the bytes of its uniforms.
static const char *check(GGpu *g, const uint8_t *cmds, size_t n, const uint8_t *data, size_t data_n, uint32_t *constants, GraficaResult *r) {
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
        bool outside = w[0] == C_BEGIN || w[0] == C_COPY || w[0] == C_MIPS;
        if (outside && b.color) return "the pass before has not ended";
        if (!outside && !b.color) return "there is no pass";
        const char *bad = NULL;
        switch (w[0]) {
        case C_BEGIN: bad = check_begin(g, &b, w); break;
        case C_END: b.color = NULL; break;
        case C_VIEWPORT: if (MAX(w[1], w[2]) > MAX_SIDE || MAX(w[3], w[4]) > MAX_SIDE) bad = "the viewport is too large"; break;
        case C_SCISSOR:
            if ((uint64_t)w[1] + w[3] > b.color->width || (uint64_t)w[2] + w[4] > b.color->height) bad = "the scissor is outside of the target";
            break;
        case C_DRAW: case C_DRAW_INDEXED: bad = check_draw(g, &b, w, data, r); break;
        case C_COPY: bad = check_copy(g, w); break;
        case C_MIPS: {
            GTexture *t = find(g, w[1], K_TEXTURE);
            if (!t || t->chain || t->format >= F_DEPTH32F) bad = "the texture cannot have mipmaps";
            break;
        }
        default: bad = follow(g, &b, w, data_n);
        }
        if (bad) return bad;
        if (b.constants > 1u << 28) return "the frame has too much data";
    }
    *constants = b.constants;
    return b.color ? "the last pass has not ended" : NULL;
}

// Opens a buffer that is written again in every frame, with room for `n` bytes.
static uint8_t *open_buffer(GGpu *g, ID3D11Buffer **b, uint32_t *size, size_t n, UINT bind) {
    if (*size < n || !*b) {
        uint32_t now = 65536;
        while (now < n) now *= 2;
        RELEASE(*b);
        *size = 0;
        D3D11_BUFFER_DESC d = {.ByteWidth = now, .Usage = D3D11_USAGE_DYNAMIC, .BindFlags = bind, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
        if (FAILED(ID3D11Device5_CreateBuffer(g->device, &d, NULL, b))) return NULL;
        *size = now;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    return SUCCEEDED(ID3D11DeviceContext4_Map(g->ctx, (ID3D11Resource *)*b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)) ? m.pData : NULL;
}

// Copies the uniforms in the order of the commands, which is how `follow` numbers them.
static void put_constants(uint8_t *to, const uint8_t *cmds, size_t n, const uint8_t *data) {
    for (size_t at = 0; at < n;) {
        uint32_t w[4];
        memcpy(w, cmds + at, 4);
        if (w[0] == C_UNIFORMS) {
            memcpy(w, cmds + at, sizeof w);
            memcpy(to, data + w[2], w[3]);
            to += (w[3] + BLOCK - 1) / BLOCK * BLOCK;
        }
        at += 4 + 4 * (size_t)ARGUMENTS[w[0]];
    }
}

// What the context has, so that nothing is set twice.
typedef struct {
    GPipeline *pipe;
    ID3D11ShaderResourceView *textures[2][MAX_SLOTS];
    ID3D11SamplerState *samplers[2][MAX_SLOTS];
    Span uniforms[2], streams[2], indices;
} Encoded;

static bool same(const Span *a, const Span *b) { return a->is_set && a->buffer == b->buffer && a->offset == b->offset && a->length == b->length; }

static void encode_draw(GGpu *g, const Bound *b, Encoded *was, const uint32_t *w) {
    ID3D11DeviceContext4 *c = g->ctx;
    GPipeline *p = b->pipe;
    if (!p->is_armed || !w[2] || !w[4] || b->is_clipped) return;
    if (was->pipe != p) {
        ID3D11DeviceContext4_IASetInputLayout(c, p->input);
        ID3D11DeviceContext4_VSSetShader(c, p->vertex, NULL, 0);
        ID3D11DeviceContext4_PSSetShader(c, p->fragment, NULL, 0);
        ID3D11DeviceContext4_RSSetState(c, p->raster);
        ID3D11DeviceContext4_OMSetBlendState(c, p->blend, NULL, 0xFFFFFFFF);
        ID3D11DeviceContext4_OMSetDepthStencilState(c, p->depth, 0);
        // The stride goes with the buffer.
        was->streams[0].is_set = was->streams[1].is_set = false;
        was->pipe = p;
    }
    for (int s = 0; s < 2; s++) {
        if (p->uniforms[s] && !same(&was->uniforms[s], &b->uniforms[s])) {
            UINT first = (UINT)(b->uniforms[s].offset / 16), count = (UINT)((b->uniforms[s].length + BLOCK - 1) / BLOCK * BLOCK / 16);
            if (s) ID3D11DeviceContext4_PSSetConstantBuffers1(c, 0, 1, &g->constants, &first, &count);
            else ID3D11DeviceContext4_VSSetConstantBuffers1(c, 0, 1, &g->constants, &first, &count);
            was->uniforms[s] = b->uniforms[s];
        }
        for (uint32_t m = p->textures[s]; m; m &= m - 1) {
            int i = __builtin_ctz(m);
            bool cube = p->cubes[s] >> i & 1;
            GTexture *t = cube ? NULL : b->textures[s][i];
            ID3D11ShaderResourceView *view = t ? t->srv : cube ? g->white_cube : p->volumes[s] >> i & 1 ? g->same_color : g->white;
            if (was->textures[s][i] == view) continue;
            was->textures[s][i] = view;
            if (s) ID3D11DeviceContext4_PSSetShaderResources(c, i, 1, &view); else ID3D11DeviceContext4_VSSetShaderResources(c, i, 1, &view);
        }
        for (uint32_t m = p->samplers[s]; m; m &= m - 1) {
            int i = __builtin_ctz(m);
            ID3D11SamplerState *state = b->samplers[s][i] ? b->samplers[s][i]->state : g->plain;
            if (was->samplers[s][i] == state) continue;
            was->samplers[s][i] = state;
            if (s) ID3D11DeviceContext4_PSSetSamplers(c, i, 1, &state); else ID3D11DeviceContext4_VSSetSamplers(c, i, 1, &state);
        }
        if (p->stride[s] && !same(&was->streams[s], &b->streams[s])) {
            const Span *v = &b->streams[s];
            ID3D11Buffer *buffer = v->buffer ? v->buffer->buf : g->data;
            UINT stride = p->stride[s], offset = (UINT)v->offset;
            ID3D11DeviceContext4_IASetVertexBuffers(c, s, 1, &buffer, &stride, &offset);
            was->streams[s] = *v;
        }
    }
    if (w[0] == C_DRAW) { ID3D11DeviceContext4_DrawInstanced(c, w[2], w[4], w[1], w[3]); return; }
    if (!same(&was->indices, &b->indices)) {
        ID3D11DeviceContext4_IASetIndexBuffer(c, b->indices.buffer ? b->indices.buffer->buf : g->data, DXGI_FORMAT_R16_UINT, (UINT)b->indices.offset);
        was->indices = b->indices;
    }
    ID3D11DeviceContext4_DrawIndexedInstanced(c, w[2], w[4], w[1], (INT)w[3], 0);
}

// Whether the pass has somewhere to go: a window may take no more frames.
static bool encode_begin(GGpu *g, const Bound *b, const uint32_t *w) {
    ID3D11DeviceContext4 *c = g->ctx;
    GTexture *t = b->color, *d = b->depth;
    if (t->chain && !t->is_open) {
        if (WaitForSingleObject(t->turn, 1000) != WAIT_OBJECT_0) return false;
        t->is_open = true;
    }
    ID3D11DeviceContext4_OMSetRenderTargets(c, 1, &t->rtv, d ? d->dsv : NULL);
    if (w[2] == 1) {
        float color[4] = {number(w[3]), number(w[4]), number(w[5]), number(w[6])};
        ID3D11DeviceContext4_ClearRenderTargetView(c, t->rtv, color);
    } else if (w[2] == 2) ID3D11DeviceContext4_DiscardView(c, (ID3D11View *)t->rtv);
    if (d && w[8] == 1) ID3D11DeviceContext4_ClearDepthStencilView(c, d->dsv, D3D11_CLEAR_DEPTH, number(w[9]), 0);
    if (d && w[8] == 2) ID3D11DeviceContext4_DiscardView(c, (ID3D11View *)d->dsv);
    D3D11_VIEWPORT port = {0, 0, (float)t->width, (float)t->height, 0, 1};
    D3D11_RECT all = {0, 0, (LONG)t->width, (LONG)t->height};
    ID3D11DeviceContext4_RSSetViewports(c, 1, &port);
    ID3D11DeviceContext4_RSSetScissorRects(c, 1, &all);
    return true;
}

// Whether the pass after a copy leaves nothing of what was copied, so that the two can change places.
static bool is_drawn_over(const GTexture *from, const GTexture *to, const uint8_t *next, size_t n) {
    uint32_t w[3];
    if (n < sizeof w) return false;
    memcpy(w, next, sizeof w);
    return w[0] == C_BEGIN && w[1] == from->o.ident && w[2] && from->rtv && to->rtv && from->width == to->width && from->height == to->height && from->levels == 1 && to->levels == 1;
}

static void swap_images(GTexture *a, GTexture *b) {
    GTexture was = *a;
    a->tex = b->tex; a->srv = b->srv; a->rtv = b->rtv;
    b->tex = was.tex; b->srv = was.srv; b->rtv = was.rtv;
}

static void encode(GGpu *g, const uint8_t *cmds, size_t n, size_t data_n, GraficaResult *r) {
    ID3D11DeviceContext4 *c = g->ctx;
    Bound b = {0};
    Encoded was = {0};
    bool is_drawing = false, keeps_depth = true;
    ID3D11DeviceContext4_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (size_t at = 0; at < n;) {
        uint32_t w[MAX_WORDS];
        memcpy(w, cmds + at, 4);
        size_t bytes = 4 + 4 * (size_t)ARGUMENTS[w[0]];
        memcpy(w, cmds + at, bytes);
        at += bytes;
        switch (w[0]) {
        case C_BEGIN:
            check_begin(g, &b, w);
            // A texture that was read is taken out of its slot when it becomes a target.
            was = (Encoded){0};
            keeps_depth = w[10] != 0;
            is_drawing = encode_begin(g, &b, w);
            if (!is_drawing) r->presented = 0;
            break;
        case C_END:
            if (is_drawing && b.depth && !keeps_depth) ID3D11DeviceContext4_DiscardView(c, (ID3D11View *)b.depth->dsv);
            ID3D11DeviceContext4_OMSetRenderTargets(c, 0, NULL, NULL);
            is_drawing = false;
            break;
        case C_VIEWPORT: {
            D3D11_VIEWPORT port = {(float)w[1], (float)w[2], (float)w[3], (float)w[4], 0, 1};
            ID3D11DeviceContext4_RSSetViewports(c, 1, &port);
            break;
        }
        case C_SCISSOR: {
            b.is_clipped = !w[3] || !w[4];
            D3D11_RECT part = {(LONG)w[1], (LONG)w[2], (LONG)(w[1] + w[3]), (LONG)(w[2] + w[4])};
            ID3D11DeviceContext4_RSSetScissorRects(c, 1, &part);
            break;
        }
        case C_DRAW: case C_DRAW_INDEXED: if (is_drawing) encode_draw(g, &b, &was, w); break;
        case C_COPY: {
            GTexture *from = find(g, w[1], K_TEXTURE), *to = find(g, w[2], K_TEXTURE);
            if (is_drawn_over(from, to, cmds + at, n - at)) { swap_images(from, to); break; }
            D3D11_BOX part = {0, 0, 0, MIN(from->width, to->width), MIN(from->height, to->height), 1};
            // Depth is only copied whole.
            ID3D11DeviceContext4_CopySubresourceRegion(c, to->tex, 0, 0, 0, 0, from->tex, 0, from->format == F_DEPTH32F ? NULL : &part);
            break;
        }
        case C_MIPS: {
            GTexture *t = find(g, w[1], K_TEXTURE);
            if (t->has_mips) ID3D11DeviceContext4_GenerateMips(c, t->srv);
            break;
        }
        default: follow(g, &b, w, data_n);
        }
    }
}

// Waits for the oldest frame when two are on their way.
static void start(GGpu *g) {
    if (g->serial >= MAX_FRAMES) wait_for(g, g->serial + 1 - MAX_FRAMES);
    read_timers(g);
}

int32_t grafica_submit(uint64_t host, const uint8_t *cmds, size_t n, const uint8_t *data, size_t data_n, GraficaResult *r) {
    GGpu *g = G(host);
    *r = (GraficaResult){.presented = 1};
    if (is_lost(g)) return grafica_failed(g, "Windows reset the GPU");
    g->looks++;
    uint32_t constants = 0;
    const char *bad = check(g, cmds, n, data, data_n, &constants, r);
    if (bad) return grafica_failed(g, bad);
    start(g);
    if (data_n) {
        uint8_t *to = open_buffer(g, &g->data, &g->data_size, data_n, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER);
        if (!to) return grafica_failed(g, "not enough memory for the frame");
        memcpy(to, data, data_n);
        ID3D11DeviceContext4_Unmap(g->ctx, (ID3D11Resource *)g->data, 0);
    }
    if (constants) {
        uint8_t *to = open_buffer(g, &g->constants, &g->constants_size, constants, D3D11_BIND_CONSTANT_BUFFER);
        if (!to) return grafica_failed(g, "not enough memory for the frame");
        put_constants(to, cmds, n, data);
        ID3D11DeviceContext4_Unmap(g->ctx, (ID3D11Resource *)g->constants, 0);
    }
    GTimer *timer = start_timer(g);
    grafica_videos_show(g);
    encode(g, cmds, n, data_n, r);
    stop_timer(g, timer);
    bool shown = false;
    for (uint32_t i = 0; i < g->count; i++) {
        GTexture *t = (GTexture *)g->slots[i];
        if (!t || t->o.kind != K_TEXTURE || !t->is_open) continue;
        t->is_open = false;
        shown = true;
        if (t->layer->is_held) t->layer->is_due = true;
        else if (FAILED(IDXGISwapChain2_Present(t->chain, 1, 0))) r->presented = 0;
        else atomic_fetch_add(&t->layer->frames, 1);
    }
    // After the frame is shown, so that the driver wakes once for both.
    ID3D11DeviceContext4_Signal(g->ctx, g->fence, ++g->serial);
    if (!shown) ID3D11DeviceContext4_Flush(g->ctx);
    return 0;
}

// Rows of level 0 without padding, after everything submitted so far.
int32_t grafica_read(uint64_t host, uint32_t ident, uint8_t *out, size_t n) {
    GGpu *g = G(host);
    GTexture *t = find(g, ident, K_TEXTURE);
    if (!t || t->chain || t->format >= F_DEPTH32F) return grafica_failed(g, "the texture cannot be read back");
    uint64_t row = row_bytes(t->format, t->width);
    if (n != row * t->height * t->depth) return grafica_failed(g, "the buffer does not match the size of the texture");
    if (is_lost(g)) return grafica_failed(g, "Windows reset the GPU");
    ID3D11Resource *copy = NULL;
    HRESULT hr;
    if (t->depth > 1) {
        D3D11_TEXTURE3D_DESC d = {t->width, t->height, t->depth, 1, PIXELS[t->format], D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
        hr = ID3D11Device5_CreateTexture3D(g->device, &d, NULL, (ID3D11Texture3D **)&copy);
    } else {
        D3D11_TEXTURE2D_DESC d = {t->width, t->height, 1, 1, PIXELS[t->format], {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
        hr = ID3D11Device5_CreateTexture2D(g->device, &d, NULL, (ID3D11Texture2D **)&copy);
    }
    if (FAILED(hr)) return grafica_failed_with(g, "not enough memory to read a texture", hr);
    start(g);
    grafica_videos_show(g);
    if (t->tex) ID3D11DeviceContext4_CopySubresourceRegion(g->ctx, copy, 0, 0, 0, 0, t->tex, 0, NULL);
    ID3D11DeviceContext4_Signal(g->ctx, g->fence, ++g->serial);
    D3D11_MAPPED_SUBRESOURCE m;
    hr = ID3D11DeviceContext4_Map(g->ctx, copy, 0, D3D11_MAP_READ, 0, &m);
    if (SUCCEEDED(hr)) {
        for (uint32_t z = 0; z < t->depth; z++) for (uint32_t y = 0; y < t->height; y++)
            memcpy(out + (z * (uint64_t)t->height + y) * row, (uint8_t *)m.pData + z * (uint64_t)m.DepthPitch + y * (uint64_t)m.RowPitch, row);
        ID3D11DeviceContext4_Unmap(g->ctx, copy, 0);
    }
    RELEASE(copy);
    wait_for(g, g->serial);
    if (FAILED(hr)) { is_lost(g); return grafica_failed_with(g, "the texture cannot be read back", hr); }
    return 0;
}
