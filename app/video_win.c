// Videos: the media engine of Windows decodes them on the GPU and presents them itself, through a
// surface that DirectComposition shows on every display. No frame passes through this process.
#include "system_win.h"
#include <mfapi.h>
#include <mfmediaengine.h>

static struct {
    IMFMediaEngine *engine;
    IMFMediaEngineEx *more;
    ID3D11Device *device;
    IMFDXGIDeviceManager *manager;
    HANDLE opened;               // it knows its size, or it failed
    _Atomic bool ready, failed;
    bool plays, unmuted;
} V;

// The engine tells of its events in threads of its own.
static HRESULT STDMETHODCALLTYPE query(IMFMediaEngineNotify *me, REFIID iid, void **out) {
    bool known = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IMFMediaEngineNotify);
    *out = known ? me : NULL;
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE count(IMFMediaEngineNotify *me) { (void)me; return 1; }
static HRESULT STDMETHODCALLTYPE event(IMFMediaEngineNotify *me, DWORD what, DWORD_PTR a, DWORD b) {
    (void)me; (void)a; (void)b;
    switch (what) {
    case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA: SetEvent(V.opened); break;
    case MF_MEDIA_ENGINE_EVENT_ERROR: atomic_store(&V.failed, true); SetEvent(V.opened); fondo_wake(); break;
    case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY: atomic_store(&V.ready, true); fondo_wake(); break;
    default: break;
    }
    return S_OK;
}
static IMFMediaEngineNotifyVtbl EVENTS = {query, count, count, event};
static IMFMediaEngineNotify G_events = {&EVENTS};

int32_t movie_open(const uint8_t *path, size_t n, uint32_t *w, uint32_t *h) {
    // The engine wants a BSTR: its length in bytes goes before the text.
    static struct { uint32_t pad, bytes; WCHAR text[2048]; } url;
    if (!fondo_text(path, n, url.text, 2048)) return E_UNREADABLE;
    for (WCHAR *c = url.text; *c; c++) if (*c == L'/') *c = L'\\';
    if (GetFileAttributesW(url.text) == INVALID_FILE_ATTRIBUTES) return E_UNREADABLE;
    url.bytes = (uint32_t)wcslen(url.text) * 2;

    HMODULE plat = fondo_library(L"mfplat.dll"), d3d = fondo_library(L"d3d11.dll");
    __typeof__(MFStartup) *start = plat ? (void *)GetProcAddress(plat, "MFStartup") : NULL;
    __typeof__(MFCreateAttributes) *new_attributes = plat ? (void *)GetProcAddress(plat, "MFCreateAttributes") : NULL;
    __typeof__(MFCreateDXGIDeviceManager) *new_manager = plat ? (void *)GetProcAddress(plat, "MFCreateDXGIDeviceManager") : NULL;
    PFN_D3D11_CREATE_DEVICE create = d3d ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(d3d, "D3D11CreateDevice") : NULL;
    if (!start || !new_attributes || !new_manager || !create || FAILED(start(MF_VERSION, MFSTARTUP_FULL))) return E_BAD_VIDEO;

    UINT token = 0;
    ID3D11Multithread *locks = NULL;
    IMFAttributes *a = NULL;
    IMFMediaEngineClassFactory *factory = NULL;
    V.opened = CreateEventW(NULL, FALSE, FALSE, NULL);
    HRESULT hr = create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &V.device, NULL, NULL);
    if (FAILED(hr)) hr = create(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &V.device, NULL, NULL);
    if (SUCCEEDED(hr)) hr = ID3D11Device_QueryInterface(V.device, &IID_ID3D11Multithread, (void **)&locks);
    if (SUCCEEDED(hr)) ID3D11Multithread_SetMultithreadProtected(locks, TRUE);
    if (SUCCEEDED(hr)) hr = new_manager(&token, &V.manager);
    if (SUCCEEDED(hr)) hr = IMFDXGIDeviceManager_ResetDevice(V.manager, (IUnknown *)V.device, token);
    if (SUCCEEDED(hr)) hr = new_attributes(&a, 4);
    if (SUCCEEDED(hr)) hr = IMFAttributes_SetUnknown(a, &MF_MEDIA_ENGINE_CALLBACK, (IUnknown *)&G_events);
    if (SUCCEEDED(hr)) hr = IMFAttributes_SetUnknown(a, &MF_MEDIA_ENGINE_DXGI_MANAGER, (IUnknown *)V.manager);
    if (SUCCEEDED(hr)) hr = IMFAttributes_SetUINT32(a, &MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    if (SUCCEEDED(hr)) hr = S.CoCreateInstance(&CLSID_MFMediaEngineClassFactory, NULL, CLSCTX_ALL, &IID_IMFMediaEngineClassFactory, (void **)&factory);
    if (SUCCEEDED(hr)) hr = IMFMediaEngineClassFactory_CreateInstance(factory, 0, a, &V.engine);
    if (SUCCEEDED(hr)) hr = IMFMediaEngine_QueryInterface(V.engine, &IID_IMFMediaEngineEx, (void **)&V.more);
    if (SUCCEEDED(hr)) hr = IMFMediaEngineEx_EnableWindowlessSwapchainMode(V.more, TRUE);
    if (SUCCEEDED(hr)) {
        IMFMediaEngine_SetMuted(V.engine, TRUE);
        IMFMediaEngine_SetLoop(V.engine, TRUE);
        IMFMediaEngine_SetPreload(V.engine, MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC);
        // Nobody asks for the position.
        IMFMediaEngineEx_EnableTimeUpdateTimer(V.more, FALSE);
        hr = IMFMediaEngine_SetSource(V.engine, url.text);
    }
    RELEASE(factory); RELEASE(a); RELEASE(locks);
    DWORD cx = 0, cy = 0;
    if (FAILED(hr) || WaitForSingleObject(V.opened, 15000) != WAIT_OBJECT_0 || movie_has_failed() || !IMFMediaEngine_HasVideo(V.engine) ||
        FAILED(IMFMediaEngine_GetNativeVideoSize(V.engine, &cx, &cy)) || !cx || !cy) {
        // A page may still play it, and then nothing of this stays.
        if (V.engine) IMFMediaEngine_Shutdown(V.engine);
        RELEASE(V.more); RELEASE(V.engine); RELEASE(V.manager); RELEASE(V.device);
        return E_BROKEN_VIDEO;
    }
    *w = cx;
    *h = cy;
    return 0;
}

ID3D11Device *movie_device(void) { return V.device; }

bool movie_is_ready(void) { return atomic_load(&V.ready); }
bool movie_has_failed(void) { return atomic_load(&V.failed); }

void movie_play(bool on) {
    if (!V.engine || V.plays == on) return;
    V.plays = on;
    if (on) IMFMediaEngine_Play(V.engine); else IMFMediaEngine_Pause(V.engine);
}

void movie_sound(double volume) {
    if (!V.engine) return;
    IMFMediaEngine_SetMuted(V.engine, volume <= 0);
    if (volume > 0) IMFMediaEngine_SetVolume(V.engine, volume);
}

void movie_rate(double rate) {
    if (!V.engine) return;
    IMFMediaEngine_SetDefaultPlaybackRate(V.engine, rate);
    IMFMediaEngine_SetPlaybackRate(V.engine, rate);
}

HANDLE movie_surface(uint32_t w, uint32_t h) {
    RECT all = {0, 0, (LONG)w, (LONG)h};
    MFARGB black = {0, 0, 0, 255};
    HANDLE surface = NULL;
    if (FAILED(IMFMediaEngineEx_UpdateVideoStream(V.more, NULL, &all, &black)) || FAILED(IMFMediaEngineEx_GetVideoSwapchainHandle(V.more, &surface))) return NULL;
    return surface;
}
