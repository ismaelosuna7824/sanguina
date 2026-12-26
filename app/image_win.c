// Pictures: the Windows Imaging Component decodes them. A still one ends in a layered window, whose
// pixels Windows keeps, so that this process is left with nothing: no GPU, no timer and no copy. An
// animated one goes frame by frame to a swap chain of its own size, which Windows scales.
#include "system_win.h"
#include <math.h>
#include <wincodec.h>

// Where a frame of an animation goes, and what becomes of it afterwards, with the numbers of GIF: 2 leaves
// its place empty, 3 brings back what was there.
typedef struct { uint32_t x, y, w, h, disposal; bool is_over; double seconds; } Step;

// A frame of an animated PNG: its control chunk and the first chunk of its data.
typedef struct { const uint8_t *control, *data; } Part;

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
    GUID kind;
    uint32_t canvas_w, canvas_h, index;
    uint8_t *canvas, *kept;      // the frame, and the one to go back to
    RECT last;
    uint32_t disposal;
    // Of an animated PNG, whose frames Windows does not see: the file, and where they are.
    const uint8_t *file, *file_end;
    Part *parts;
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

static uint32_t big(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// The chunk after one, or NULL at the end. A chunk is its length, four letters, its data and a checksum.
static const uint8_t *chunk_after(const uint8_t *c) {
    c += (size_t)big(c) + 12;
    return c + 12 <= P.file_end && c + (size_t)big(c) + 12 <= P.file_end ? c : NULL;
}

static bool is_chunk(const uint8_t *c, const char *name) { return !memcmp(c + 4, name, 4); }

// Looks for the frames of an animated PNG, and leaves the file open if there are several.
static void find_parts(void) {
    HANDLE f = CreateFileW(P.path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size = {0};
    HANDLE map = f != INVALID_HANDLE_VALUE && GetFileSizeEx(f, &size) && size.QuadPart > 45 ? CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL) : NULL;
    P.file = map ? MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0) : NULL;
    if (map) CloseHandle(map);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!P.file) return;
    P.file_end = P.file + size.QuadPart;
    uint32_t count = 0, most = 0;
    for (const uint8_t *c = P.file + 8; c && !P.parts; c = chunk_after(c)) {
        if (is_chunk(c, "IDAT")) break;
        if (is_chunk(c, "acTL") && big(c) == 8 && (most = big(c + 8)) > 1 && most < 100000) P.parts = calloc(most, sizeof *P.parts);
    }
    uint32_t w = big(P.file + 16), h = big(P.file + 20);
    for (const uint8_t *c = P.file + 8, *control = NULL; c && P.parts && count < most; c = chunk_after(c)) {
        if (is_chunk(c, "fcTL") && big(c) == 26) {
            uint64_t right = (uint64_t)big(c + 12) + big(c + 20), low = (uint64_t)big(c + 16) + big(c + 24);
            control = big(c + 12) && big(c + 16) && right <= w && low <= h ? c + 8 : NULL;
        } else if (control && (is_chunk(c, "IDAT") || is_chunk(c, "fdAT"))) {
            P.parts[count++] = (Part){control, c};
            control = NULL;
        }
    }
    if (count > 1) { P.frames = count; return; }
    free(P.parts);
    P.parts = NULL;
    UnmapViewOfFile(P.file);
    P.file = NULL;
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
    if (IsEqualGUID(&kind, &GUID_ContainerFormatGif) || IsEqualGUID(&kind, &GUID_ContainerFormatWebp)) IWICBitmapDecoder_GetFrameCount(d, &P.frames);
    if (IsEqualGUID(&kind, &GUID_ContainerFormatPng)) find_parts();
    P.kind = kind;
    *w = *h = 0;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(d, 0, &first))) {
        IWICBitmapFrameDecode_GetSize(first, w, h);
        IWICBitmapFrameDecode_GetMetadataQueryReader(first, &m);
        P.orientation = number(m, L"System.Photo.Orientation", 1);
        RELEASE(m);
    }
    if (P.frames > 1) {
        if (IsEqualGUID(&kind, &GUID_ContainerFormatGif) && SUCCEEDED(IWICBitmapDecoder_GetMetadataQueryReader(d, &m))) {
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

// Puts `pw` x `ph` pixels at a place in a window of `w` x `h` pixels, black around it.
static bool paint(HWND window, uint32_t w, uint32_t h, const uint8_t *px, uint32_t pw, uint32_t ph, const Place *p) {
    Sheet s;
    if (!sheet_open(&s, w, h)) return sheet_give(&s, window, w, h);
    int32_t from_x = MAX(p->x, 0), to_x = MIN(p->x + (int32_t)p->w, (int32_t)w), from_y = MAX(p->y, 0), to_y = MIN(p->y + (int32_t)p->h, (int32_t)h);
    bool as_is = p->w == pw && p->h == ph;
    double kx = (double)pw / p->w, ky = (double)ph / p->h;
    for (int32_t y = from_y; y < to_y; y++) {
        int32_t line = y - p->y;
        if (p->flip_y) line = (int32_t)p->h - 1 - line;
        uint8_t *to = s.bits + ((size_t)y * w + (size_t)from_x) * 4;
        if (as_is && !p->flip_x) { memcpy(to, px + ((size_t)line * pw + (size_t)(from_x - p->x)) * 4, (size_t)(to_x - from_x) * 4); continue; }
        double v = fmin(fmax((line + 0.5) * ky - 0.5, 0), ph - 1);
        uint32_t y0 = (uint32_t)v, y1 = MIN(y0 + 1, ph - 1), fy = (uint32_t)((v - y0) * 256);
        const uint8_t *a = px + (size_t)y0 * pw * 4, *b = px + (size_t)y1 * pw * 4;
        for (int32_t x = from_x; x < to_x; x++, to += 4) {
            int32_t column = p->flip_x ? (int32_t)p->w - 1 - (x - p->x) : x - p->x;
            double u = fmin(fmax((column + 0.5) * kx - 0.5, 0), pw - 1);
            uint32_t x0 = (uint32_t)u, x1 = MIN(x0 + 1, pw - 1), fx = (uint32_t)((u - x0) * 256);
            for (int i = 0; i < 3; i++) {
                uint32_t top = a[x0 * 4 + i] * (256 - fx) + a[x1 * 4 + i] * fx, low = b[x0 * 4 + i] * (256 - fx) + b[x1 * 4 + i] * fx;
                to[i] = (uint8_t)((top * (256 - fy) + low * fy) >> 16);
            }
        }
    }
    return sheet_give(&s, window, w, h);
}

bool picture_paint(HWND window, uint32_t w, uint32_t h, const Place *p) {
    return P.w && decode() && paint(window, w, h, P.pixels, P.w, P.h, p);
}

bool layer_paint(HWND window, uint32_t w, uint32_t h, uint8_t *px, uint32_t pw, uint32_t ph, const Place *p) {
    if (P.has_colors) grade(px, (size_t)pw * ph, P.colors);
    return paint(window, w, h, px, pw, ph, p);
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

// A chunk of a PNG with its checksum.
static uint8_t *put_chunk(uint8_t *to, const char *name, const uint8_t *data, uint32_t n) {
    uint32_t sum = 0xFFFFFFFF;
    for (int i = 0; i < 4; i++) *to++ = (uint8_t)(n >> (24 - 8 * i));
    memcpy(to, name, 4);
    memcpy(to + 4, data, n);
    for (uint32_t i = 0; i < n + 4; i++) {
        sum ^= *to++;
        for (int k = 0; k < 8; k++) sum = sum >> 1 ^ (0xEDB88320 & (0 - (sum & 1)));
    }
    for (int i = 0; i < 4; i++) *to++ = (uint8_t)(~sum >> (24 - 8 * i));
    return to;
}

// A frame of an animated PNG as a PNG of its own: the header with its size, the chunks that say what the
// colors mean, and its data under the name that it has in a still one.
static IWICBitmapSource *png_frame(const Part *part, Step *s) {
    static uint8_t *made;        // the last one, which its decoder reads
    const uint8_t *f = part->control;
    uint32_t num = (uint32_t)f[20] << 8 | f[21], den = (uint32_t)f[22] << 8 | f[23];
    *s = (Step){.w = big(f + 4), .h = big(f + 8), .x = big(f + 12), .y = big(f + 16), .seconds = (double)num / (den ? den : 100), .disposal = f[24] == 1 ? 2 : f[24] == 2 ? 3 : 0, .is_over = f[25] == 1};
    size_t room = 57;
    for (const uint8_t *c = chunk_after(P.file + 8); c && !is_chunk(c, "IDAT"); c = chunk_after(c)) room += (size_t)big(c) + 12;
    for (const uint8_t *c = part->data; c && !is_chunk(c, "fcTL"); c = chunk_after(c)) room += (size_t)big(c) + 12;
    free(made);
    if (!(made = malloc(room))) return NULL;
    uint8_t header[13], *to = made + 8;
    memcpy(made, P.file, 8);
    memcpy(header, f + 4, 8);
    memcpy(header + 8, P.file + 24, 5);
    to = put_chunk(to, "IHDR", header, 13);
    for (const uint8_t *c = chunk_after(P.file + 8); c && !is_chunk(c, "IDAT"); c = chunk_after(c))
        if (!is_chunk(c, "acTL") && !is_chunk(c, "fcTL")) { memcpy(to, c, (size_t)big(c) + 12); to += (size_t)big(c) + 12; }
    for (const uint8_t *c = part->data; c && !is_chunk(c, "fcTL"); c = chunk_after(c)) {
        if (is_chunk(c, "IDAT")) to = put_chunk(to, "IDAT", c + 8, big(c));
        // Each one starts with its number.
        else if (is_chunk(c, "fdAT") && big(c) >= 4) to = put_chunk(to, "IDAT", c + 12, big(c) - 4);
    }
    to = put_chunk(to, "IEND", header, 0);
    IWICStream *stream = NULL;
    IWICBitmapDecoder *d = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    if (SUCCEEDED(IWICImagingFactory_CreateStream(P.wic, &stream)) && SUCCEEDED(IWICStream_InitializeFromMemory(stream, made, (DWORD)(to - made))) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(P.wic, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &d))) IWICBitmapDecoder_GetFrame(d, 0, &frame);
    RELEASE(d); RELEASE(stream);
    return (IWICBitmapSource *)frame;
}

// A frame of a GIF, or of a WebP, which Windows hands on already over the ones before.
static IWICBitmapSource *plain_frame(Step *s) {
    IWICBitmapFrameDecode *frame = NULL;
    IWICMetadataQueryReader *m = NULL;
    if (FAILED(IWICBitmapDecoder_GetFrame(P.decoder, P.index, &frame)) || FAILED(IWICBitmapFrameDecode_GetSize(frame, &s->w, &s->h))) { RELEASE(frame); return NULL; }
    IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &m);
    if (IsEqualGUID(&P.kind, &GUID_ContainerFormatWebp)) s->seconds = number(m, L"/ANMF/FrameDuration", 0) / 1000.0;
    else *s = (Step){number(m, L"/imgdesc/Left", 0), number(m, L"/imgdesc/Top", 0), s->w, s->h, number(m, L"/grctlext/Disposal", 0), true, number(m, L"/grctlext/Delay", 0) / 100.0};
    RELEASE(m);
    return (IWICBitmapSource *)frame;
}

// Puts frame `P.index` over what the one before left, and tells how long it lasts. Very short ones mean
// "as usual", as in browsers.
static double next_frame(void) {
    size_t row = (size_t)P.canvas_w * 4;
    if (!P.index) memset(P.canvas, 0, row * P.canvas_h);
    else if (P.disposal == 2) for (LONG y = P.last.top; y < P.last.bottom; y++) memset(P.canvas + (size_t)y * row + (size_t)P.last.left * 4, 0, (size_t)(P.last.right - P.last.left) * 4);
    else if (P.disposal == 3 && P.kept) memcpy(P.canvas, P.kept, row * P.canvas_h);
    Step s = {0};
    IWICBitmapSource *frame = P.parts ? png_frame(&P.parts[P.index], &s) : plain_frame(&s);
    IWICFormatConverter *plain = NULL;
    P.disposal = 0;
    if (frame) {
        P.disposal = s.disposal;
        P.last = (RECT){(LONG)MIN(s.x, P.canvas_w), (LONG)MIN(s.y, P.canvas_h), (LONG)MIN((uint64_t)s.x + s.w, P.canvas_w), (LONG)MIN((uint64_t)s.y + s.h, P.canvas_h)};
        if (P.disposal == 3) {
            if (!P.kept) P.kept = malloc(row * P.canvas_h);
            if (P.kept) memcpy(P.kept, P.canvas, row * P.canvas_h);
        }
        uint8_t *px = (uint64_t)s.w * s.h <= 1u << 28 ? malloc((size_t)s.w * s.h * 4) : NULL;
        if (px && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(P.wic, &plain)) &&
            SUCCEEDED(IWICFormatConverter_Initialize(plain, frame, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(IWICFormatConverter_CopyPixels(plain, NULL, s.w * 4, s.w * s.h * 4, px))) {
            size_t across = (size_t)(P.last.right - P.last.left);
            for (LONG y = P.last.top; y < P.last.bottom; y++) {
                const uint8_t *from = px + (size_t)(y - (LONG)s.y) * s.w * 4;
                uint8_t *to = P.canvas + (size_t)y * row + (size_t)P.last.left * 4;
                if (!s.is_over) { memcpy(to, from, across * 4); continue; }
                for (size_t x = 0; x < across; x++, from += 4, to += 4) {
                    if (from[3] == 255) memcpy(to, from, 4);
                    else if (from[3]) for (int i = 0; i < 4; i++) to[i] = (uint8_t)(from[i] + (to[i] * (255 - from[3]) + 127) / 255);
                }
            }
        }
        free(px);
    }
    RELEASE(plain); RELEASE(frame);
    P.index = (P.index + 1) % P.frames;
    return s.seconds > 0.0101 ? s.seconds : 0.1;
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
