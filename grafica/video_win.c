// Video textures: Media Foundation decodes in a thread per video, only up to the moment asked for, and
// on the GPU where it can. Sound tracks are never opened.
#include "grafica_win.h"
#include <math.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

// Further ahead than this, opening the file again at the new place is cheaper than decoding.
static const double FAR_AWAY = 1.0;
enum { OPEN_LIMIT = 15000, WAIT_LIMIT = 2000, STREAM = MF_SOURCE_READER_FIRST_VIDEO_STREAM };

struct GVideo {
    GObject o;
    GVideo *next;
    GGpu *g;
    HANDLE thread, woken, idle;  // `idle` is set while nothing is left to decode
    IStream *file;
    IMFDXGIDeviceManager *manager;
    // Told by the thread before it is `idle` for the first time.
    bool is_open;
    double duration;
    uint32_t width, height;
    // For the thread that draws.
    GTexture *texture;
    ID3D11VideoDevice *device;
    ID3D11VideoContext1 *ctx;
    ID3D11VideoProcessorEnumerator *kinds;
    ID3D11VideoProcessor *processor;
    ID3D11VideoProcessorOutputView *out;
    // Only of the thread of the video.
    IMFSourceReader *reader;
    IMFSample *ahead;
    double shown_at, ahead_at;
    double starts;               // what the file calls its first moment
    bool has_begun;
    // Under the lock.
    SRWLOCK lock;
    double wanted;
    bool is_over;
    IMFSample *fresh;            // decoded and not shown yet
    RECT part;                   // what is seen of a decoded picture
    DXGI_COLOR_SPACE_TYPE space;
    _Atomic bool has_started;
};

static struct {
    HMODULE plat, rw;
    __typeof__(MFCreateAttributes) *attributes;
    __typeof__(MFCreateMediaType) *media_type;
    __typeof__(MFCreateDXGIDeviceManager) *manager;
    __typeof__(MFCreateMFByteStreamOnStream) *stream;
    __typeof__(MFCreateSourceReaderFromByteStream) *reader;
    __typeof__(CoInitializeEx) *com;
} F;

static bool load(void) {
    if (F.reader) return true;
    F.plat = LoadLibraryExW(L"mfplat.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    F.rw = LoadLibraryExW(L"mfreadwrite.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE com = LoadLibraryExW(L"combase.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!F.plat || !F.rw || !com) return false;
    __typeof__(MFStartup) *start = (void *)GetProcAddress(F.plat, "MFStartup");
    F.attributes = (void *)GetProcAddress(F.plat, "MFCreateAttributes");
    F.media_type = (void *)GetProcAddress(F.plat, "MFCreateMediaType");
    F.manager = (void *)GetProcAddress(F.plat, "MFCreateDXGIDeviceManager");
    F.stream = (void *)GetProcAddress(F.plat, "MFCreateMFByteStreamOnStream");
    F.com = (void *)GetProcAddress(com, "CoInitializeEx");
    __typeof__(F.reader) reader = (void *)GetProcAddress(F.rw, "MFCreateSourceReaderFromByteStream");
    if (!start || !F.attributes || !F.media_type || !F.manager || !F.stream || !F.com || !reader || FAILED(start(MF_VERSION, MFSTARTUP_LITE))) return false;
    F.reader = reader;
    return true;
}

// ---- the file ----------------------------------------------------------------------------------

// The video as a stream over a temporary file that Windows deletes when it is closed, also if this
// process dies. In memory it would count for as long as the scene is open.
typedef struct { IStreamVtbl *lpVtbl; _Atomic long refs; HANDLE file; } File;

static HRESULT STDMETHODCALLTYPE file_query(IStream *me, REFIID iid, void **out) {
    bool known = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_ISequentialStream) || IsEqualIID(iid, &IID_IStream);
    *out = known ? me : NULL;
    if (known) IStream_AddRef(me);
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE file_add(IStream *me) { return (ULONG)atomic_fetch_add(&((File *)me)->refs, 1) + 1; }
static ULONG STDMETHODCALLTYPE file_release(IStream *me) {
    File *f = (File *)me;
    long left = atomic_fetch_sub(&f->refs, 1) - 1;
    if (!left) { CloseHandle(f->file); free(f); }
    return (ULONG)left;
}
static HRESULT STDMETHODCALLTYPE file_read(IStream *me, void *to, ULONG n, ULONG *got) {
    DWORD read = 0;
    BOOL ok = ReadFile(((File *)me)->file, to, n, &read, NULL);
    if (got) *got = read;
    return !ok ? E_FAIL : read < n ? S_FALSE : S_OK;
}
static HRESULT STDMETHODCALLTYPE file_seek(IStream *me, LARGE_INTEGER by, DWORD from, ULARGE_INTEGER *at) {
    LARGE_INTEGER now;
    if (!SetFilePointerEx(((File *)me)->file, by, &now, from)) return E_FAIL;
    if (at) at->QuadPart = (ULONGLONG)now.QuadPart;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE file_stat(IStream *me, STATSTG *s, DWORD flags) {
    (void)flags;
    LARGE_INTEGER size = {0};
    GetFileSizeEx(((File *)me)->file, &size);
    *s = (STATSTG){.type = STGTY_STREAM, .cbSize.QuadPart = (ULONGLONG)size.QuadPart, .grfMode = STGM_READ};
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE no_write(IStream *me, const void *p, ULONG n, ULONG *done) { (void)me; (void)p; (void)n; (void)done; return STG_E_ACCESSDENIED; }
static HRESULT STDMETHODCALLTYPE no_size(IStream *me, ULARGE_INTEGER n) { (void)me; (void)n; return STG_E_ACCESSDENIED; }
static HRESULT STDMETHODCALLTYPE no_copy(IStream *me, IStream *to, ULARGE_INTEGER n, ULARGE_INTEGER *a, ULARGE_INTEGER *b) { (void)me; (void)to; (void)n; (void)a; (void)b; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE no_commit(IStream *me, DWORD flags) { (void)me; (void)flags; return S_OK; }
static HRESULT STDMETHODCALLTYPE no_revert(IStream *me) { (void)me; return S_OK; }
static HRESULT STDMETHODCALLTYPE no_lock(IStream *me, ULARGE_INTEGER at, ULARGE_INTEGER n, DWORD kind) { (void)me; (void)at; (void)n; (void)kind; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE no_clone(IStream *me, IStream **out) { (void)me; *out = NULL; return E_NOTIMPL; }
static IStreamVtbl FILE_METHODS = {file_query, file_add, file_release, file_read, no_write, file_seek, no_size, no_copy, no_commit, no_revert, no_lock, no_lock, file_stat, no_clone};

static IStream *file_of(const uint8_t *bytes, size_t n) {
    static _Atomic uint32_t serial;
    WCHAR folder[MAX_PATH + 1], path[MAX_PATH + 64];
    if (!GetTempPathW(MAX_PATH + 1, folder)) return NULL;
    swprintf(path, MAX_PATH + 64, L"%lsgrafica-%lu-%u.mp4", folder, GetCurrentProcessId(), atomic_fetch_add(&serial, 1));
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    for (size_t at = 0; at < n;) {
        DWORD done = 0;
        if (!WriteFile(h, bytes + at, (DWORD)MIN(n - at, 1u << 26), &done, NULL) || !done) { CloseHandle(h); return NULL; }
        at += done;
    }
    File *f = calloc(1, sizeof *f);
    if (!f) { CloseHandle(h); return NULL; }
    SetFilePointerEx(h, (LARGE_INTEGER){0}, NULL, FILE_BEGIN);
    *f = (File){.lpVtbl = &FILE_METHODS, .file = h};
    atomic_store(&f->refs, 1);
    return (IStream *)f;
}

// ---- decoding ----------------------------------------------------------------------------------

// Reads what the decoder gives now: the size, the part that is seen and what the colors mean.
static HRESULT read_format(GVideo *v) {
    IMFMediaType *t = NULL;
    HRESULT hr = IMFSourceReader_GetCurrentMediaType(v->reader, (DWORD)STREAM, &t);
    if (FAILED(hr)) return hr;
    UINT64 size = 0;
    UINT32 matrix = 0, range = 0;
    MFVideoArea seen;
    IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &size);
    RECT part = {0, 0, (LONG)(size >> 32), (LONG)(uint32_t)size};
    if (SUCCEEDED(IMFMediaType_GetBlob(t, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&seen, sizeof seen, NULL)) && seen.Area.cx > 0 && seen.Area.cy > 0)
        part = (RECT){seen.OffsetX.value, seen.OffsetY.value, MIN(seen.OffsetX.value + seen.Area.cx, part.right), MIN(seen.OffsetY.value + seen.Area.cy, part.bottom)};
    if (FAILED(IMFMediaType_GetUINT32(t, &MF_MT_YUV_MATRIX, &matrix))) matrix = part.bottom - part.top >= 720 ? MFVideoTransferMatrix_BT709 : MFVideoTransferMatrix_BT601;
    IMFMediaType_GetUINT32(t, &MF_MT_VIDEO_NOMINAL_RANGE, &range);
    bool full = range == MFNominalRange_0_255, old = matrix == MFVideoTransferMatrix_BT601;
    AcquireSRWLockExclusive(&v->lock);
    v->part = part;
    v->space = old ? (full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601) : full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
    ReleaseSRWLockExclusive(&v->lock);
    v->width = (uint32_t)(part.right - part.left);
    v->height = (uint32_t)(part.bottom - part.top);
    IMFMediaType_Release(t);
    return part.right > part.left && part.bottom > part.top ? S_OK : MF_E_INVALIDMEDIATYPE;
}

static HRESULT open_reader(GVideo *v) {
    IMFAttributes *a = NULL;
    IMFByteStream *bytes = NULL;
    IMFMediaType *t = NULL;
    PROPVARIANT length = {0};
    HRESULT hr = F.attributes(&a, 2);
    if (SUCCEEDED(hr) && v->manager) hr = IMFAttributes_SetUnknown(a, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)v->manager);
    if (SUCCEEDED(hr)) hr = F.stream(v->file, &bytes);
    IMFAttributes *about = NULL;
    // Without a name nothing else says what is in it.
    if (SUCCEEDED(hr) && SUCCEEDED(IMFByteStream_QueryInterface(bytes, &IID_IMFAttributes, (void **)&about))) IMFAttributes_SetString(about, &MF_BYTESTREAM_CONTENT_TYPE, L"video/mp4");
    RELEASE(about);
    if (SUCCEEDED(hr)) hr = F.reader(bytes, a, &v->reader);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(v->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(v->reader, (DWORD)STREAM, TRUE);
    if (SUCCEEDED(hr)) hr = F.media_type(&t);
    if (SUCCEEDED(hr)) {
        IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
        hr = IMFSourceReader_SetCurrentMediaType(v->reader, (DWORD)STREAM, NULL, t);
    }
    if (SUCCEEDED(hr)) hr = read_format(v);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_GetPresentationAttribute(v->reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &length);
    if (SUCCEEDED(hr)) v->duration = (double)length.uhVal.QuadPart / 1e7;
    RELEASE(t); RELEASE(bytes); RELEASE(a);
    return SUCCEEDED(hr) && !(v->duration > 0) ? MF_E_INVALIDMEDIATYPE : hr;
}

static void advance(GVideo *v) {
    RELEASE(v->ahead);
    v->ahead_at = INFINITY;
    for (DWORD flags = 0; !v->ahead && !(flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR));) {
        LONGLONG at = 0;
        if (FAILED(IMFSourceReader_ReadSample(v->reader, (DWORD)STREAM, 0, NULL, &flags, &at, &v->ahead))) return;
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) read_format(v);
        if (v->ahead) v->ahead_at = (double)at / 1e7 - v->starts;
    }
}

static void step(GVideo *v, double wanted) {
    if (!v->has_begun || wanted < v->shown_at || wanted > MIN(v->ahead_at, v->duration) + FAR_AWAY) {
        PROPVARIANT at = {.vt = VT_I8, .hVal.QuadPart = (LONGLONG)((wanted + v->starts) * 1e7)};
        if (FAILED(IMFSourceReader_SetCurrentPosition(v->reader, &GUID_NULL, &at))) return;
        advance(v);
        v->shown_at = -1;
        v->has_begun = true;
    }
    IMFSample *newest = NULL;
    while (v->ahead && (v->ahead_at <= wanted || (v->shown_at < 0 && !newest))) {
        RELEASE(newest);
        newest = v->ahead;
        v->ahead = NULL;
        // The first picture stands for the moment asked for, even if it starts a little later.
        v->shown_at = MIN(v->ahead_at, wanted);
        advance(v);
    }
    if (!newest) return;
    AcquireSRWLockExclusive(&v->lock);
    IMFSample *before = v->fresh;
    v->fresh = newest;
    ReleaseSRWLockExclusive(&v->lock);
    RELEASE(before);
    atomic_store(&v->has_started, true);
}

static DWORD WINAPI run(void *context) {
    GVideo *v = context;
    F.com(NULL, COINIT_MULTITHREADED);
    v->is_open = SUCCEEDED(open_reader(v));
    if (v->is_open) {
        // Files whose pictures are not in the order of their data can start later than zero.
        advance(v);
        v->starts = isfinite(v->ahead_at) ? v->ahead_at : 0;
        v->ahead_at = 0;
        v->shown_at = -1;
        v->has_begun = v->ahead != NULL;
    }
    SetEvent(v->idle);
    double done = NAN;
    while (v->is_open) {
        WaitForSingleObject(v->woken, INFINITE);
        for (;;) {
            AcquireSRWLockExclusive(&v->lock);
            double wanted = v->wanted;
            bool is_over = v->is_over;
            if (wanted == done) SetEvent(v->idle);
            ReleaseSRWLockExclusive(&v->lock);
            if (is_over) { v->is_open = false; break; }
            if (wanted == done) break;
            step(v, wanted);
            done = wanted;
        }
    }
    RELEASE(v->ahead);
    RELEASE(v->reader);
    return 0;
}

// ---- showing -----------------------------------------------------------------------------------

// The way for systems without a video processor. The size is that of the texture.
static void convert_in_memory(GVideo *v, IMFMediaBuffer *b, RECT part, DXGI_COLOR_SPACE_TYPE space) {
    IMF2DBuffer *flat = NULL;
    IMFMediaType *t = NULL;
    BYTE *px;
    LONG row = 0;
    UINT64 size = 0;
    uint32_t w = v->texture->width, h = v->texture->height;
    uint8_t *out = malloc((size_t)w * h * 4);
    bool full = space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 || space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601;
    bool old = space == DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 || space == DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
    float kr = old ? 0.299f : 0.2126f, kb = old ? 0.114f : 0.0722f, kg = 1 - kr - kb, ky = full ? 1 : 255.0f / 219, kc = full ? 1 : 255.0f / 224, black = full ? 0 : 16;
    if (out && SUCCEEDED(IMFSourceReader_GetCurrentMediaType(v->reader, (DWORD)STREAM, &t)) && SUCCEEDED(IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &size)) &&
        SUCCEEDED(IMFMediaBuffer_QueryInterface(b, &IID_IMF2DBuffer, (void **)&flat)) && SUCCEEDED(IMF2DBuffer_Lock2D(flat, &px, &row))) {
        const uint8_t *tint = px + (size_t)row * (uint32_t)size;
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
            size_t sx = (size_t)part.left + (size_t)x * (size_t)(part.right - part.left) / w, sy = (size_t)part.top + (size_t)y * (size_t)(part.bottom - part.top) / h;
            const uint8_t *c = tint + sy / 2 * (size_t)row + sx / 2 * 2;
            float l = ((float)px[sy * (size_t)row + sx] - black) * ky, cb = ((float)c[0] - 128) * kc, cr = ((float)c[1] - 128) * kc;
            float rgb[3] = {l + 2 * (1 - kb) * cb, l - 2 * kb * (1 - kb) / kg * cb - 2 * kr * (1 - kr) / kg * cr, l + 2 * (1 - kr) * cr};
            uint8_t *to = out + ((size_t)y * w + x) * 4;
            for (int i = 0; i < 3; i++) to[i] = (uint8_t)(fminf(fmaxf(rgb[i], 0), 255) + 0.5f);
            to[3] = 255;
        }
        IMF2DBuffer_Unlock2D(flat);
        ID3D11DeviceContext4_UpdateSubresource(v->g->ctx, v->texture->tex, 0, NULL, out, w * 4, 0);
    }
    RELEASE(flat); RELEASE(t);
    free(out);
}

// Converts and shrinks on the GPU.
static void convert(GVideo *v, ID3D11Texture2D *from, UINT index, RECT part, DXGI_COLOR_SPACE_TYPE space) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(from, &d);
    if (!v->processor) {
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC c = {.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, .InputFrameRate = {30, 1}, .InputWidth = d.Width, .InputHeight = d.Height,
            .OutputFrameRate = {30, 1}, .OutputWidth = v->texture->width, .OutputHeight = v->texture->height, .Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC o = {.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
        if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(v->device, &c, &v->kinds)) || FAILED(ID3D11VideoDevice_CreateVideoProcessor(v->device, v->kinds, 0, &v->processor)) ||
            FAILED(ID3D11VideoDevice_CreateVideoProcessorOutputView(v->device, v->texture->tex, v->kinds, &o, &v->out))) return;
        ID3D11VideoContext1_VideoProcessorSetStreamAutoProcessingMode(v->ctx, v->processor, 0, FALSE);
        ID3D11VideoContext1_VideoProcessorSetOutputColorSpace1(v->ctx, v->processor, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    }
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC i = {.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D, .Texture2D = {0, index}};
    ID3D11VideoProcessorInputView *in = NULL;
    if (!v->out || FAILED(ID3D11VideoDevice_CreateVideoProcessorInputView(v->device, (ID3D11Resource *)from, v->kinds, &i, &in))) return;
    ID3D11VideoContext1_VideoProcessorSetStreamSourceRect(v->ctx, v->processor, 0, TRUE, &part);
    ID3D11VideoContext1_VideoProcessorSetStreamColorSpace1(v->ctx, v->processor, 0, space);
    D3D11_VIDEO_PROCESSOR_STREAM s = {.Enable = TRUE, .pInputSurface = in};
    ID3D11VideoContext1_VideoProcessorBlt(v->ctx, v->processor, v->out, 0, 1, &s);
    RELEASE(in);
}

// Puts the newest frames in their textures.
void grafica_videos_show(GGpu *g) {
    for (GVideo *v = g->videos; v; v = v->next) {
        AcquireSRWLockExclusive(&v->lock);
        IMFSample *fresh = v->fresh;
        RECT part = v->part;
        DXGI_COLOR_SPACE_TYPE space = v->space;
        v->fresh = NULL;
        ReleaseSRWLockExclusive(&v->lock);
        if (!fresh) continue;
        IMFMediaBuffer *b = NULL;
        IMFDXGIBuffer *on_gpu = NULL;
        ID3D11Texture2D *picture = NULL;
        UINT index = 0;
        if (SUCCEEDED(IMFSample_GetBufferByIndex(fresh, 0, &b))) {
            if (SUCCEEDED(IMFMediaBuffer_QueryInterface(b, &IID_IMFDXGIBuffer, (void **)&on_gpu)) && SUCCEEDED(IMFDXGIBuffer_GetResource(on_gpu, &IID_ID3D11Texture2D, (void **)&picture))) {
                IMFDXGIBuffer_GetSubresourceIndex(on_gpu, &index);
                convert(v, picture, index, part, space);
            } else convert_in_memory(v, b, part, space);
        }
        RELEASE(picture); RELEASE(on_gpu); RELEASE(b); RELEASE(fresh);
    }
}

// ---- what Blood calls --------------------------------------------------------------------------

static void end_video(GVideo *v) {
    if (v->thread) {
        AcquireSRWLockExclusive(&v->lock);
        v->is_over = true;
        ReleaseSRWLockExclusive(&v->lock);
        SetEvent(v->woken);
        WaitForSingleObject(v->thread, INFINITE);
        CloseHandle(v->thread);
    }
    if (v->woken) CloseHandle(v->woken);
    if (v->idle) CloseHandle(v->idle);
    RELEASE(v->fresh); RELEASE(v->out); RELEASE(v->processor); RELEASE(v->kinds); RELEASE(v->ctx); RELEASE(v->device);
    RELEASE(v->manager); RELEASE(v->file);
    free(v);
}

// Lets the decoder use the GPU of the scene, if it has a video processor too.
static void share_device(GVideo *v) {
    GGpu *g = v->g;
    ID3D11Multithread *locks = NULL;
    UINT token = 0;
    if (FAILED(ID3D11Device5_QueryInterface(g->device, &IID_ID3D11VideoDevice, (void **)&v->device)) || FAILED(ID3D11DeviceContext4_QueryInterface(g->ctx, &IID_ID3D11VideoContext1, (void **)&v->ctx))) { RELEASE(v->device); return; }
    if (SUCCEEDED(ID3D11DeviceContext4_QueryInterface(g->ctx, &IID_ID3D11Multithread, (void **)&locks))) ID3D11Multithread_SetMultithreadProtected(locks, TRUE);
    RELEASE(locks);
    if (FAILED(F.manager(&token, &v->manager)) || FAILED(IMFDXGIDeviceManager_ResetDevice(v->manager, (IUnknown *)g->device, token))) RELEASE(v->manager);
}

// Two parts: the file is opened first, and Blood decides the size from what it says.
uint32_t grafica_video(uint64_t host, const uint8_t *bytes, size_t n, uint32_t *width, uint32_t *height, double *seconds) {
    GGpu *g = G(host);
    GVideo *v = calloc(1, sizeof *v);
    if (!v || !load()) { free(v); grafica_failed(g, "Windows has no Media Foundation"); return 0; }
    v->o.kind = K_VIDEO;
    v->g = g;
    InitializeSRWLock(&v->lock);
    v->woken = CreateEventW(NULL, FALSE, FALSE, NULL);
    v->idle = CreateEventW(NULL, TRUE, FALSE, NULL);
    v->file = n ? file_of(bytes, n) : NULL;
    if (!v->file) { end_video(v); grafica_failed(g, "cannot write the temporary file"); return 0; }
    share_device(v);
    v->thread = v->woken && v->idle ? CreateThread(NULL, 0, run, v, 0, NULL) : NULL;
    bool in_time = v->thread && WaitForSingleObject(v->idle, OPEN_LIMIT) == WAIT_OBJECT_0;
    if (!in_time || !v->is_open || MAX(v->width, v->height) > MAX_SIDE) {
        end_video(v);
        grafica_failed(g, in_time ? "Windows cannot play this video" : "the video took too long to open");
        return 0;
    }
    *width = v->width;
    *height = v->height;
    *seconds = v->duration;
    uint32_t ident = grafica_add(g, v, K_VIDEO);
    if (!ident) end_video(v);
    return ident;
}

int32_t grafica_video_start(uint64_t host, uint32_t ident, uint32_t texture, uint32_t width, uint32_t height) {
    GGpu *g = G(host);
    GVideo *v = find(g, ident, K_VIDEO);
    GTexture *t = find(g, texture, K_TEXTURE);
    if (!v || !t || v->texture || t->chain || t->is_target || t->depth != 1 || !width || !height || MAX(width, height) > MAX_SIDE) return grafica_failed(g, "not a new video");
    D3D11_TEXTURE2D_DESC d = {width, height, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Resource *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    HRESULT hr = ID3D11Device5_CreateTexture2D(g->device, &d, NULL, (ID3D11Texture2D **)&tex);
    if (SUCCEEDED(hr)) hr = ID3D11Device5_CreateShaderResourceView(g->device, tex, NULL, &srv);
    if (FAILED(hr)) { RELEASE(tex); return grafica_failed_with(g, "not enough memory for a texture", hr); }
    // Transparent until the first frame.
    ID3D11RenderTargetView *view = NULL;
    if (SUCCEEDED(ID3D11Device5_CreateRenderTargetView(g->device, tex, NULL, &view))) ID3D11DeviceContext4_ClearRenderTargetView(g->ctx, view, (const float[4]){0});
    RELEASE(view);
    RELEASE(t->srv); RELEASE(t->tex);
    t->tex = tex;
    t->srv = srv;
    t->format = F_BGRA8;
    t->width = width;
    t->height = height;
    v->texture = t;
    v->next = g->videos;
    g->videos = v;
    return 0;
}

void grafica_video_request(uint64_t host, uint32_t ident, double seconds) {
    GVideo *v = find(G(host), ident, K_VIDEO);
    if (!v || !v->texture) return;
    AcquireSRWLockExclusive(&v->lock);
    v->wanted = seconds;
    ResetEvent(v->idle);
    ReleaseSRWLockExclusive(&v->lock);
    SetEvent(v->woken);
}

int32_t grafica_video_started(uint64_t host, uint32_t ident) {
    GVideo *v = find(G(host), ident, K_VIDEO);
    return v && atomic_load(&v->has_started);
}

void grafica_videos_wait(uint64_t host) {
    for (GVideo *v = G(host)->videos; v; v = v->next) WaitForSingleObject(v->idle, WAIT_LIMIT);
}

void grafica_video_free(uint64_t host, uint32_t ident) {
    GGpu *g = G(host);
    GVideo *v = find(g, ident, K_VIDEO);
    if (!v) return;
    for (GVideo **at = &g->videos; *at; at = &(*at)->next) if (*at == v) { *at = v->next; break; }
    grafica_drop(g, ident);
    end_video(v);
}

// Before the device goes: the decoders use it.
void grafica_videos_end(GGpu *g) {
    for (uint32_t i = 0; i < g->count; i++) {
        GObject *o = g->slots[i];
        if (!o || o->kind != K_VIDEO) continue;
        g->slots[i] = NULL;
        end_video((GVideo *)o);
    }
    g->videos = NULL;
}
