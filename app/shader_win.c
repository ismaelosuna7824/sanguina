// Shaders of the user: one draw per display into a swap chain with the pixels of the picture that the
// display shows, which Windows scales. The HLSL comes from Blood.
#include "system_win.h"
#include <d3dcompiler.h>

enum { MAX_CANVASES = 16, TIMERS = 4 };

typedef struct { uint32_t ident, w, h, x, y, cw, ch; IDXGISwapChain1 *chain; ID3D11RenderTargetView *view; bool is_due; } Canvas;
typedef struct { ID3D11Query *span, *from, *to; bool is_open; } Timer;

static struct {
    ID3D11Device *device;
    ID3D11DeviceContext *ctx;
    ID3D11VertexShader *vertex;
    ID3D11PixelShader *fragment;
    ID3D11Buffer *blocks[3];     // the frame, the parameters, and where the canvas is in the picture
    UINT params_size;
    Canvas all[MAX_CANVASES];
    uint32_t count;
    Timer timers[TIMERS];
    double seconds;
    uint64_t frames;
} D;

static void drop_canvas(Canvas *c) { RELEASE(c->view); RELEASE(c->chain); c->is_due = false; }

void shader_close(void) {
    for (uint32_t i = 0; i < D.count; i++) drop_canvas(&D.all[i]);
    for (int i = 0; i < 3; i++) RELEASE(D.blocks[i]);
    for (int i = 0; i < TIMERS; i++) { RELEASE(D.timers[i].span); RELEASE(D.timers[i].from); RELEASE(D.timers[i].to); D.timers[i].is_open = false; }
    if (D.ctx) { ID3D11DeviceContext_ClearState(D.ctx); ID3D11DeviceContext_Flush(D.ctx); }
    RELEASE(D.fragment); RELEASE(D.vertex); RELEASE(D.ctx); RELEASE(D.device);
}

static ID3D11Buffer *new_block(UINT n) {
    D3D11_BUFFER_DESC d = {.ByteWidth = (n + 15) & ~15u, .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    ID3D11Buffer *b = NULL;
    ID3D11Device_CreateBuffer(D.device, &d, NULL, &b);
    return b;
}

int32_t shader_open(const uint8_t *text, size_t n, uint8_t *log, size_t cap) {
    HMODULE d3d = fondo_library(L"d3d11.dll"), m = fondo_library(L"d3dcompiler_47.dll");
    PFN_D3D11_CREATE_DEVICE create = d3d ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(d3d, "D3D11CreateDevice") : NULL;
    pD3DCompile compiler = m ? (pD3DCompile)(void *)GetProcAddress(m, "D3DCompile") : NULL;
    if (!create || !compiler) return E_NO_GPU;
    // Without the threads that the driver would open: a frame is one draw.
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
    HRESULT hr = create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, NULL, 0, D3D11_SDK_VERSION, &D.device, NULL, &D.ctx);
    if (FAILED(hr)) hr = create(NULL, D3D_DRIVER_TYPE_WARP, NULL, flags, NULL, 0, D3D11_SDK_VERSION, &D.device, NULL, &D.ctx);
    if (FAILED(hr)) return E_NO_GPU;
    ID3DBlob *code[2] = {NULL}, *why = NULL;
    // The numbers have to be the ones of the reference: no shortcut may drop a test for infinity.
    hr = compiler(text, n, "shader", NULL, NULL, "shader_vs", "vs_5_0", D3DCOMPILE_IEEE_STRICTNESS, 0, &code[0], &why);
    if (SUCCEEDED(hr)) { RELEASE(why); hr = compiler(text, n, "shader", NULL, NULL, "shader_fs", "ps_5_0", D3DCOMPILE_IEEE_STRICTNESS, 0, &code[1], &why); }
    if (FAILED(hr)) snprintf((char *)log, cap, "%.*s", why ? (int)MIN(ID3D10Blob_GetBufferSize(why), cap - 1) : 0, why ? (const char *)ID3D10Blob_GetBufferPointer(why) : "");
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateVertexShader(D.device, ID3D10Blob_GetBufferPointer(code[0]), ID3D10Blob_GetBufferSize(code[0]), NULL, &D.vertex);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(D.device, ID3D10Blob_GetBufferPointer(code[1]), ID3D10Blob_GetBufferSize(code[1]), NULL, &D.fragment);
    RELEASE(why); RELEASE(code[1]); RELEASE(code[0]);
    FreeLibrary(m);
    D.blocks[0] = SUCCEEDED(hr) ? new_block(32) : NULL;
    D.blocks[2] = SUCCEEDED(hr) ? new_block(16) : NULL;
    D.params_size = 0;
    if (SUCCEEDED(hr) && D.blocks[0] && D.blocks[2]) return 0;
    shader_close();
    return E_SHADER;
}

static Canvas *canvas(uint32_t ident) {
    for (uint32_t i = 0; i < D.count; i++) if (D.all[i].ident == ident) return &D.all[i];
    return NULL;
}

// The picture has `w` x `h` pixels, and the display shows the ones of a rectangle of it.
void shader_size(uint32_t ident, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t cw, uint32_t ch) {
    Canvas *c = canvas(ident);
    if (!c) {
        if (D.count == MAX_CANVASES) return;
        c = &D.all[D.count++];
        *c = (Canvas){.ident = ident};
    }
    cw = MAX(MIN(cw, w - MIN(x, w - 1)), 1);
    ch = MAX(MIN(ch, h - MIN(y, h - 1)), 1);
    if (c->cw != cw || c->ch != ch) drop_canvas(c);
    c->w = w; c->h = h; c->x = MIN(x, w - 1); c->y = MIN(y, h - 1); c->cw = cw; c->ch = ch;
}

void shader_forget(uint32_t ident) {
    Canvas *c = canvas(ident);
    if (!c) return;
    drop_canvas(c);
    *c = D.all[--D.count];
}

// The part that the canvas has, in pixels of the whole picture.
bool shader_part(uint32_t ident, uint32_t *w, uint32_t *h, RECT *part) {
    const Canvas *c = canvas(ident);
    if (!c || !c->chain) return false;
    *w = c->w;
    *h = c->h;
    *part = (RECT){(LONG)c->x, (LONG)c->y, (LONG)(c->x + c->cw), (LONG)(c->y + c->ch)};
    return true;
}

IUnknown *shader_content(uint32_t ident) { const Canvas *c = canvas(ident); return c ? (IUnknown *)c->chain : NULL; }

static Timer *start_timer(void) {
    Timer *found = NULL;
    for (int i = 0; i < TIMERS; i++) {
        Timer *t = &D.timers[i];
        if (t->is_open) {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT span;
            UINT64 from, to;
            if (ID3D11DeviceContext_GetData(D.ctx, (ID3D11Asynchronous *)t->span, &span, sizeof span, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            t->is_open = false;
            if (ID3D11DeviceContext_GetData(D.ctx, (ID3D11Asynchronous *)t->from, &from, sizeof from, 0) == S_OK && ID3D11DeviceContext_GetData(D.ctx, (ID3D11Asynchronous *)t->to, &to, sizeof to, 0) == S_OK && !span.Disjoint && span.Frequency) {
                D.seconds += (double)(to - from) / (double)span.Frequency;
                D.frames++;
            }
        }
        if (!t->span) {
            D3D11_QUERY_DESC span = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, stamp = {D3D11_QUERY_TIMESTAMP, 0};
            ID3D11Device_CreateQuery(D.device, &span, &t->span);
            ID3D11Device_CreateQuery(D.device, &stamp, &t->from);
            ID3D11Device_CreateQuery(D.device, &stamp, &t->to);
        }
        if (t->span && t->from && t->to) found = t;
    }
    if (found) {
        ID3D11DeviceContext_Begin(D.ctx, (ID3D11Asynchronous *)found->span);
        ID3D11DeviceContext_End(D.ctx, (ID3D11Asynchronous *)found->from);
    }
    return found;
}

bool shader_draw(uint32_t ident, const uint8_t *frame, size_t nf, const uint8_t *params, size_t np) {
    Canvas *c = canvas(ident);
    if (!c || !D.device || nf != 32) return false;
    if (!c->chain && (c->chain = new_chain(D.device, c->cw, c->ch))) {
        ID3D11Texture2D *back = NULL;
        if (SUCCEEDED(IDXGISwapChain1_GetBuffer(c->chain, 0, &IID_ID3D11Texture2D, (void **)&back))) ID3D11Device_CreateRenderTargetView(D.device, (ID3D11Resource *)back, NULL, &c->view);
        RELEASE(back);
    }
    if (!c->view) return false;
    if (np && np > D.params_size) {
        RELEASE(D.blocks[1]);
        D.params_size = (UINT)(np + 15) & ~15u;
        D.blocks[1] = new_block(D.params_size);
    }
    float cut[4] = {(float)c->x, (float)c->y};
    ID3D11DeviceContext_UpdateSubresource(D.ctx, (ID3D11Resource *)D.blocks[0], 0, NULL, frame, 0, 0);
    ID3D11DeviceContext_UpdateSubresource(D.ctx, (ID3D11Resource *)D.blocks[2], 0, NULL, cut, 0, 0);
    if (np && D.blocks[1]) {
        uint8_t *whole = calloc(1, D.params_size);
        if (whole) { memcpy(whole, params, np); ID3D11DeviceContext_UpdateSubresource(D.ctx, (ID3D11Resource *)D.blocks[1], 0, NULL, whole, 0, 0); }
        free(whole);
    }
    Timer *t = start_timer();
    D3D11_VIEWPORT port = {0, 0, (float)c->cw, (float)c->ch, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(D.ctx, 1, &c->view, NULL);
    ID3D11DeviceContext_RSSetViewports(D.ctx, 1, &port);
    ID3D11DeviceContext_IASetPrimitiveTopology(D.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(D.ctx, D.vertex, NULL, 0);
    ID3D11DeviceContext_PSSetShader(D.ctx, D.fragment, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(D.ctx, 0, 3, D.blocks);
    ID3D11DeviceContext_Draw(D.ctx, 3, 0);
    if (t) {
        ID3D11DeviceContext_End(D.ctx, (ID3D11Asynchronous *)t->to);
        ID3D11DeviceContext_End(D.ctx, (ID3D11Asynchronous *)t->span);
        t->is_open = true;
    }
    c->is_due = true;
    return true;
}

// Shows what was drawn on every display at once.
void shader_present(void) {
    for (uint32_t i = 0; i < D.count; i++) if (D.all[i].is_due) { D.all[i].is_due = false; IDXGISwapChain1_Present(D.all[i].chain, 1, 0); }
}

void shader_stats(double *seconds, uint64_t *frames) { *seconds = D.seconds; *frames = D.frames; }
