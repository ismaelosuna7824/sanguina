// Pictures: the Windows Imaging Component decodes them. A still one ends in a layered window, whose
// pixels Windows keeps, so that this process is left with nothing: no GPU, no timer and no copy. An
// animated one goes frame by frame to a swap chain of its own size, which Windows scales.
#include "system_win.h"
#include <math.h>
#include <wincodec.h>

struct Picture {
    WCHAR path[2048];
    IWICImagingFactory *wic;
    uint32_t frames, orientation;
    uint32_t side, w, h;         // what was asked for
    float colors[11];
    bool has_colors;
    uint8_t *pixels;             // `w` x `h` in BGRA, while something needs them
    // An animated one.
    IWICBitmapDecoder *decoder;
    ID3D11Device *device;
    ID3D11DeviceContext *ctx;
    IDXGISwapChain1 *chain;
    uint32_t canvas_w, canvas_h, index;
    uint8_t *canvas, *kept;      // the frame, and the one to go back to
    RECT last;
    uint32_t disposal;
};

static Picture P;

static bool factory(void) {
    return P.wic || SUCCEEDED(S.CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&P.wic));
}

static uint32_t number(IWICMetadataQueryReader *m, const WCHAR *name, uint32_t usual) {
    PROPVARIANT v = {0};
    if (!m || FAILED(IWICMetadataQueryReader_GetMetadataByName(m, name, &v))) return usual;
    return v.vt == VT_UI2 ? v.uiVal : v.vt == VT_UI1 ? v.bVal : v.vt == VT_UI4 ? v.ulVal : usual;
}

static IWICBitmapDecoder *open_file(HRESULT *hr) {
    IWICBitmapDecoder *d = NULL;
    *hr = factory() ? IWICImagingFactory_CreateDecoderFromFilename(P.wic, P.path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d) : E_FAIL;
    return d;
}

// Tells the size of an image as shown and how many frames it has.
int32_t picture_open(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h, uint32_t *frames) {
    HRESULT hr;
    if (!fondo_text(path, n, P.path, 2048)) return E_UNREADABLE;
    for (WCHAR *c = P.path; *c; c++) if (*c == L'/') *c = L'\\';
    IWICBitmapDecoder *d = open_file(&hr);
    if (!d) return hr == WINCODEC_ERR_COMPONENTNOTFOUND || hr == WINCODEC_ERR_BADIMAGE || hr == WINCODEC_ERR_UNKNOWNIMAGEFORMAT ? E_BAD_IMAGE : E_UNREADABLE;
    IWICBitmapFrameDecode *first = NULL;
    IWICMetadataQueryReader *m = NULL;
    GUID kind = {0};
    P.frames = 1;
    IWICBitmapDecoder_GetContainerFormat(d, &kind);
    // The pages of other formats are not an animation.
    if (IsEqualGUID(&kind, &GUID_ContainerFormatGif)) IWICBitmapDecoder_GetFrameCount(d, &P.frames);
    *w = *h = 0;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(d, 0, &first))) {
        IWICBitmapFrameDecode_GetSize(first, w, h);
        IWICBitmapFrameDecode_GetMetadataQueryReader(first, &m);
        P.orientation = number(m, L"System.Photo.Orientation", 1);
        RELEASE(m);
    }
    if (P.frames > 1) {
        if (SUCCEEDED(IWICBitmapDecoder_GetMetadataQueryReader(d, &m))) {
            *w = MAX(number(m, L"/logscrdesc/Width", *w), 1);
            *h = MAX(number(m, L"/logscrdesc/Height", *h), 1);
        }
        RELEASE(m);
        P.canvas_w = *w;
        P.canvas_h = *h;
        P.decoder = d;
        IWICBitmapDecoder_AddRef(d);
    } else if (P.orientation >= 5) { uint32_t t = *w; *w = *h; *h = t; }
    *frames = P.frames;
    RELEASE(first);
    RELEASE(d);
    return *w && *h ? 0 : E_BAD_IMAGE;
}

void picture_colors(const float *m, size_t n) {
    P.has_colors = n == 11;
    if (P.has_colors) memcpy(P.colors, m, sizeof P.colors);
}

// Applies the user's colors to sRGB pixels.
static void grade(uint8_t *px, size_t count, const float *m) {
    float curve[256];
    for (int i = 0; i < 256; i++) curve[i] = powf((float)i / 255, m[0]) * 255;
    for (uint8_t *p = px, *end = px + count * 4; p < end; p += 4) {
        float r = curve[p[2]], g = curve[p[1]], b = curve[p[0]];
        for (int i = 0; i < 3; i++)
            p[2 - i] = (uint8_t)fminf(fmaxf(m[1 + 3 * i] * r + m[2 + 3 * i] * g + m[3 + 3 * i] * b + m[10] * 255, 0), 255);
    }
}

// Decodes the image with its longer side at `side`, over black, and keeps the pixels around its center.
static bool decode(void) {
    static const WICBitmapTransformOptions TURNS[] = {WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
        WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate90, WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate270};
    if (P.pixels) return true;
    HRESULT hr;
    IWICBitmapDecoder *d = open_file(&hr);
    IWICBitmapFrameDecode *first = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICBitmapFlipRotator *turned = NULL;
    IWICFormatConverter *plain = NULL;
    IWICBitmap *whole = NULL;
    uint32_t w = 0, h = 0;
    if (d) hr = IWICBitmapDecoder_GetFrame(d, 0, &first);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameDecode_GetSize(first, &w, &h);
    if (SUCCEEDED(hr) && w && h) {
        double k = (double)P.side / MAX(w, h);
        w = MAX((uint32_t)lround(w * k), 1);
        h = MAX((uint32_t)lround(h * k), 1);
    }
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateBitmapScaler(P.wic, &scaler);
    if (SUCCEEDED(hr)) hr = IWICBitmapScaler_Initialize(scaler, (IWICBitmapSource *)first, w, h, WICBitmapInterpolationModeFant);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateFormatConverter(P.wic, &plain);
    if (SUCCEEDED(hr)) hr = IWICFormatConverter_Initialize(plain, (IWICBitmapSource *)scaler, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom);
    IWICBitmapSource *last = (IWICBitmapSource *)plain;
    if (SUCCEEDED(hr) && P.orientation > 1 && P.orientation <= 8) {
        // Turning asks for the pixels in another order, which would decode the file many times.
        hr = IWICImagingFactory_CreateBitmapFromSource(P.wic, last, WICBitmapCacheOnLoad, &whole);
        if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateBitmapFlipRotator(P.wic, &turned);
        if (SUCCEEDED(hr)) hr = IWICBitmapFlipRotator_Initialize(turned, (IWICBitmapSource *)whole, TURNS[P.orientation]);
        last = (IWICBitmapSource *)turned;
        if (P.orientation >= 5) { uint32_t t = w; w = h; h = t; }
    }
    size_t row = (size_t)P.w * 4;
    uint8_t *out = SUCCEEDED(hr) ? calloc(P.h, row) : NULL;
    if (out) {
        // What is not in the picture stays black.
        uint32_t cw = MIN(P.w, w), ch = MIN(P.h, h);
        WICRect part = {(INT)(w - cw) / 2, (INT)(h - ch) / 2, (INT)cw, (INT)ch};
        uint8_t *to = out + (size_t)((P.h - ch) / 2) * row + (size_t)((P.w - cw) / 2) * 4;
        hr = IWICBitmapSource_CopyPixels(last, &part, (UINT)row, (UINT)(row * P.h - (size_t)(to - out)), to);
        if (FAILED(hr)) { free(out); out = NULL; }
    }
    if (out && P.has_colors) grade(out, (size_t)P.w * P.h, P.colors);
    P.pixels = out;
    RELEASE(turned); RELEASE(whole); RELEASE(plain); RELEASE(scaler); RELEASE(first); RELEASE(d);
    return out != NULL;
}

void picture_let_go(void) {
    free(P.pixels);
    P.pixels = NULL;
    // The decoders go too.
    if (P.frames < 2) RELEASE(P.wic);
}

// ---- layered windows ---------------------------------------------------------------------------

typedef struct { HDC dc; HBITMAP bitmap; HGDIOBJ old; uint8_t *bits; } Sheet;

static bool sheet_open(Sheet *s, uint32_t w, uint32_t h) {
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = (LONG)w, .biHeight = -(LONG)h, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    *s = (Sheet){.dc = S.CreateCompatibleDC(NULL)};
    if (s->dc) s->bitmap = S.CreateDIBSection(s->dc, &info, DIB_RGB_COLORS, (void **)&s->bits, NULL, 0);
    if (s->bitmap) s->old = S.SelectObject(s->dc, s->bitmap);
    return s->bitmap != NULL;
}

// Gives the pixels to the window, and frees them here.
static bool sheet_give(Sheet *s, HWND window, uint32_t w, uint32_t h) {
    SIZE size = {(LONG)w, (LONG)h};
    POINT from = {0, 0};
    bool ok = s->bitmap && S.UpdateLayeredWindow(window, NULL, NULL, &size, s->dc, &from, 0, NULL, ULW_OPAQUE);
    if (s->bitmap) { S.SelectObject(s->dc, s->old); S.DeleteObject(s->bitmap); }
    if (s->dc) S.DeleteDC(s->dc);
    return ok;
}

bool layer_paint(HWND window, const uint8_t *bgra, uint32_t w, uint32_t h) {
    Sheet s;
    if (sheet_open(&s, w, h)) memcpy(s.bits, bgra, (size_t)w * h * 4);
    return sheet_give(&s, window, w, h);
}

// Puts the picture at its place in a window of `w` x `h` pixels, black around it.
bool picture_paint(HWND window, uint32_t w, uint32_t h, const Place *p) {
    Sheet s;
    if (!P.w || !decode()) return false;
    if (!sheet_open(&s, w, h)) return sheet_give(&s, window, w, h);
    int32_t from_x = MAX(p->x, 0), to_x = MIN(p->x + (int32_t)p->w, (int32_t)w), from_y = MAX(p->y, 0), to_y = MIN(p->y + (int32_t)p->h, (int32_t)h);
    bool as_is = p->w == P.w && p->h == P.h;
    double kx = (double)P.w / p->w, ky = (double)P.h / p->h;
    for (int32_t y = from_y; y < to_y; y++) {
        int32_t line = y - p->y;
        if (p->flip_y) line = (int32_t)p->h - 1 - line;
        uint8_t *to = s.bits + ((size_t)y * w + (size_t)from_x) * 4;
        if (as_is && !p->flip_x) { memcpy(to, P.pixels + ((size_t)line * P.w + (size_t)(from_x - p->x)) * 4, (size_t)(to_x - from_x) * 4); continue; }
        double v = fmin(fmax((line + 0.5) * ky - 0.5, 0), P.h - 1);
        uint32_t y0 = (uint32_t)v, y1 = MIN(y0 + 1, P.h - 1), fy = (uint32_t)((v - y0) * 256);
        const uint8_t *a = P.pixels + (size_t)y0 * P.w * 4, *b = P.pixels + (size_t)y1 * P.w * 4;
        for (int32_t x = from_x; x < to_x; x++, to += 4) {
            int32_t column = p->flip_x ? (int32_t)p->w - 1 - (x - p->x) : x - p->x;
            double u = fmin(fmax((column + 0.5) * kx - 0.5, 0), P.w - 1);
            uint32_t x0 = (uint32_t)u, x1 = MIN(x0 + 1, P.w - 1), fx = (uint32_t)((u - x0) * 256);
            for (int i = 0; i < 3; i++) {
                uint32_t top = a[x0 * 4 + i] * (256 - fx) + a[x1 * 4 + i] * fx, low = b[x0 * 4 + i] * (256 - fx) + b[x1 * 4 + i] * fx;
                to[i] = (uint8_t)((top * (256 - fy) + low * fy) >> 16);
            }
        }
    }
    return sheet_give(&s, window, w, h);
}

// ---- animated images ---------------------------------------------------------------------------

IDXGISwapChain1 *new_chain(ID3D11Device *device, uint32_t w, uint32_t h) {
    IDXGIDevice1 *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    IDXGISwapChain1 *out = NULL;
    HRESULT hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice1, (void **)&dxgi);
    if (SUCCEEDED(hr)) hr = IDXGIDevice1_GetAdapter(dxgi, &adapter);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    DXGI_SWAP_CHAIN_DESC1 d = {.Width = w, .Height = h, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, .AlphaMode = DXGI_ALPHA_MODE_IGNORE};
    if (SUCCEEDED(hr)) hr = IDXGIFactory2_CreateSwapChainForComposition(factory, (IUnknown *)device, &d, NULL, &out);
    RELEASE(factory); RELEASE(adapter); RELEASE(dxgi);
    return out;
}

ID3D11Device *picture_device(void) { return P.device; }

static bool open_chain(void) {
    if (P.chain) return true;
    HMODULE m = fondo_library(L"d3d11.dll");
    PFN_D3D11_CREATE_DEVICE create = m ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(m, "D3D11CreateDevice") : NULL;
    HRESULT hr = create ? create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED, NULL, 0, D3D11_SDK_VERSION, &P.device, NULL, &P.ctx) : E_FAIL;
    if (FAILED(hr) && create) hr = create(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED, NULL, 0, D3D11_SDK_VERSION, &P.device, NULL, &P.ctx);
    if (SUCCEEDED(hr)) P.chain = new_chain(P.device, P.canvas_w, P.canvas_h);
    return P.chain != NULL;
}

static void present(void) {
    ID3D11Texture2D *back = NULL;
    if (FAILED(IDXGISwapChain1_GetBuffer(P.chain, 0, &IID_ID3D11Texture2D, (void **)&back))) return;
    ID3D11DeviceContext_UpdateSubresource(P.ctx, (ID3D11Resource *)back, 0, NULL, P.canvas, P.canvas_w * 4, 0);
    RELEASE(back);
    IDXGISwapChain1_Present(P.chain, 1, 0);
}

// Puts frame `P.index` over what the one before left, and tells how long it lasts. Very short ones mean
// "as usual", as in browsers.
static double next_frame(void) {
    size_t row = (size_t)P.canvas_w * 4;
    if (!P.index) memset(P.canvas, 0, row * P.canvas_h);
    else if (P.disposal == 2) for (LONG y = P.last.top; y < P.last.bottom; y++) memset(P.canvas + (size_t)y * row + (size_t)P.last.left * 4, 0, (size_t)(P.last.right - P.last.left) * 4);
    else if (P.disposal == 3 && P.kept) memcpy(P.canvas, P.kept, row * P.canvas_h);
    IWICBitmapFrameDecode *frame = NULL;
    IWICMetadataQueryReader *m = NULL;
    IWICFormatConverter *plain = NULL;
    double seconds = 0.1;
    uint32_t w = 0, h = 0;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(P.decoder, P.index, &frame)) && SUCCEEDED(IWICBitmapFrameDecode_GetSize(frame, &w, &h))) {
        IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &m);
        uint32_t left = number(m, L"/imgdesc/Left", 0), top = number(m, L"/imgdesc/Top", 0), delay = number(m, L"/grctlext/Delay", 0);
        P.disposal = number(m, L"/grctlext/Disposal", 0);
        if (delay > 1) seconds = delay / 100.0;
        P.last = (RECT){(LONG)MIN(left, P.canvas_w), (LONG)MIN(top, P.canvas_h), (LONG)MIN((uint64_t)left + w, P.canvas_w), (LONG)MIN((uint64_t)top + h, P.canvas_h)};
        if (P.disposal == 3) {
            if (!P.kept) P.kept = malloc(row * P.canvas_h);
            if (P.kept) memcpy(P.kept, P.canvas, row * P.canvas_h);
        }
        uint8_t *px = (uint64_t)w * h <= 1u << 28 ? malloc((size_t)w * h * 4) : NULL;
        if (px && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(P.wic, &plain)) &&
            SUCCEEDED(IWICFormatConverter_Initialize(plain, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(IWICFormatConverter_CopyPixels(plain, NULL, w * 4, w * h * 4, px))) {
            for (LONG y = P.last.top; y < P.last.bottom; y++) for (LONG x = P.last.left; x < P.last.right; x++) {
                const uint8_t *from = px + ((size_t)(y - (LONG)top) * w + (size_t)(x - (LONG)left)) * 4;
                if (from[3]) memcpy(P.canvas + (size_t)y * row + (size_t)x * 4, from, 4);
            }
        }
        free(px);
    }
    RELEASE(plain); RELEASE(m); RELEASE(frame);
    P.index = (P.index + 1) % P.frames;
    return seconds;
}

bool picture_moves(void) { return P.frames > 1; }

IUnknown *picture_content(uint32_t *w, uint32_t *h) {
    if (!P.chain) return NULL;
    *w = P.canvas_w;
    *h = P.canvas_h;
    return (IUnknown *)P.chain;
}

double picture_next(void) {
    double seconds = next_frame();
    present();
    return seconds;
}

int32_t picture_show(uint32_t side, uint32_t w, uint32_t h) {
    if (P.frames > 1) {
        // Its colors are an effect of its visual.
        if (P.chain) return 0;
        P.canvas = calloc(P.canvas_h, (size_t)P.canvas_w * 4);
        if (!P.canvas || !open_chain()) return E_BAD_IMAGE;
        picture_next();
        P.index = 0;
        return 0;
    }
    free(P.pixels);
    P.pixels = NULL;
    P.side = side; P.w = w; P.h = h;
    return decode() ? 0 : E_BAD_IMAGE;
}
