// Objects and tables shared by the C files of Windows, the counterpart of grafica.h. Blood knows
// objects by a number: the slot in the low 20 bits, and above it how many times the slot was reused.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define RELEASE(o) do { if (o) { IUnknown_Release((IUnknown *)(o)); (o) = NULL; } } while (0)

enum { MAX_SIDE = 16384, MAX_VOLUME_SIDE = 2048, MAX_SLOTS = 16, MAX_FRAMES = 2, MAX_MESSAGE = 16384 };

typedef enum { K_TEXTURE = 1, K_SAMPLER, K_BUFFER, K_PIPELINE, K_FONT, K_VIDEO } Kind;

// Same order as `Format` in textures.blood.
typedef enum { F_RGBA8, F_BGRA8, F_R8, F_RG8, F_RGBA16F, F_DEPTH32F, F_BC1, F_BC2, F_BC3, F_COUNT } Format;

typedef struct { uint32_t ident; Kind kind; } GObject;

// What `Gpu.attach_layer` takes: the address of one of these, which outlives the texture. Mirrors the
// struct of the same name in `system_win.h` of `app`.
typedef struct {
    IUnknown *content;                       // a swap chain for DirectComposition, or NULL
    _Atomic uint32_t frames;                 // presented so far
    // Whoever shows it presents the frames by itself, those of all displays together: the GPU wakes
    // once for all of them.
    bool is_held, is_due;
} GraficaLayer;

typedef struct { GObject o; ID3D11SamplerState *state; } GSampler;

typedef struct {
    GObject o;
    ID3D11Resource *tex;
    ID3D11ShaderResourceView *srv;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
    Format format;
    uint32_t width, height, depth, levels;   // more than one slice: a 3D texture
    bool is_target, has_mips;
    GSampler *sampler;                       // its own, for slots that get no other
    uint64_t counted;                        // bytes in the statistics
    // Of a texture that stands for a layer.
    GraficaLayer *layer;
    IDXGISwapChain2 *chain;
    HANDLE turn;                             // signalled when the chain takes another frame
    bool is_open;                            // drawn in the frame being encoded
} GTexture;

typedef struct {
    GObject o;
    ID3D11Buffer *buf;
    uint64_t length;
    int32_t max_index;                       // -1: not an index buffer
    uint8_t *indices;                        // a copy, to look at the ones that are drawn
} GBuffer;

typedef struct GShader GShader;
typedef struct GVideo GVideo;
typedef struct GFonts GFonts;

// The GPU time of a frame.
typedef struct { ID3D11Query *span, *from, *to; bool is_open; } GTimer;

typedef struct {
    ID3D11Device5 *device;
    ID3D11DeviceContext4 *ctx;
    char message[MAX_MESSAGE];               // why the last call failed
    // Slots.
    GObject **slots;
    uint16_t *reused;
    uint32_t count, capacity;
    uint32_t *vacant, vacant_count;
    // Frames.
    ID3D11Fence *fence;
    HANDLE event;
    uint64_t serial, looks;                  // frames sent, and frames looked at
    ID3D11Buffer *data, *constants;          // written again in every frame
    uint32_t data_size, constants_size;
    GTimer timers[MAX_FRAMES + 2];
    double gpu_last, gpu_total;
    // Shaders.
    PTP_POOL pool;
    TP_CALLBACK_ENVIRON env;
    SRWLOCK lock;
    CONDITION_VARIABLE changed;
    uint32_t compiling;                      // pipelines that wait or compile
    GShader *shaders;                        // of this load, so that a source is compiled once
    HMODULE compiler;
    // What slots nobody filled read.
    ID3D11ShaderResourceView *white, *white_cube, *same_color;
    ID3D11SamplerState *plain;
    GVideo *videos;
    GFonts *fonts;
    bool is_lost, has_fault;
    char fault[256];
    uint64_t faults;
} GGpu;

static inline GGpu *G(uint64_t host) { return (GGpu *)(uintptr_t)host; }

// The object, if the number is of this kind and still alive.
static inline void *find(GGpu *g, uint32_t ident, Kind kind) {
    uint32_t slot = ident & 0xFFFFF;
    if (!slot || slot > g->count) return NULL;
    GObject *o = g->slots[slot - 1];
    return o && o->ident == ident && o->kind == kind ? o : NULL;
}

int32_t grafica_failed(GGpu *g, const char *why);             // keeps the message and returns -1
int32_t grafica_failed_with(GGpu *g, const char *what, HRESULT hr);
uint32_t grafica_add(GGpu *g, void *object, Kind kind);       // 0 with a message when full
void grafica_drop(GGpu *g, uint32_t ident);                   // empties the slot and nothing else
void grafica_font_end(void *font);
void grafica_fonts_end(GGpu *g);
void grafica_videos_show(GGpu *g);
void grafica_videos_end(GGpu *g);
