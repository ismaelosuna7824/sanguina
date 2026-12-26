// Videos: Media Foundation decodes them on the GPU, one frame at a time, in a thread that shows each
// one when its time comes. Windows takes the picture as the decoder leaves it, in one swap chain for all
// displays, and gives it its colors and its size while it puts the desktop together. What it has no way to
// show, like high dynamic range or a file that lies on its side, a shader draws at the size of each display;
// the ones that show the same share it. Sound is a second reader of the same file, and
// nobody opens it while the wallpaper is muted.
#include "system_win.h"
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <math.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <mfreadwrite.h>

enum { MAX_SCREENS = 16, MAX_PICTURES = 32, VIDEO = MF_SOURCE_READER_FIRST_VIDEO_STREAM, AUDIO = MF_SOURCE_READER_FIRST_AUDIO_STREAM };

// A picture for every display of the same size with the same place, or for all of them.
typedef struct {
    uint32_t w, h;
    Place place;
    bool is_plain;               // as it came: `w` and `h` are those of the video, and nobody drew it
    bool runs, is_drawn;         // someone sees it move; it has the current picture
    IDXGISwapChain1 *chain;
    ID3D11Texture2D *back;
    ID3D11RenderTargetView *view;    // for the ones that are drawn
    IUnknown *surface;               // for the plain one
} Screen;

// What the shaders read. Mirrors `Values` in the HLSL.
typedef struct { float place[4], turn[4], seen[4], chroma[4], rows[3][4], taps[4]; } Values;

static struct {
    // For the main thread. What it asks for is read by the thread of the video whenever `woken` is set.
    HANDLE thread, opened, woken;
    uint32_t w, h;               // as shown
    ID3D11Device *device;
    _Atomic bool ready, failed, plays;
    _Atomic double volume, rate;
    SRWLOCK lock;                // of the screens, `part` and `is_plain`
    Screen screens[MAX_SCREENS];
    uint32_t count;

    // Of the thread of the video.
    IMFDXGIDeviceManager *manager;
    IMFSourceReader *reader;
    ID3D11DeviceContext *ctx;
    ID3D11VertexShader *vertex;
    ID3D11PixelShader *fragment;
    ID3D11SamplerState *sampler;
    ID3D11Buffer *values;
    IMFSample *current;          // the last one that was shown
    ID3D11Texture2D *source, *own;   // where the decoder leaves its pictures, and a copy where shaders cannot read that
    ID3D11ShaderResourceView *planes[MAX_PICTURES][2];
    RECT part;                   // what is seen of a decoded picture
    bool is_plain;               // Windows can show it as it is
    uint32_t turn;               // quarters to the right
    bool is_deep;                // more than eight bits per color
    uint32_t matrix, curve, primaries;
    bool is_full;                // from 0 to 255
    HANDLE timer;
    // Position in the video: `at` when the clock said `since`.
    double at, since, speed, length;
    double starts;               // what the file calls its first moment
    bool runs, has_sound;
    // The sound.
    IMFMediaEngine *engine;
    _Atomic bool can_play;
    bool is_heard;
    double loudness, checked;
} V = {.rate = 1, .speed = 1, .lock = SRWLOCK_INIT};

static struct { uint32_t pad, bytes; WCHAR text[2048]; } G_url;   // a BSTR: its length in bytes goes first

static struct {
    __typeof__(MFStartup) *start;
    __typeof__(MFCreateAttributes) *attributes;
    __typeof__(MFCreateMediaType) *media_type;
    __typeof__(MFCreateDXGIDeviceManager) *manager;
    __typeof__(MFCreateSourceReaderFromURL) *reader;
    PFN_D3D11_CREATE_DEVICE device;
} F;

static bool load(void) {
    HMODULE plat = fondo_library(L"mfplat.dll"), rw = fondo_library(L"mfreadwrite.dll"), d3d = fondo_library(L"d3d11.dll");
    if (!plat || !rw || !d3d) return false;
    F.start = (void *)GetProcAddress(plat, "MFStartup");
    F.attributes = (void *)GetProcAddress(plat, "MFCreateAttributes");
    F.media_type = (void *)GetProcAddress(plat, "MFCreateMediaType");
    F.manager = (void *)GetProcAddress(plat, "MFCreateDXGIDeviceManager");
    F.reader = (void *)GetProcAddress(rw, "MFCreateSourceReaderFromURL");
    F.device = (void *)GetProcAddress(d3d, "D3D11CreateDevice");
    return F.start && F.attributes && F.media_type && F.manager && F.reader && F.device;
}

// ---- sound -------------------------------------------------------------------------------------

// The engine tells of its events in threads of its own.
static HRESULT STDMETHODCALLTYPE query(IMFMediaEngineNotify *me, REFIID iid, void **out) {
    bool known = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IMFMediaEngineNotify);
    *out = known ? me : NULL;
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE count(IMFMediaEngineNotify *me) { (void)me; return 1; }
static HRESULT STDMETHODCALLTYPE event(IMFMediaEngineNotify *me, DWORD what, DWORD_PTR a, DWORD b) {
    (void)me; (void)a; (void)b;
    if (what == MF_MEDIA_ENGINE_EVENT_CANPLAY) { atomic_store(&V.can_play, true); SetEvent(V.woken); }
    return S_OK;
}
static IMFMediaEngineNotifyVtbl EVENTS = {query, count, count, event};
static IMFMediaEngineNotify G_events = {&EVENTS};

static void open_sound(void) {
    IMFAttributes *a = NULL;
    IMFMediaEngineClassFactory *factory = NULL;
    atomic_store(&V.can_play, false);
    HRESULT hr = F.attributes(&a, 1);
    if (SUCCEEDED(hr)) hr = IMFAttributes_SetUnknown(a, &MF_MEDIA_ENGINE_CALLBACK, (IUnknown *)&G_events);
    if (SUCCEEDED(hr)) hr = S.CoCreateInstance(&CLSID_MFMediaEngineClassFactory, NULL, CLSCTX_ALL, &IID_IMFMediaEngineClassFactory, (void **)&factory);
    if (SUCCEEDED(hr)) hr = IMFMediaEngineClassFactory_CreateInstance(factory, MF_MEDIA_ENGINE_AUDIOONLY, a, &V.engine);
    if (SUCCEEDED(hr)) {
        IMFMediaEngine_SetLoop(V.engine, TRUE);
        IMFMediaEngine_SetPreload(V.engine, MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC);
        hr = IMFMediaEngine_SetSource(V.engine, G_url.text);
    }
    // A video without its sound is better than none.
    if (FAILED(hr)) V.has_sound = false;
    RELEASE(factory); RELEASE(a);
}

static void close_sound(void) {
    if (V.engine) IMFMediaEngine_Shutdown(V.engine);
    RELEASE(V.engine);
    V.is_heard = false;
    V.loudness = -1;
}

static double position(double now) { return V.runs ? V.at + (now - V.since) * V.speed : V.at; }
static void go_on_from(double at, double now) { V.at = at; V.since = now; }

// Opens, closes and moves the sound as the user wants, and keeps the picture with it.
static void follow_sound(double now) {
    double volume = V.has_sound ? atomic_load(&V.volume) : 0;
    if (volume <= 0) { if (V.engine) close_sound(); return; }
    if (!V.engine) { open_sound(); return; }
    if (!atomic_load(&V.can_play)) return;
    if (volume != V.loudness && SUCCEEDED(IMFMediaEngine_SetVolume(V.engine, volume))) V.loudness = volume;
    if (IMFMediaEngine_GetDefaultPlaybackRate(V.engine) != V.speed) {
        IMFMediaEngine_SetDefaultPlaybackRate(V.engine, V.speed);
        IMFMediaEngine_SetPlaybackRate(V.engine, V.speed);
    }
    if (V.is_heard != V.runs) {
        // One that fails is asked again with the next picture.
        if (!V.runs) { if (SUCCEEDED(IMFMediaEngine_Pause(V.engine))) V.is_heard = false; return; }
        IMFMediaEngine_SetCurrentTime(V.engine, position(now));
        if (FAILED(IMFMediaEngine_Play(V.engine))) return;
        V.is_heard = true;
        V.checked = now;
    }
    // One that is longer or shorter than the picture goes its own way.
    if (!V.runs || now - V.checked < 1 || IMFMediaEngine_IsSeeking(V.engine) || fabs(IMFMediaEngine_GetDuration(V.engine) - V.length) > 0.25) return;
    V.checked = now;
    double apart = IMFMediaEngine_GetCurrentTime(V.engine) - position(now);
    // Across the end of the file one of them is already at the start.
    if (fabs(apart) > V.length / 2) return;
    if (fabs(apart) > 0.5) IMFMediaEngine_SetCurrentTime(V.engine, position(now));
    else if (fabs(apart) > 0.01) go_on_from(position(now) + apart / 4, now);
}

// ---- opening -----------------------------------------------------------------------------------

static uint32_t number(IMFMediaType *t, REFGUID key, uint32_t usual) {
    UINT32 v = 0;
    return SUCCEEDED(IMFMediaType_GetUINT32(t, key, &v)) ? v : usual;
}

static void drop_planes(void);
static bool is_wide(void) { return V.curve == MFVideoTransFunc_2084 || V.curve == MFVideoTransFunc_HLG || V.primaries == MFVideoPrimaries_BT2020; }

// Reads what the decoder gives now. Fails for what no picture can come of.
static HRESULT read_format(void) {
    IMFMediaType *t = NULL;
    HRESULT hr = IMFSourceReader_GetCurrentMediaType(V.reader, VIDEO, &t);
    if (FAILED(hr)) return hr;
    UINT64 size = 0, ratio = 0;
    MFVideoArea seen;
    IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &size);
    uint32_t w = (uint32_t)(size >> 32), h = (uint32_t)size;
    AcquireSRWLockExclusive(&V.lock);
    V.part = (RECT){0, 0, (LONG)w, (LONG)h};
    if (SUCCEEDED(IMFMediaType_GetBlob(t, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&seen, sizeof seen, NULL)) && seen.Area.cx > 0 && seen.Area.cy > 0) {
        // Its format has colors only for every other point.
        LONG x = seen.OffsetX.value & ~1, y = seen.OffsetY.value & ~1;
        V.part = (RECT){x, y, MIN(x + seen.Area.cx, (LONG)w), MIN(y + seen.Area.cy, (LONG)h)};
    }
    w = (uint32_t)(V.part.right - V.part.left);
    h = (uint32_t)(V.part.bottom - V.part.top);
    // What the file does not say goes by its size.
    V.matrix = number(t, &MF_MT_YUV_MATRIX, h >= 720 ? MFVideoTransferMatrix_BT709 : MFVideoTransferMatrix_BT601);
    V.curve = number(t, &MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    V.primaries = number(t, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    V.is_full = number(t, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235) == MFNominalRange_0_255;
    if (SUCCEEDED(IMFMediaType_GetUINT64(t, &MF_MT_PIXEL_ASPECT_RATIO, &ratio)) && (uint32_t)ratio && ratio >> 32) w = (uint32_t)lround((double)w * (double)(ratio >> 32) / (double)(uint32_t)ratio);
    RELEASE(t);
    drop_planes();
    // Its colors are in pairs, so an odd size does not go in a swap chain.
    V.is_plain = !V.is_deep && !is_wide() && !V.is_full && !V.turn && (V.matrix == MFVideoTransferMatrix_BT709 || V.matrix == MFVideoTransferMatrix_BT601) &&
        !((V.part.right - V.part.left) % 2) && !((V.part.bottom - V.part.top) % 2);
    ReleaseSRWLockExclusive(&V.lock);
    V.w = V.turn % 2 ? h : w;
    V.h = V.turn % 2 ? w : h;
    return w && h ? S_OK : MF_E_INVALIDMEDIATYPE;
}

// Asks the decoder for eight bits per color, or for ten.
static HRESULT ask_for(bool deep) {
    IMFMediaType *t = NULL;
    HRESULT hr = F.media_type(&t);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, deep ? &MFVideoFormat_P010 : &MFVideoFormat_NV12);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetCurrentMediaType(V.reader, VIDEO, NULL, t);
    if (SUCCEEDED(hr)) V.is_deep = deep;
    RELEASE(t);
    return hr;
}

static HRESULT open_file(void) {
    UINT token = 0;
    ID3D11Multithread *locks = NULL;
    ID3D11VideoDevice *decoder = NULL;
    IMFAttributes *a = NULL;
    IMFMediaType *t = NULL;
    // A thread of the driver for so little work costs more than it saves.
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
    HRESULT hr = F.device(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &V.device, NULL, &V.ctx);
    if (FAILED(hr)) hr = F.device(NULL, D3D_DRIVER_TYPE_WARP, NULL, flags, NULL, 0, D3D11_SDK_VERSION, &V.device, NULL, &V.ctx);
    if (SUCCEEDED(hr)) hr = ID3D11Device_QueryInterface(V.device, &IID_ID3D11Multithread, (void **)&locks);
    if (SUCCEEDED(hr)) ID3D11Multithread_SetMultithreadProtected(locks, TRUE);
    if (SUCCEEDED(hr)) hr = F.manager(&token, &V.manager);
    if (SUCCEEDED(hr)) hr = IMFDXGIDeviceManager_ResetDevice(V.manager, (IUnknown *)V.device, token);
    if (SUCCEEDED(hr)) hr = F.attributes(&a, 3);
    // Without a graphics card Windows draws on the processor, also when it was asked for a card. That device decodes
    // nothing, and a reader that gets it fails at the first picture.
    if (SUCCEEDED(hr)) ID3D11Device_QueryInterface(V.device, &IID_ID3D11VideoDevice, (void **)&decoder);
    if (SUCCEEDED(hr) && decoder) hr = IMFAttributes_SetUnknown(a, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)V.manager);
    // So that a shader can read them.
    if (SUCCEEDED(hr) && decoder) hr = IMFAttributes_SetUINT32(a, &MF_SOURCE_READER_D3D11_BIND_FLAGS, D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE);
    // The decoder keeps no pictures ahead, only the ones that others refer to.
    if (SUCCEEDED(hr)) hr = IMFAttributes_SetUINT32(a, &MF_LOW_LATENCY, TRUE);
    if (SUCCEEDED(hr)) hr = F.reader(G_url.text, a, &V.reader);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(V.reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(V.reader, VIDEO, TRUE);
    if (SUCCEEDED(hr) && SUCCEEDED(IMFSourceReader_GetNativeMediaType(V.reader, VIDEO, 0, &t))) V.turn = number(t, &MF_MT_VIDEO_ROTATION, 0) / 90 % 4;
    RELEASE(t);
    if (SUCCEEDED(hr) && FAILED(hr = ask_for(false))) hr = ask_for(true);
    V.has_sound = SUCCEEDED(hr) && SUCCEEDED(IMFSourceReader_GetNativeMediaType(V.reader, AUDIO, 0, &t));
    RELEASE(t);
    if (SUCCEEDED(hr)) hr = read_format();
    RELEASE(a); RELEASE(decoder); RELEASE(locks);
    return hr;
}

// ---- drawing -----------------------------------------------------------------------------------

// `rows` turn the numbers of the picture into colors. Where they are more than a screen shows, `HDR`
// brings them to it: white at 203 nits, what is brighter bends towards the most that fits, and what is
// purer than a screen shows loses as much purity as it takes.
static const char SHADER[] =
    "cbuffer Values : register(b0) { float4 place, turn, seen, chroma, rows[3], taps; };\n"
    "Texture2DArray<float> luma : register(t0); Texture2DArray<float2> tint : register(t1); SamplerState near_one : register(s0);\n"
    "void corner(uint i : SV_VertexID, out float4 at : SV_Position, out float2 uv : TEXCOORD) {\n"
    "    float2 p = float2(i & 1, i >> 1) * 2;\n"
    "    at = float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1);\n"
    "    p = p * place.xy + place.zw - 0.5;\n"
    "    uv = float2(dot(p, turn.xy), dot(p, turn.zw)) + 0.5;\n"
    "}\n"
    "float3 color(float2 uv) {\n"
    "    float2 at = seen.xy + uv * seen.zw;\n"
    "    float4 c = float4(luma.SampleLevel(near_one, float3(clamp(at, chroma.zw, seen.xy + seen.zw - chroma.zw), 0), 0), tint.SampleLevel(near_one, float3(clamp(at, chroma.zw * 2, seen.xy + seen.zw - chroma.zw * 2) + chroma.xy, 0), 0), 1);\n"
    "    float3 rgb = float3(dot(rows[0], c), dot(rows[1], c), dot(rows[2], c));\n"
    "#ifdef WIDE\n"
    "    rgb = saturate(rgb);\n"
    "#if WIDE == 1\n"
    "    float3 p = pow(rgb, 1 / 78.84375);\n"
    "    rgb = pow(max(p - 0.8359375, 0) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125) * (10000.0 / 203);\n"
    "#elif WIDE == 2\n"
    "    rgb = rgb <= 0.5 ? rgb * rgb / 3 : (exp((rgb - 0.55991073) / 0.17883277) + 0.28466892) / 12;\n"
    "    rgb *= pow(max(dot(rgb, float3(0.2627, 0.678, 0.0593)), 1e-6), 0.2) * (1000.0 / 203);\n"
    "#else\n"
    "    rgb = pow(rgb, 2.2);\n"
    "#endif\n"
    "    rgb = mul(float3x3(1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187), rgb);\n"
    "    float gray = dot(rgb, float3(0.2126, 0.7152, 0.0722)), least = min(rgb.r, min(rgb.g, rgb.b));\n"
    "    if (least < 0) rgb = gray + (rgb - gray) * (gray / (gray - least));\n"
    "#if WIDE < 3\n"
    "    float most = max(max(rgb.r, rgb.g), max(rgb.b, 1e-6));\n"
    "    if (most > 0.6) rgb *= (0.6 + 0.4 * (1 - exp((0.6 - most) / 0.4))) / most;\n"
    "#endif\n"
    "    rgb = pow(saturate(rgb), 1 / 2.2);\n"
    "#endif\n"
    "    return rgb;\n"
    "}\n"
    "float4 paint(float4 at : SV_Position, float2 uv : TEXCOORD) : SV_Target {\n"
    "    if (taps.z <= 1 && taps.w <= 1) return float4(color(uv), 1);\n"
    "    float3 sum = 0;\n"
    "    for (float y = 0.5; y < taps.w; y++) for (float x = 0.5; x < taps.z; x++) sum += color(uv + float2(x / taps.z - 0.5, y / taps.w - 0.5) * taps.xy);\n"
    "    return float4(sum / (taps.z * taps.w), 1);\n"
    "}\n";

static HRESULT compile(pD3DCompile compiler, bool vertex, ID3DBlob **code) {
    const char *kind = V.curve == MFVideoTransFunc_2084 ? "1" : V.curve == MFVideoTransFunc_HLG ? "2" : "3";
    D3D_SHADER_MACRO macros[] = {{is_wide() ? "WIDE" : NULL, kind}, {NULL, NULL}};
    return compiler(SHADER, sizeof SHADER - 1, "video", macros, NULL, vertex ? "corner" : "paint", vertex ? "vs_5_0" : "ps_5_0", 0, 0, code, NULL);
}

static HRESULT open_shaders(void) {
    HMODULE m = fondo_library(L"d3dcompiler_47.dll");
    pD3DCompile compiler = m ? (pD3DCompile)(void *)GetProcAddress(m, "D3DCompile") : NULL;
    ID3DBlob *vertex = NULL, *fragment = NULL;
    HRESULT hr = compiler ? compile(compiler, true, &vertex) : E_FAIL;
    if (SUCCEEDED(hr)) hr = compile(compiler, false, &fragment);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateVertexShader(V.device, ID3D10Blob_GetBufferPointer(vertex), ID3D10Blob_GetBufferSize(vertex), NULL, &V.vertex);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(V.device, ID3D10Blob_GetBufferPointer(fragment), ID3D10Blob_GetBufferSize(fragment), NULL, &V.fragment);
    RELEASE(fragment); RELEASE(vertex);
    if (m) FreeLibrary(m);
    D3D11_SAMPLER_DESC s = {.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .ComparisonFunc = D3D11_COMPARISON_NEVER};
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateSamplerState(V.device, &s, &V.sampler);
    D3D11_BUFFER_DESC b = {.ByteWidth = sizeof(Values), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateBuffer(V.device, &b, NULL, &V.values);
    return hr;
}

static void drop_planes(void) {
    for (int i = 0; i < MAX_PICTURES; i++) { RELEASE(V.planes[i][0]); RELEASE(V.planes[i][1]); }
    RELEASE(V.source);
}

// A texture of ours as large as the ones of the decoder, for pictures that no shader can read there.
static HRESULT own_texture(uint32_t w, uint32_t h) {
    D3D11_TEXTURE2D_DESC d = {.Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .Format = V.is_deep ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE}, old = {0};
    if (V.own) ID3D11Texture2D_GetDesc(V.own, &old);
    if (old.Width == w && old.Height == h && old.Format == d.Format) return S_OK;
    RELEASE(V.own);
    return ID3D11Device_CreateTexture2D(V.device, &d, NULL, &V.own);
}

// A decoder that works on the processor leaves its pictures in memory.
static HRESULT upload(IMFMediaBuffer *b) {
    IMF2DBuffer *flat = NULL;
    BYTE *px;
    LONG row = 0;
    UINT64 size = 0;
    IMFMediaType *t = NULL;
    HRESULT hr = IMFMediaBuffer_QueryInterface(b, &IID_IMF2DBuffer, (void **)&flat);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_GetCurrentMediaType(V.reader, VIDEO, &t);
    if (SUCCEEDED(hr)) hr = IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &size);
    if (SUCCEEDED(hr)) hr = own_texture((uint32_t)(size >> 32), (uint32_t)size);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = IMF2DBuffer_Lock2D(flat, &px, &row))) {
        ID3D11DeviceContext_UpdateSubresource(V.ctx, (ID3D11Resource *)V.own, 0, NULL, px, (UINT)row, 0);
        IMF2DBuffer_Unlock2D(flat);
    }
    RELEASE(t); RELEASE(flat);
    return hr;
}

// Where a picture is. The caller lets go of the texture.
static HRESULT find_picture(IMFSample *sample, ID3D11Texture2D **picture, UINT *index) {
    IMFMediaBuffer *b = NULL;
    IMFDXGIBuffer *on_gpu = NULL;
    HRESULT hr = IMFSample_GetBufferByIndex(sample, 0, &b);
    if (SUCCEEDED(hr) && SUCCEEDED(IMFMediaBuffer_QueryInterface(b, &IID_IMFDXGIBuffer, (void **)&on_gpu))) {
        hr = IMFDXGIBuffer_GetResource(on_gpu, &IID_ID3D11Texture2D, (void **)picture);
        if (SUCCEEDED(hr)) hr = IMFDXGIBuffer_GetSubresourceIndex(on_gpu, index);
    } else if (SUCCEEDED(hr) && SUCCEEDED(hr = upload(b))) {
        *picture = V.own;
        *index = 0;
        ID3D11Texture2D_AddRef(V.own);
    }
    RELEASE(on_gpu); RELEASE(b);
    return hr;
}

// Finds what shaders read of a picture: its luminance and its colors.
static HRESULT open_planes(ID3D11Texture2D *found, UINT index, ID3D11ShaderResourceView **planes) {
    HRESULT hr = S_OK;
    ID3D11Texture2D *picture = found;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(picture, &d);
    if (!(d.BindFlags & D3D11_BIND_SHADER_RESOURCE) || index >= MAX_PICTURES) {
        if (FAILED(hr = own_texture(d.Width, d.Height))) return hr;
        ID3D11DeviceContext_CopySubresourceRegion(V.ctx, (ID3D11Resource *)V.own, 0, 0, 0, 0, (ID3D11Resource *)picture, index, NULL);
        picture = V.own;
        index = 0;
    }
    if (SUCCEEDED(hr) && picture != V.source) { drop_planes(); V.source = picture; ID3D11Texture2D_AddRef(picture); }
    if (SUCCEEDED(hr) && !V.planes[index][0]) for (int i = 0; i < 2 && SUCCEEDED(hr); i++) {
        D3D11_SHADER_RESOURCE_VIEW_DESC v = {.Format = i ? (V.is_deep ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM) : V.is_deep ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM,
            .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY, .Texture2DArray = {.MipLevels = 1, .FirstArraySlice = index, .ArraySize = 1}};
        hr = ID3D11Device_CreateShaderResourceView(V.device, (ID3D11Resource *)picture, &v, &V.planes[index][i]);
    }
    if (SUCCEEDED(hr)) { planes[0] = V.planes[index][0]; planes[1] = V.planes[index][1]; }
    return hr;
}

// How the numbers of the picture turn into colors.
static void color_rows(float rows[3][4]) {
    double kr = 0.2126, kb = 0.0722;
    if (V.matrix == MFVideoTransferMatrix_BT601) { kr = 0.299; kb = 0.114; }
    if (V.matrix == MFVideoTransferMatrix_SMPTE240M) { kr = 0.212; kb = 0.087; }
    if (V.matrix == MFVideoTransferMatrix_BT2020_10 || V.matrix == MFVideoTransferMatrix_BT2020_12) { kr = 0.2627; kb = 0.0593; }
    // Ten bits are the upper ones of sixteen.
    double one = V.is_deep ? 65535.0 / 65280 : 1, kg = 1 - kr - kb;
    double y = V.is_full ? one : one * 255 / 219, c = V.is_full ? one : one * 255 / 224, black = V.is_full ? 0 : 16 / (255 * one), gray = 128 / (255 * one);
    double by[3][2] = {{0, 2 * (1 - kr)}, {-2 * kb * (1 - kb) / kg, -2 * kr * (1 - kr) / kg}, {2 * (1 - kb), 0}};
    for (int i = 0; i < 3; i++) {
        rows[i][0] = (float)y;
        rows[i][1] = (float)(by[i][0] * c);
        rows[i][2] = (float)(by[i][1] * c);
        rows[i][3] = (float)(-y * black - (by[i][0] + by[i][1]) * c * gray);
    }
}

// Draws the current picture on a screen.
static void draw(const Screen *s, ID3D11ShaderResourceView **planes) {
    static const float BLACK[4] = {0, 0, 0, 1};
    // From the corners of the place to those of the file, which may be turned.
    static const float TURNS[4][4] = {{1, 0, 0, 1}, {0, 1, -1, 0}, {-1, 0, 0, -1}, {0, -1, 1, 0}};
    ID3D11DeviceContext *c = V.ctx;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(V.source, &d);
    const Place *p = &s->place;
    float w = (float)d.Width, h = (float)d.Height, pw = (float)(V.part.right - V.part.left), ph = (float)(V.part.bottom - V.part.top);
    Values v = {.place = {p->flip_x ? -1 : 1, p->flip_y ? -1 : 1, p->flip_x ? 1 : 0, p->flip_y ? 1 : 0}, .seen = {(float)V.part.left / w, (float)V.part.top / h, pw / w, ph / h},
        // The colors of a pair of points are measured at the left one.
        .chroma = {0.5f / w, V.is_deep && is_wide() ? 0.5f / h : 0, 0.5f / w, 0.5f / h}};
    memcpy(v.turn, TURNS[V.turn], sizeof v.turn);
    color_rows(v.rows);
    float across = (float)(V.turn % 2 ? p->h : p->w), down = (float)(V.turn % 2 ? p->w : p->h);
    v.taps[0] = 1 / across;
    v.taps[1] = 1 / down;
    // The filter sees two points: a picture that shrinks to less than half needs more.
    v.taps[2] = ceilf(pw / across / 2 - 0.01f);
    v.taps[3] = ceilf(ph / down / 2 - 0.01f);
    ID3D11DeviceContext_UpdateSubresource(c, (ID3D11Resource *)V.values, 0, NULL, &v, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &s->view, NULL);
    if (p->x > 0 || p->y > 0 || p->x + (int64_t)p->w < s->w || p->y + (int64_t)p->h < s->h) ID3D11DeviceContext_ClearRenderTargetView(c, s->view, BLACK);
    D3D11_VIEWPORT port = {(float)p->x, (float)p->y, (float)p->w, (float)p->h, 0, 1};
    ID3D11DeviceContext_RSSetViewports(c, 1, &port);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(c, V.vertex, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(c, 0, 1, &V.values);
    ID3D11DeviceContext_PSSetShader(c, V.fragment, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &V.values);
    ID3D11DeviceContext_PSSetSamplers(c, 0, 1, &V.sampler);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 2, planes);
    ID3D11DeviceContext_Draw(c, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 2, (ID3D11ShaderResourceView *[2]){NULL});
}

// Draws or copies the picture for a screen.
static HRESULT fill(Screen *s, ID3D11Texture2D *picture, UINT index, ID3D11ShaderResourceView **planes) {
    if (s->is_plain) {
        // Another format has come, and the host has not made the chain for it yet.
        if (s->w != (uint32_t)(V.part.right - V.part.left) || s->h != (uint32_t)(V.part.bottom - V.part.top)) return S_OK;
        D3D11_BOX part = {(UINT)V.part.left, (UINT)V.part.top, 0, (UINT)V.part.right, (UINT)V.part.bottom, 1};
        ID3D11DeviceContext_CopySubresourceRegion(V.ctx, (ID3D11Resource *)s->back, 0, 0, 0, 0, (ID3D11Resource *)picture, index, &part);
        return S_OK;
    }
    HRESULT hr = V.values ? S_OK : open_shaders();
    if (SUCCEEDED(hr) && !planes[0]) hr = open_planes(picture, index, planes);
    if (SUCCEEDED(hr)) draw(s, planes);
    return hr;
}

// Shows a new picture where it is seen, or without one the current one where it is missing.
static HRESULT show(IMFSample *sample) {
    HRESULT hr = S_OK;
    bool is_new = false;
    Screen *drawn[MAX_SCREENS];
    uint32_t count = 0;
    if (sample) { RELEASE(V.current); V.current = sample; IMFSample_AddRef(sample); }
    if (!V.current) return S_OK;
    ID3D11ShaderResourceView *planes[2] = {NULL};
    ID3D11Texture2D *picture = NULL;
    UINT index = 0;
    AcquireSRWLockExclusive(&V.lock);
    for (uint32_t i = 0; i < V.count && SUCCEEDED(hr); i++) {
        Screen *s = &V.screens[i];
        if (s->is_drawn && !(sample && s->runs)) continue;
        if (!picture) hr = find_picture(V.current, &picture, &index);
        if (SUCCEEDED(hr)) hr = fill(s, picture, index, planes);
        drawn[count++] = s;
        is_new = is_new || !s->is_drawn;
        s->is_drawn = true;
    }
    // All together at the end, so that the GPU wakes once.
    for (uint32_t i = 0; i < count && SUCCEEDED(hr); i++) hr = IDXGISwapChain1_Present(drawn[i]->chain, 1, 0);
    ReleaseSRWLockExclusive(&V.lock);
    RELEASE(picture);
    // It can be seen from now on.
    if (is_new) fondo_wake();
    return hr;
}

static void drop_screen(Screen *s) { RELEASE(s->surface); RELEASE(s->view); RELEASE(s->back); RELEASE(s->chain); }

// A swap chain for pictures as they come from the decoder. DirectComposition only takes one through a handle.
static bool open_plain(Screen *s) {
    HMODULE m = fondo_library(L"dcomp.dll");
    HRESULT(WINAPI *create)(DWORD, SECURITY_ATTRIBUTES *, HANDLE *) = m ? (void *)GetProcAddress(m, "DCompositionCreateSurfaceHandle") : NULL;
    HANDLE surface = NULL;
    IDXGIDevice1 *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactoryMedia *factory = NULL;
    IDXGISwapChain3 *colors = NULL;
    DXGI_COLOR_SPACE_TYPE space = V.matrix == MFVideoTransferMatrix_BT601 ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    HRESULT hr = create ? create(3, NULL, &surface) : E_FAIL;   // COMPOSITIONOBJECT_ALL_ACCESS
    if (SUCCEEDED(hr)) hr = ID3D11Device_QueryInterface(V.device, &IID_IDXGIDevice1, (void **)&dxgi);
    if (SUCCEEDED(hr)) hr = IDXGIDevice1_GetAdapter(dxgi, &adapter);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactoryMedia, (void **)&factory);
    DXGI_SWAP_CHAIN_DESC1 d = {.Width = s->w, .Height = s->h, .Format = DXGI_FORMAT_NV12, .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2, .Scaling = DXGI_SCALING_STRETCH, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_YUV_VIDEO};
    if (SUCCEEDED(hr)) hr = IDXGIFactoryMedia_CreateSwapChainForCompositionSurfaceHandle(factory, (IUnknown *)V.device, surface, &d, NULL, &s->chain);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain1_QueryInterface(s->chain, &IID_IDXGISwapChain3, (void **)&colors);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain3_SetColorSpace1(colors, space);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain1_GetBuffer(s->chain, 0, &IID_ID3D11Texture2D, (void **)&s->back);
    if (SUCCEEDED(hr)) s->surface = content_of(surface);
    RELEASE(colors); RELEASE(factory); RELEASE(adapter); RELEASE(dxgi);
    if (surface) CloseHandle(surface);
    if (!s->surface) drop_screen(s);
    return s->surface;
}

static bool open_screen(Screen *s) {
    if (s->is_plain) return open_plain(s);
    s->chain = new_chain(V.device, s->w, s->h);
    if (s->chain && SUCCEEDED(IDXGISwapChain1_GetBuffer(s->chain, 0, &IID_ID3D11Texture2D, (void **)&s->back))) ID3D11Device_CreateRenderTargetView(V.device, (ID3D11Resource *)s->back, NULL, &s->view);
    if (!s->view) drop_screen(s);
    return s->view;
}

// Whether two are the same picture.
static bool same_screen(const Screen *a, const Screen *b) {
    return a->is_plain == b->is_plain && a->w == b->w && a->h == b->h && (a->is_plain || !memcmp(&a->place, &b->place, sizeof a->place));
}

// Windows looks at two points of the picture for each one of the display: enough down to the half.
static bool can_be_plain(const MovieScreen *all, uint32_t n) {
    static bool refused;
    if (!V.is_plain || refused) return false;
    Screen s = {.is_plain = true, .w = (uint32_t)(V.part.right - V.part.left), .h = (uint32_t)(V.part.bottom - V.part.top)};
    for (uint32_t i = 0; i < n; i++) if (all[i].place.w * 2 + 2 < s.w || all[i].place.h * 2 + 2 < s.h) return false;
    for (uint32_t k = 0; k < V.count; k++) if (same_screen(&V.screens[k], &s)) return true;
    refused = !open_plain(&s);
    if (!refused && V.count < MAX_SCREENS) V.screens[V.count++] = s; else drop_screen(&s);
    return !refused;
}

// Says what every display shows, and finds the content for each one that has its picture already.
void movie_show(const MovieScreen *all, uint32_t n, MovieContent *contents) {
    Screen next[MAX_SCREENS];
    uint32_t count = 0;
    bool is_new = false;
    if (!movie_is_ready()) return;
    AcquireSRWLockExclusive(&V.lock);
    bool plain = can_be_plain(all, n);
    for (uint32_t i = 0; i < n; i++) {
        const MovieScreen *m = &all[i];
        Screen want = {.w = m->w, .h = m->h, .place = m->place}, *s = NULL;
        if (plain) want = (Screen){.is_plain = true, .w = (uint32_t)(V.part.right - V.part.left), .h = (uint32_t)(V.part.bottom - V.part.top)};
        for (uint32_t k = 0; k < count && !s; k++) if (same_screen(&next[k], &want)) s = &next[k];
        if (!s) {
            s = &next[count++];
            *s = want;
            for (uint32_t k = 0; k < V.count; k++) {
                Screen *old = &V.screens[k];
                if (!old->chain || !same_screen(old, &want)) continue;
                *s = *old;
                s->runs = false;
                *old = (Screen){0};
            }
            is_new = is_new || !s->is_drawn;
        }
        // Where all share one, a display that is covered moves on with the others, at no cost.
        s->runs = s->runs || m->runs;
        if (!s->chain && !open_screen(s)) { count--; continue; }
        if (s->is_drawn) contents[i] = (MovieContent){s->is_plain ? s->surface : (IUnknown *)s->chain, s->w, s->h, !s->is_plain};
    }
    for (uint32_t k = 0; k < V.count; k++) drop_screen(&V.screens[k]);
    memcpy(V.screens, next, sizeof next);
    V.count = count;
    ReleaseSRWLockExclusive(&V.lock);
    if (is_new) SetEvent(V.woken);
}

// ---- playing -----------------------------------------------------------------------------------

// Takes what the main thread asked for.
static void take_orders(double now) {
    double rate = MAX(atomic_load(&V.rate), 0.01);
    bool runs = atomic_load(&V.plays);
    if (runs != V.runs || rate != V.speed) {
        go_on_from(position(now), now);
        V.runs = runs;
        V.speed = rate;
    }
    follow_sound(now);
}

// Waits until the position `at` is due.
static void wait_for(double at) {
    for (;;) {
        double now = fondo_clock();
        take_orders(now);
        // A display that has just come.
        show(NULL);
        if (!V.runs) { WaitForSingleObject(V.woken, INFINITE); continue; }
        double left = (at - position(now)) / V.speed;
        // After a hole, like a computer that slept, it goes on from where it was.
        if (left < -0.25) go_on_from(at, now);
        if (left < 0.0005) return;
        LARGE_INTEGER wait = {.QuadPart = -(LONGLONG)(left * 1e7)};
        SetWaitableTimerEx(V.timer, &wait, 0, NULL, NULL, NULL, 0);
        WaitForMultipleObjects(2, (HANDLE[]){V.woken, V.timer}, FALSE, INFINITE);
    }
}

static HRESULT play(void) {
    HRESULT hr = S_OK;
    uint64_t shown = 0, before = 0;
    double end = 0;
    while (SUCCEEDED(hr)) {
        DWORD flags = 0;
        LONGLONG at = 0, lasts = 0;
        IMFSample *sample = NULL;
        hr = IMFSourceReader_ReadSample(V.reader, VIDEO, 0, NULL, &flags, &at, &sample);
        // Some decoders only find out at the first picture that it has ten bits.
        if (hr == MF_E_INVALIDMEDIATYPE && !shown && !V.is_deep) {
            RELEASE(sample);
            if (SUCCEEDED(ask_for(true)) && SUCCEEDED(hr = read_format())) continue;
            return MF_E_INVALIDMEDIATYPE;
        }
        if (SUCCEEDED(hr) && flags & MF_SOURCE_READERF_ERROR) hr = E_FAIL;
        if (SUCCEEDED(hr) && flags & (MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED | MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)) {
            hr = read_format();
            fondo_wake();
        }
        if (SUCCEEDED(hr) && sample) {
            if (!shown) V.starts = (double)at / 1e7;
            // Files whose pictures are not in the order of their data can start later than zero.
            double from = (double)at / 1e7 - V.starts;
            if (SUCCEEDED(IMFSample_GetSampleDuration(sample, &lasts))) end = MAX(from + (double)lasts / 1e7, from);
            else end = from;
            if (shown) wait_for(from); else go_on_from(from, fondo_clock());
            hr = show(sample);
            if (SUCCEEDED(hr) && !shown++) { atomic_store(&V.ready, true); SetEvent(V.opened); fondo_wake(); }
        }
        RELEASE(sample);
        if (SUCCEEDED(hr) && flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (shown == before) return MF_E_INVALID_FILE_FORMAT;
            // One picture needs nobody to show it again.
            if (shown == before + 1) for (;;) { take_orders(fondo_clock()); show(NULL); WaitForSingleObject(V.woken, INFINITE); }
            before = shown;
            PROPVARIANT start = {.vt = VT_I8};
            hr = IMFSourceReader_SetCurrentPosition(V.reader, &GUID_NULL, &start);
            V.length = end;
            V.at -= end;
        }
    }
    return hr;
}

static DWORD WINAPI run(void *unused) {
    (void)unused;
    S.CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HRESULT hr = open_file();
    if (SUCCEEDED(hr)) hr = play();
    close_sound();
    // A page may play it instead, and then nothing of this stays.
    if (!atomic_load(&V.ready)) {
        drop_planes();
        RELEASE(V.current); RELEASE(V.own); RELEASE(V.values); RELEASE(V.sampler); RELEASE(V.fragment); RELEASE(V.vertex);
        RELEASE(V.reader); RELEASE(V.manager); RELEASE(V.ctx); RELEASE(V.device);
    }
    atomic_store(&V.failed, true);
    SetEvent(V.opened);
    fondo_wake();
    return 0;
}

int32_t movie_open(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h) {
    // Blood first asks whether Windows plays it, and later opens it.
    if (V.thread && movie_is_ready()) { *w = V.w; *h = V.h; return 0; }
    if (!fondo_text(path, n, G_url.text, 2048)) return E_UNREADABLE;
    for (WCHAR *c = G_url.text; *c; c++) if (*c == L'/') *c = L'\\';
    if (GetFileAttributesW(G_url.text) == INVALID_FILE_ATTRIBUTES) return E_UNREADABLE;
    G_url.bytes = (uint32_t)wcslen(G_url.text) * 2;
    if (!load() || FAILED(F.start(MF_VERSION, MFSTARTUP_LITE))) return E_BAD_VIDEO;
    V.opened = CreateEventW(NULL, FALSE, FALSE, NULL);
    V.woken = CreateEventW(NULL, FALSE, FALSE, NULL);
    V.timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    V.thread = V.opened && V.woken && V.timer ? CreateThread(NULL, 0, run, NULL, 0, NULL) : NULL;
    if (!V.thread) return E_BAD_VIDEO;
    // Its first picture is there when this ends, or it is broken.
    if (WaitForSingleObject(V.opened, 15000) != WAIT_OBJECT_0 || movie_has_failed()) return E_BROKEN_VIDEO;
    *w = V.w;
    *h = V.h;
    return 0;
}

ID3D11Device *movie_device(void) { return V.device; }
bool movie_is_ready(void) { return atomic_load(&V.ready); }
bool movie_has_failed(void) { return atomic_load(&V.failed); }

void movie_play(bool on) { if (V.woken && atomic_exchange(&V.plays, on) != on) SetEvent(V.woken); }
void movie_sound(double volume) { if (V.woken && atomic_exchange(&V.volume, volume) != volume) SetEvent(V.woken); }
void movie_rate(double rate) { if (V.woken && atomic_exchange(&V.rate, rate) != rate) SetEvent(V.woken); }
