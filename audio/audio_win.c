// WASAPI, Media Foundation and media sessions bridge. As in `audio_mac.m`, it keeps slow calls off the
// caller's thread and reports raw data; what to listen to, ask or play is decided in Blood. Every
// `audio_*` function is called from one thread. Libraries are opened by name when they are needed: a
// scene without sound pays for none, and the process of the scripts must not import them.
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <propidl.h>
#include <roapi.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>
#include <windows.media.control.h>
#include <windows.storage.streams.h>
#include <winstring.h>

#define RELEASE(o) do { if (o) { ((IUnknown *)(o))->lpVtbl->Release((IUnknown *)(o)); (o) = NULL; } } while (0)
#define MIN(a, b) ((a) < (b) ? (a) : (b))

// No library of the SDK has the identifiers of these headers.
const CLSID CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
const IID IID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
const IID IID_IActivateAudioInterfaceCompletionHandler = {0x41D949AB, 0x9862, 0x444A, {0x80, 0xF6, 0xC2, 0x61, 0x33, 0x4D, 0xA5, 0xEB}};
const IID IID_IAudioSessionManager2 = {0x77AA99A0, 0x1BD6, 0x484F, {0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F}};
const IID IID_IAudioSessionControl2 = {0xBFB7FF88, 0x7239, 0x4FC9, {0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D}};
const IID IID_IAudioMeterInformation = {0xC02216F6, 0x8C67, 0x4B5B, {0x9D, 0x00, 0xD0, 0x08, 0xE7, 0x3E, 0x00, 0x64}};
const IID IID_IAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
const IID IID_IAudioCaptureClient = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
const IID IID_IAudioRenderClient = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
const IID IID_IAudioStreamVolume = {0x93014887, 0x242D, 0x4068, {0x8A, 0x15, 0xCF, 0x5E, 0x93, 0xB9, 0x0F, 0xE3}};
static const IID IID_ManagerStatics = {0x2050C4EE, 0x11A0, 0x57DE, {0xAE, 0xD7, 0xC9, 0x7C, 0x70, 0x33, 0x82, 0x45}};

// ---- libraries -------------------------------------------------------------------------------

static struct {
    __typeof__(CoIncrementMTAUsage) *IncrementMTAUsage;
    __typeof__(CoCreateInstance) *CreateInstance;
    __typeof__(CoTaskMemFree) *TaskMemFree;
    __typeof__(CreateStreamOnHGlobal) *StreamOnHGlobal;
    __typeof__(RoGetActivationFactory) *GetActivationFactory;
    __typeof__(WindowsCreateString) *CreateString;
    __typeof__(WindowsDeleteString) *DeleteString;
    __typeof__(WindowsGetStringRawBuffer) *StringText;
} Co;

static HMODULE library(const WCHAR *name) { return LoadLibraryExW(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32); }

// COM in every thread, without a window: the multithreaded apartment lives as long as the process.
static bool com(void) {
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    if (!Co.IncrementMTAUsage) {
        HMODULE m = library(L"combase.dll");
        if (m) {
            Co.CreateInstance = (void *)GetProcAddress(m, "CoCreateInstance");
            Co.TaskMemFree = (void *)GetProcAddress(m, "CoTaskMemFree");
            Co.StreamOnHGlobal = (void *)GetProcAddress(m, "CreateStreamOnHGlobal");
            Co.GetActivationFactory = (void *)GetProcAddress(m, "RoGetActivationFactory");
            Co.CreateString = (void *)GetProcAddress(m, "WindowsCreateString");
            Co.DeleteString = (void *)GetProcAddress(m, "WindowsDeleteString");
            Co.StringText = (void *)GetProcAddress(m, "WindowsGetStringRawBuffer");
            __typeof__(CoIncrementMTAUsage) *more = (void *)GetProcAddress(m, "CoIncrementMTAUsage");
            CO_MTA_USAGE_COOKIE cookie;
            if (more && SUCCEEDED(more(&cookie))) Co.IncrementMTAUsage = more;
        }
    }
    bool ok = Co.IncrementMTAUsage != NULL;
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

// ---- handles ---------------------------------------------------------------------------------

enum { K_TAP = 1, K_TOOL, K_TRACK, K_VOICE };

// What starts every object that Blood holds. Threads hold references of their own.
typedef struct { _Atomic int32_t refs; int32_t kind; uint64_t handle; void (*end)(void *); } Object;

static struct { Object **all; size_t n, cap; uint64_t last; } G_objects;

static void *make(size_t size, int32_t kind, void (*end)(void *)) {
    Object *o = calloc(1, size);
    if (o) { atomic_store(&o->refs, 1); o->kind = kind; o->end = end; }
    return o;
}

static void *hold(void *object) { atomic_fetch_add(&((Object *)object)->refs, 1); return object; }

static void drop(void *object) {
    Object *o = object;
    if (o && atomic_fetch_sub(&o->refs, 1) == 1) { o->end(o); free(o); }
}

// Gives the object to Blood.
static uint64_t keep(void *object) {
    if (!object) return 0;
    if (G_objects.n == G_objects.cap) {
        size_t cap = G_objects.cap ? G_objects.cap * 2 : 16;
        Object **all = realloc(G_objects.all, cap * sizeof *all);
        if (!all) { drop(object); return 0; }
        G_objects.all = all;
        G_objects.cap = cap;
    }
    G_objects.all[G_objects.n++] = object;
    return ((Object *)object)->handle = ++G_objects.last;
}

static void *find(uint64_t handle, int32_t kind) {
    for (size_t i = 0; i < G_objects.n; i++) if (G_objects.all[i]->handle == handle) return G_objects.all[i]->kind == kind ? G_objects.all[i] : NULL;
    return NULL;
}

static void forget(void *object) {
    for (size_t i = 0; i < G_objects.n; i++) if (G_objects.all[i] == object) {
        G_objects.all[i] = G_objects.all[--G_objects.n];
        drop(object);
        return;
    }
}

// ---- time ------------------------------------------------------------------------------------

double audio_now(void) {
    static LARGE_INTEGER rate;
    LARGE_INTEGER t;
    if (!rate.QuadPart) QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)rate.QuadPart;
}

void audio_wait(double time) { Sleep(time > 0 ? (DWORD)(time * 1000) : 0); }

// ---- processes -------------------------------------------------------------------------------

typedef struct { uint32_t object; int32_t pid; } AudioProcess;
typedef struct { uint32_t own, output, count, pad; } AudioScan;
enum { MAX_PROCESSES = 512 };

static SRWLOCK G_scan_lock = SRWLOCK_INIT;
static AudioScan G_scan;
static AudioProcess G_running[MAX_PROCESSES];
static uint64_t G_scan_done, G_scan_asked;

static IMMDeviceEnumerator *devices(void) {
    IMMDeviceEnumerator *e = NULL;
    if (com()) Co.CreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&e);
    return e;
}

// Calls `each` with every session of sound that plays, on every output.
static void sessions(void (*each)(IAudioSessionControl2 *, DWORD, void *), void *with) {
    IMMDeviceEnumerator *e = devices();
    IMMDeviceCollection *list = NULL;
    UINT count = 0;
    if (e) IMMDeviceEnumerator_EnumAudioEndpoints(e, eRender, DEVICE_STATE_ACTIVE, &list);
    if (list) IMMDeviceCollection_GetCount(list, &count);
    for (UINT i = 0; i < count; i++) {
        IMMDevice *device = NULL;
        IAudioSessionManager2 *manager = NULL;
        IAudioSessionEnumerator *all = NULL;
        int n = 0;
        if (SUCCEEDED(IMMDeviceCollection_Item(list, i, &device))) IMMDevice_Activate(device, &IID_IAudioSessionManager2, CLSCTX_ALL, NULL, (void **)&manager);
        if (manager) IAudioSessionManager2_GetSessionEnumerator(manager, &all);
        if (all) IAudioSessionEnumerator_GetCount(all, &n);
        for (int k = 0; k < n; k++) {
            IAudioSessionControl *one = NULL;
            IAudioSessionControl2 *more = NULL;
            AudioSessionState state = AudioSessionStateInactive;
            DWORD pid = 0;
            if (SUCCEEDED(IAudioSessionEnumerator_GetSession(all, k, &one)) && SUCCEEDED(IAudioSessionControl_GetState(one, &state)) && state == AudioSessionStateActive &&
                SUCCEEDED(IAudioSessionControl_QueryInterface(one, &IID_IAudioSessionControl2, (void **)&more)) &&
                SUCCEEDED(IAudioSessionControl2_GetProcessId(more, &pid)) && pid) each(more, pid, with);
            RELEASE(more);
            RELEASE(one);
        }
        RELEASE(all);
        RELEASE(manager);
        RELEASE(device);
    }
    RELEASE(list);
    RELEASE(e);
}

// The program that a sound belongs to: a page sounds in a process of WebView2, below the one that shows
// it.
static DWORD owner_of(DWORD pid) {
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return pid;
    for (int depth = 0; depth < 8; depth++) {
        PROCESSENTRY32W p = {.dwSize = sizeof p};
        DWORD parent = 0;
        for (BOOL more = Process32FirstW(all, &p); more; more = Process32NextW(all, &p))
            if (p.th32ProcessID == pid) { if (!_wcsicmp(p.szExeFile, L"msedgewebview2.exe")) parent = p.th32ParentProcessID; break; }
        if (!parent) break;
        pid = parent;
    }
    CloseHandle(all);
    return pid;
}

typedef struct { AudioScan s; AudioProcess running[MAX_PROCESSES]; } Found;

static void note_process(IAudioSessionControl2 *session, DWORD pid, void *with) {
    (void)session;
    Found *f = with;
    pid = owner_of(pid);
    if (pid == GetCurrentProcessId()) f->s.own = pid;
    for (uint32_t i = 0; i < f->s.count; i++) if (f->running[i].object == pid) return;
    if (f->s.count < MAX_PROCESSES) f->running[f->s.count++] = (AudioProcess){pid, (int32_t)pid};
}

static uint32_t output_device(void) {
    IMMDeviceEnumerator *e = devices();
    IMMDevice *device = NULL;
    LPWSTR name = NULL;
    uint32_t hash = 0;
    if (e && SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(e, eRender, eConsole, &device)) && SUCCEEDED(IMMDevice_GetId(device, &name))) {
        hash = 2166136261u;
        for (WCHAR *c = name; *c; c++) hash = (hash ^ *c) * 16777619u;
        Co.TaskMemFree(name);
    }
    RELEASE(device);
    RELEASE(e);
    return hash;
}

static void CALLBACK scan(PTP_CALLBACK_INSTANCE instance, void *number) {
    (void)instance;
    Found *f = calloc(1, sizeof *f);
    if (f) { sessions(note_process, f); f->s.output = output_device(); }
    AcquireSRWLockExclusive(&G_scan_lock);
    G_scan = f ? f->s : (AudioScan){0};
    if (f) memcpy(G_running, f->running, f->s.count * sizeof *f->running);
    G_scan_done = (uint64_t)(uintptr_t)number;
    ReleaseSRWLockExclusive(&G_scan_lock);
    free(f);
}

// Returns the number of the scan that will answer; one already in progress is shared.
uint64_t audio_scan(void) {
    AcquireSRWLockShared(&G_scan_lock);
    bool busy = G_scan_asked != G_scan_done;
    ReleaseSRWLockShared(&G_scan_lock);
    if (busy) return G_scan_asked;
    uint64_t number = ++G_scan_asked;
    if (!TrySubmitThreadpoolCallback(scan, (void *)(uintptr_t)number, NULL)) scan(NULL, (void *)(uintptr_t)number);
    return number;
}

// The processes with output running, once scan `number` has finished.
int32_t audio_scanned(uint64_t number, AudioScan *out, AudioProcess *list, size_t cap) {
    AcquireSRWLockShared(&G_scan_lock);
    bool ready = G_scan_done >= number;
    if (ready) {
        *out = G_scan;
        if (out->count > cap) out->count = (uint32_t)cap;
        memcpy(list, G_running, out->count * sizeof *list);
    }
    ReleaseSRWLockShared(&G_scan_lock);
    return ready;
}

int32_t audio_own_pid(void) { return (int32_t)GetCurrentProcessId(); }

// With `/` between folders, as Blood reads it.
size_t audio_process_path(int32_t pid, uint8_t *out, size_t cap) {
    WCHAR path[2048];
    DWORD n = 2048;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    bool ok = p && QueryFullProcessImageNameW(p, 0, path, &n);
    if (p) CloseHandle(p);
    if (!ok) return 0;
    for (DWORD i = 0; i < n; i++) if (path[i] == L'\\') path[i] = L'/';
    int size = WideCharToMultiByte(CP_UTF8, 0, path, (int)n, (char *)out, (int)MIN(cap, 1u << 20), NULL, NULL);
    return size > 0 ? (size_t)size : 0;
}

// Programs are told apart by the names of their files here.
size_t audio_bundle_id(const uint8_t *path, size_t n, uint8_t *out, size_t cap) { (void)path; (void)n; (void)out; (void)cap; return 0; }

// Names of the running processes, each ended by a zero byte.
size_t audio_process_names(uint8_t *out, size_t cap) {
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W p = {.dwSize = sizeof p};
    size_t used = 0;
    for (BOOL more = Process32FirstW(all, &p); more; more = Process32NextW(all, &p)) {
        char name[MAX_PATH * 3];
        int n = WideCharToMultiByte(CP_UTF8, 0, p.szExeFile, -1, name, sizeof name, NULL, NULL);
        if (n <= 1 || used + (size_t)n > cap) continue;
        memcpy(out + used, name, (size_t)n);
        used += (size_t)n;
    }
    CloseHandle(all);
    return used;
}

// ---- listening -------------------------------------------------------------------------------

enum { TAP_OPENING, TAP_RUNNING, TAP_FAILED };
enum { STEP_SYSTEM = 1, STEP_TAP, STEP_FORMAT, STEP_DEVICE, STEP_PROC, STEP_START };
enum { TAP_RATE = 48000, MAX_METERS = 64 };

typedef struct { int32_t state, step, code; uint32_t rate; } AudioTapState;

// Windows tells here that the capture that leaves this process out is ready.
typedef struct { IActivateAudioInterfaceCompletionHandlerVtbl *lpVtbl; _Atomic long refs; _Atomic bool done; } Ready;

static HRESULT STDMETHODCALLTYPE ready_query(IActivateAudioInterfaceCompletionHandler *me, REFIID iid, void **out) {
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IAgileObject) && !IsEqualIID(iid, &IID_IActivateAudioInterfaceCompletionHandler)) { *out = NULL; return E_NOINTERFACE; }
    atomic_fetch_add(&((Ready *)me)->refs, 1);
    *out = me;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE ready_add(IActivateAudioInterfaceCompletionHandler *me) { return (ULONG)atomic_fetch_add(&((Ready *)me)->refs, 1) + 1; }
static ULONG STDMETHODCALLTYPE ready_release(IActivateAudioInterfaceCompletionHandler *me) {
    long left = atomic_fetch_sub(&((Ready *)me)->refs, 1) - 1;
    if (!left) free(me);
    return (ULONG)left;
}
static HRESULT STDMETHODCALLTYPE ready_done(IActivateAudioInterfaceCompletionHandler *me, IActivateAudioInterfaceAsyncOperation *op) {
    (void)op;
    atomic_store(&((Ready *)me)->done, true);
    return S_OK;
}
static IActivateAudioInterfaceCompletionHandlerVtbl READY = {ready_query, ready_add, ready_release, ready_done};

// The sound of everything but this process, or, when only some processes matter, how loud they are:
// Windows knows that without capturing anything.
typedef struct {
    Object o;
    AudioTapState info;
    Ready *ready;
    IActivateAudioInterfaceAsyncOperation *opening;
    IAudioClient *client;
    IAudioCaptureClient *capture;
    bool measures, looked;
    uint32_t pids[MAX_METERS];
    IAudioMeterInformation *meters[MAX_METERS];
    size_t pid_n, meter_n;
} Tap;

static void tap_end(void *object) {
    Tap *t = object;
    if (t->client) IAudioClient_Stop(t->client);
    RELEASE(t->capture);
    RELEASE(t->client);
    RELEASE(t->opening);
    RELEASE(t->ready);
    for (size_t i = 0; i < t->meter_n; i++) RELEASE(t->meters[i]);
}

static void tap_fail(Tap *t, int32_t step, HRESULT code) { t->info = (AudioTapState){TAP_FAILED, step, (int32_t)code, 0}; }

// Listens only to the processes in `ids`, or to everything but this one and its children.
uint64_t audio_tap_open(const uint32_t *ids, size_t n, int32_t only) {
    Tap *t = make(sizeof *t, K_TAP, tap_end);
    if (!t) return 0;
    if (only) {
        t->measures = true;
        t->pid_n = MIN(n, MAX_METERS);
        memcpy(t->pids, ids, t->pid_n * sizeof *ids);
        t->info = (AudioTapState){TAP_RUNNING, 0, 0, TAP_RATE};
        return keep(t);
    }
    HMODULE m = com() ? library(L"mmdevapi.dll") : NULL;
    __typeof__(ActivateAudioInterfaceAsync) *activate = m ? (void *)GetProcAddress(m, "ActivateAudioInterfaceAsync") : NULL;
    t->ready = activate ? calloc(1, sizeof *t->ready) : NULL;
    if (!t->ready) { tap_fail(t, STEP_SYSTEM, E_NOTIMPL); return keep(t); }
    t->ready->lpVtbl = &READY;
    atomic_store(&t->ready->refs, 1);
    AUDIOCLIENT_ACTIVATION_PARAMS wanted = {.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK,
        .ProcessLoopbackParams = {GetCurrentProcessId(), PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE}};
    PROPVARIANT params = {0};
    params.vt = VT_BLOB;
    params.blob.cbSize = sizeof wanted;
    params.blob.pBlobData = (BYTE *)&wanted;
    HRESULT hr = activate(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, &IID_IAudioClient, &params, (IActivateAudioInterfaceCompletionHandler *)t->ready, &t->opening);
    if (FAILED(hr)) tap_fail(t, STEP_TAP, hr);
    return keep(t);
}

static void tap_start(Tap *t) {
    HRESULT made = E_FAIL;
    IUnknown *client = NULL;
    HRESULT hr = IActivateAudioInterfaceAsyncOperation_GetActivateResult(t->opening, &made, &client);
    RELEASE(t->opening);
    if (SUCCEEDED(hr)) hr = made;
    if (SUCCEEDED(hr)) hr = IUnknown_QueryInterface(client, &IID_IAudioClient, (void **)&t->client);
    RELEASE(client);
    if (FAILED(hr)) { tap_fail(t, STEP_DEVICE, hr); return; }
    WAVEFORMATEX f = {WAVE_FORMAT_IEEE_FLOAT, 2, TAP_RATE, TAP_RATE * 8, 8, 32, 0};
    // A fifth of a second waits in it, and it is read once per frame: no thread and no event.
    hr = IAudioClient_Initialize(t->client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, &f, NULL);
    if (FAILED(hr)) { tap_fail(t, STEP_FORMAT, hr); return; }
    hr = IAudioClient_GetService(t->client, &IID_IAudioCaptureClient, (void **)&t->capture);
    if (FAILED(hr)) { tap_fail(t, STEP_PROC, hr); return; }
    hr = IAudioClient_Start(t->client);
    if (FAILED(hr)) { tap_fail(t, STEP_START, hr); return; }
    t->info = (AudioTapState){TAP_RUNNING, STEP_START, 0, TAP_RATE};
}

void audio_tap_state(uint64_t handle, AudioTapState *out) {
    Tap *t = find(handle, K_TAP);
    if (!t) { *out = (AudioTapState){TAP_FAILED, 0, 0, 0}; return; }
    if (t->info.state == TAP_OPENING && t->opening && atomic_load(&t->ready->done)) tap_start(t);
    *out = t->info;
}

static void note_meter(IAudioSessionControl2 *session, DWORD pid, void *with) {
    Tap *t = with;
    pid = owner_of(pid);
    for (size_t i = 0; i < t->pid_n; i++) if (t->pids[i] == pid) {
        if (t->meter_n < MAX_METERS && SUCCEEDED(IAudioSessionControl2_QueryInterface(session, &IID_IAudioMeterInformation, (void **)&t->meters[t->meter_n]))) t->meter_n++;
        return;
    }
}

// Moves the interleaved stereo samples received since the last call to `out`. Measured processes give
// one sample: the loudest one that they are playing.
size_t audio_tap_read(uint64_t handle, float *out, size_t cap) {
    Tap *t = find(handle, K_TAP);
    if (!t || t->info.state != TAP_RUNNING) return 0;
    if (t->measures) {
        if (!t->looked) { t->looked = true; sessions(note_meter, t); }
        float most = 0, one = 0;
        for (size_t i = 0; i < t->meter_n; i++) if (SUCCEEDED(IAudioMeterInformation_GetPeakValue(t->meters[i], &one)) && one > most) most = one;
        if (cap) *out = most;
        return MIN(cap, 1);
    }
    size_t used = 0;
    UINT32 frames = 0;
    HRESULT hr;
    while (SUCCEEDED(hr = IAudioCaptureClient_GetNextPacketSize(t->capture, &frames)) && frames) {
        BYTE *data;
        DWORD flags;
        if (FAILED(hr = IAudioCaptureClient_GetBuffer(t->capture, &data, &frames, &flags, NULL, NULL))) break;
        size_t n = MIN((size_t)frames * 2, cap - used);
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT) memset(out + used, 0, n * sizeof *out);
        else memcpy(out + used, data, n * sizeof *out);
        used += n;
        IAudioCaptureClient_ReleaseBuffer(t->capture, frames);
    }
    if (FAILED(hr)) tap_fail(t, STEP_DEVICE, hr);
    return used;
}

void audio_tap_close(uint64_t handle) {
    Tap *t = find(handle, K_TAP);
    if (t) forget(t);
}

// ---- media sessions --------------------------------------------------------------------------

enum { TOOL_RUNNING, TOOL_DONE, TOOL_FAILED };

// The names of the headers, shorter.
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionManager Manager;
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionManagerStatics ManagerStatics;
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSession Session;
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionMediaProperties Properties;
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionPlaybackInfo PlaybackInfo;
typedef __x_ABI_CWindows_CMedia_CControl_CIGlobalSystemMediaTransportControlsSessionTimelineProperties Timeline;
typedef __FIVectorView_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSession Sessions;

// Blood asks these as it asks programs on macOS: `media ask`, `media cover APP`, and `media -e SCRIPT` with
// the same words that a player takes there: `tell application "APP" to play|pause|playpause|next track|previous track`.
typedef struct {
    Object o;
    _Atomic int32_t state;
    _Atomic bool stop;
    char order[16];
    WCHAR app[256];
    double end, ended;
    uint8_t *output;
    size_t n, cap, max;
} Tool;

static _Atomic bool G_notified;
static SRWLOCK G_media_lock = SRWLOCK_INIT;
static Manager *G_manager;

// One object that hears every event of the sessions: all of its handlers have the same shape, and only
// matter as a sign that something changed.
typedef struct { void **lpVtbl; } Listener;
static HRESULT STDMETHODCALLTYPE heard_query(Listener *me, REFIID iid, void **out) { (void)iid; *out = me; return S_OK; }
static ULONG STDMETHODCALLTYPE heard_count(Listener *me) { (void)me; return 1; }
static HRESULT STDMETHODCALLTYPE heard(Listener *me, void *sender, void *args) {
    (void)me; (void)sender; (void)args;
    atomic_store(&G_notified, true);
    return S_OK;
}
static void *HEARD[] = {(void *)heard_query, (void *)heard_count, (void *)heard_count, (void *)heard};
static Listener G_listener = {HEARD};

static void tool_end(void *object) { free(((Tool *)object)->output); }

static bool put(Tool *t, const void *data, size_t n) {
    if (t->n + n > t->max) return false;
    if (t->n + n > t->cap) {
        size_t cap = t->cap ? t->cap : 4096;
        while (cap < t->n + n) cap *= 2;
        uint8_t *grown = realloc(t->output, cap);
        if (!grown) return false;
        t->output = grown;
        t->cap = cap;
    }
    memcpy(t->output + t->n, data, n);
    t->n += n;
    return true;
}

// Waits for an operation of the system. Takes nothing.
static bool done(Tool *t, void *op) {
    IAsyncInfo *info = NULL;
    AsyncStatus status = Started;
    if (!op || FAILED(IUnknown_QueryInterface((IUnknown *)op, &IID_IAsyncInfo, (void **)&info))) return false;
    while (SUCCEEDED(info->lpVtbl->get_Status(info, &status)) && status == Started) {
        if (atomic_load(&t->stop) || audio_now() >= t->end) { info->lpVtbl->Cancel(info); break; }
        Sleep(5);
    }
    RELEASE(info);
    return status == Completed;
}

static Manager *manager(Tool *t) {
    if (G_manager) return G_manager;
    HSTRING name = NULL;
    ManagerStatics *statics = NULL;
    __FIAsyncOperation_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSessionManager *op = NULL;
    const WCHAR *class = RuntimeClass_Windows_Media_Control_GlobalSystemMediaTransportControlsSessionManager;
    if (SUCCEEDED(Co.CreateString(class, (UINT32)wcslen(class), &name)))
        Co.GetActivationFactory(name, &IID_ManagerStatics, (void **)&statics);
    if (statics) statics->lpVtbl->RequestAsync(statics, &op);
    if (done(t, op)) op->lpVtbl->GetResults(op, &G_manager);
    RELEASE(op);
    RELEASE(statics);
    Co.DeleteString(name);
    if (G_manager) {
        EventRegistrationToken token;
        G_manager->lpVtbl->add_SessionsChanged(G_manager, (void *)&G_listener, &token);
        G_manager->lpVtbl->add_CurrentSessionChanged(G_manager, (void *)&G_listener, &token);
    }
    return G_manager;
}

static Sessions *all_sessions(Tool *t, UINT32 *count) {
    Sessions *list = NULL;
    Manager *m = manager(t);
    *count = 0;
    if (m && SUCCEEDED(m->lpVtbl->GetSessions(m, &list)) && list) list->lpVtbl->get_Size(list, count);
    return list;
}

static Properties *properties(Tool *t, Session *s) {
    __FIAsyncOperation_1_Windows__CMedia__CControl__CGlobalSystemMediaTransportControlsSessionMediaProperties *op = NULL;
    Properties *p = NULL;
    s->lpVtbl->TryGetMediaPropertiesAsync(s, &op);
    if (done(t, op)) op->lpVtbl->GetResults(op, &p);
    RELEASE(op);
    return p;
}

// Takes the string. Control characters separate the fields, so none stays in them.
static bool put_string(Tool *t, HSTRING s, const char *after) {
    UINT32 n = 0;
    const WCHAR *w = Co.StringText(s, &n);
    char *text = malloc((size_t)n * 3 + 1);
    int size = text && n ? WideCharToMultiByte(CP_UTF8, 0, w, (int)n, text, (int)n * 3, NULL, NULL) : 0;
    for (int i = 0; i < size; i++) if ((uint8_t)text[i] < 32) text[i] = ' ';
    bool ok = put(t, text ? text : "", (size_t)size) && put(t, after, strlen(after));
    free(text);
    Co.DeleteString(s);
    return ok;
}

static double span(int64_t ticks) { return ticks > 0 ? (double)ticks / 1e7 : 0; }

// `app␟state␟title␟artist␟album␟album artist␟duration␟position␞`
static bool describe(Tool *t, Session *s) {
    HSTRING app = NULL, title = NULL, artist = NULL, album = NULL, album_artist = NULL;
    PlaybackInfo *info = NULL;
    Timeline *line = NULL;
    enum __x_ABI_CWindows_CMedia_CControl_CGlobalSystemMediaTransportControlsSessionPlaybackStatus status = 0;
    __x_ABI_CWindows_CFoundation_CTimeSpan start = {0}, end = {0}, at = {0};
    __x_ABI_CWindows_CFoundation_CDateTime updated = {0};
    s->lpVtbl->get_SourceAppUserModelId(s, &app);
    if (SUCCEEDED(s->lpVtbl->GetPlaybackInfo(s, &info)) && info) info->lpVtbl->get_PlaybackStatus(info, &status);
    if (SUCCEEDED(s->lpVtbl->GetTimelineProperties(s, &line)) && line) {
        line->lpVtbl->get_StartTime(line, &start);
        line->lpVtbl->get_EndTime(line, &end);
        line->lpVtbl->get_Position(line, &at);
        line->lpVtbl->get_LastUpdatedTime(line, &updated);
    }
    Properties *p = properties(t, s);
    if (p) {
        p->lpVtbl->get_Title(p, &title);
        p->lpVtbl->get_Artist(p, &artist);
        p->lpVtbl->get_AlbumTitle(p, &album);
        p->lpVtbl->get_AlbumArtist(p, &album_artist);
    }
    RELEASE(p);
    RELEASE(line);
    RELEASE(info);
    bool plays = status == GlobalSystemMediaTransportControlsSessionPlaybackStatus_Playing;
    double length = span(end.Duration - start.Duration), position = span(at.Duration - start.Duration);
    // The position is the one of the last time that the player told it.
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    int64_t since = (int64_t)((uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime) - updated.UniversalTime;
    if (plays && updated.UniversalTime > 0 && since > 0 && length > 0) position = MIN(position + span(since), length);
    char numbers[80];
    int n = snprintf(numbers, sizeof numbers, "%.3f\x1f%.3f\x1e", length, position);
    const char *state = plays ? "playing\x1f" : status == GlobalSystemMediaTransportControlsSessionPlaybackStatus_Paused ? "paused\x1f" : "stopped\x1f";
    bool ok = put_string(t, app, "\x1f") && put(t, state, strlen(state));
    ok = put_string(t, title, "\x1f") && ok;
    ok = put_string(t, artist, "\x1f") && ok;
    ok = put_string(t, album, "\x1f") && ok;
    ok = put_string(t, album_artist, "\x1f") && ok;
    return ok && put(t, numbers, (size_t)n);
}

static bool is_app(Session *s, const WCHAR *app) {
    HSTRING name = NULL;
    s->lpVtbl->get_SourceAppUserModelId(s, &name);
    bool same = !wcscmp(Co.StringText(name, NULL), app);
    Co.DeleteString(name);
    return same;
}

// The file of the cover, as the player gives it now.
static bool read_cover(Tool *t, Session *s) {
    Properties *p = properties(t, s);
    __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReference *picture = NULL;
    __FIAsyncOperation_1_Windows__CStorage__CStreams__CIRandomAccessStreamWithContentType *op = NULL;
    __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamWithContentType *opened = NULL;
    IStream *stream = NULL;
    if (p) p->lpVtbl->get_Thumbnail(p, &picture);
    if (picture) picture->lpVtbl->OpenReadAsync(picture, &op);
    if (done(t, op)) op->lpVtbl->GetResults(op, &opened);
    HMODULE m = opened ? library(L"shcore.dll") : NULL;
    HRESULT(WINAPI *as_stream)(IUnknown *, REFIID, void **) = m ? (void *)GetProcAddress(m, "CreateStreamOverRandomAccessStream") : NULL;
    if (as_stream) as_stream((IUnknown *)opened, &IID_IStream, (void **)&stream);
    bool ok = stream != NULL;
    t->n = 0;
    for (BYTE chunk[16384]; ok;) {
        ULONG n = 0;
        HRESULT hr = IStream_Read(stream, chunk, sizeof chunk, &n);
        ok = SUCCEEDED(hr) && !atomic_load(&t->stop) && put(t, chunk, n);
        if (!n) break;
    }
    RELEASE(stream);
    RELEASE(opened);
    RELEASE(op);
    RELEASE(picture);
    RELEASE(p);
    return ok && t->n;
}

// Players tell the name of a track before its cover: for a while there is none, or that of the last one.
static bool cover(Tool *t, Session *s) {
    static uint64_t last;
    for (int tries = 0;; tries++) {
        bool ok = read_cover(t, s);
        uint64_t hash = 14695981039346656037ull;
        for (size_t i = 0; ok && i < t->n; i++) hash = (hash ^ t->output[i]) * 1099511628211ull;
        if ((ok && hash != last) || tries == 4 || atomic_load(&t->stop)) { if (ok) last = hash; return ok; }
        Sleep(300);
    }
}

static bool command(Tool *t, Session *s) {
    __FIAsyncOperation_1_boolean *op = NULL;
    if (!strcmp(t->order, "play")) s->lpVtbl->TryPlayAsync(s, &op);
    else if (!strcmp(t->order, "pause")) s->lpVtbl->TryPauseAsync(s, &op);
    else if (!strcmp(t->order, "playpause")) s->lpVtbl->TryTogglePlayPauseAsync(s, &op);
    else if (!strcmp(t->order, "next track")) s->lpVtbl->TrySkipNextAsync(s, &op);
    else if (!strcmp(t->order, "previous track")) s->lpVtbl->TrySkipPreviousAsync(s, &op);
    bool ok = done(t, op);
    RELEASE(op);
    return ok;
}

static bool ask(Tool *t) {
    UINT32 count;
    Sessions *list = all_sessions(t, &count);
    bool all = !strcmp(t->order, "ask"), ok = all && list;
    for (UINT32 i = 0; i < count && !atomic_load(&t->stop); i++) {
        Session *s = NULL;
        if (FAILED(list->lpVtbl->GetAt(list, i, &s)) || !s) continue;
        if (all) {
            // Sessions are new objects each time, so what they tell ends with them.
            ok = describe(t, s) && ok;
            EventRegistrationToken token;
            s->lpVtbl->add_MediaPropertiesChanged(s, (void *)&G_listener, &token);
            s->lpVtbl->add_PlaybackInfoChanged(s, (void *)&G_listener, &token);
        } else if (is_app(s, t->app)) {
            ok = !strcmp(t->order, "cover") ? cover(t, s) : command(t, s);
            RELEASE(s);
            break;
        }
        RELEASE(s);
    }
    RELEASE(list);
    return ok;
}

static void CALLBACK run_tool(PTP_CALLBACK_INSTANCE instance, void *tool) {
    CallbackMayRunLong(instance);
    Tool *t = tool;
    AcquireSRWLockExclusive(&G_media_lock);
    bool good = com() && ask(t);
    ReleaseSRWLockExclusive(&G_media_lock);
    t->ended = audio_now();
    atomic_store(&t->state, good ? TOOL_DONE : TOOL_FAILED);
    drop(t);
}

// `argv` holds the words of a request, each ended by a zero byte.
uint64_t audio_tool_start(const uint8_t *argv, size_t n, double timeout, uint64_t max, int32_t urgent) {
    (void)urgent;
    Tool *t = make(sizeof *t, K_TOOL, tool_end);
    if (!t) return 0;
    const char *word[3] = {"", "", ""};
    size_t words = 0;
    for (size_t at = 0, i = 0; i < n; i++) if (!argv[i]) { if (words < 3) word[words++] = (const char *)argv + at; at = i + 1; }
    t->end = audio_now() + timeout;
    t->max = (size_t)max;
    char app[256] = "";
    bool is_script = !strcmp(word[1], "-e");
    bool good = !strcmp(word[0], "media") && (!is_script || sscanf(word[2], "tell application \"%255[^\"]\" to %15[a-z ]", app, t->order) == 2);
    if (!is_script) snprintf(t->order, sizeof t->order, "%s", word[1]);
    good = good && MultiByteToWideChar(CP_UTF8, 0, is_script ? app : word[2], -1, t->app, 256);
    if (!good || !TrySubmitThreadpoolCallback(run_tool, hold(t), NULL)) {
        if (good) drop(t);
        atomic_store(&t->state, TOOL_FAILED);
    }
    return keep(t);
}

int32_t audio_tool_state(uint64_t handle, uint64_t *size, double *ended) {
    Tool *t = find(handle, K_TOOL);
    int32_t state = t ? atomic_load(&t->state) : TOOL_FAILED;
    *size = state == TOOL_DONE ? t->n : 0;
    *ended = state == TOOL_DONE ? t->ended : 0;
    return state;
}

size_t audio_tool_output(uint64_t handle, uint8_t *out, size_t cap) {
    Tool *t = find(handle, K_TOOL);
    if (!t || atomic_load(&t->state) != TOOL_DONE) return 0;
    size_t n = MIN(cap, t->n);
    if (n) memcpy(out, t->output, n);
    return n;
}

void audio_tool_close(uint64_t handle) {
    Tool *t = find(handle, K_TOOL);
    if (!t) return;
    atomic_store(&t->stop, true);
    forget(t);
}

// The sessions are heard from the first time that they are asked for.
void audio_players_observe(int32_t on) { if (!on) atomic_store(&G_notified, false); }

// Whether a player told of a change since the last call.
int32_t audio_players_changed(void) { return atomic_exchange(&G_notified, false); }

// ---- sounds ----------------------------------------------------------------------------------

enum { VOICE_SOUNDING, VOICE_ENDED, VOICE_FAILED };
// Half a second of sound waits in the device, and voices are looked at five times in that time.
enum { VOICE_BUFFER = 5000000, VOICE_PASS_MS = 100 };

typedef struct { Object o; size_t n; uint8_t bytes[]; } Track;

typedef struct {
    IMFSourceReader *reader;
    WAVEFORMATEX format;       // of what it gives: interleaved 32-bit float
    IMFSample *sample;         // the last one, with what was not taken of it
    size_t taken;
} Source;

typedef struct Voice {
    Object o;
    struct Voice *next;        // these are the thread's, but for the atomics
    Track *track;
    Source source;
    IAudioClient *client;
    IAudioRenderClient *render;
    IAudioStreamVolume *level;
    UINT32 frames, outputs;    // `outputs`: channels of the device, which can be more than those of the file
    bool loops, started, draining;
    float set;
    _Atomic float volume;
    _Atomic bool paused, stop, over, failed;
} Voice;

static struct {
    __typeof__(MFCreateMediaType) *MediaType;
    __typeof__(MFCreateMFByteStreamOnStream) *ByteStream;
    __typeof__(MFCreateSourceReaderFromByteStream) *Reader;
} Mf;

static bool media_foundation(void) {
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    if (!Mf.Reader) {
        HMODULE plat = library(L"mfplat.dll"), readers = library(L"mfreadwrite.dll");
        __typeof__(MFStartup) *start = plat ? (void *)GetProcAddress(plat, "MFStartup") : NULL;
        if (start && readers && SUCCEEDED(start(MF_VERSION, MFSTARTUP_LITE))) {
            Mf.MediaType = (void *)GetProcAddress(plat, "MFCreateMediaType");
            Mf.ByteStream = (void *)GetProcAddress(plat, "MFCreateMFByteStreamOnStream");
            Mf.Reader = (void *)GetProcAddress(readers, "MFCreateSourceReaderFromByteStream");
        }
    }
    bool ok = Mf.Reader != NULL;
    ReleaseSRWLockExclusive(&lock);
    return ok;
}

static void source_end(Source *s) { RELEASE(s->sample); RELEASE(s->reader); }

static HRESULT open_source(Source *s, const Track *t) {
    enum { FIRST_AUDIO = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM };
    if (!com() || !media_foundation()) return E_NOTIMPL;
    IStream *stream = NULL;
    IMFByteStream *bytes = NULL;
    IMFMediaType *type = NULL;
    HRESULT hr = Co.StreamOnHGlobal(NULL, TRUE, &stream);
    if (SUCCEEDED(hr)) hr = IStream_Write(stream, t->bytes, (ULONG)t->n, NULL);
    if (SUCCEEDED(hr)) hr = IStream_Seek(stream, (LARGE_INTEGER){0}, STREAM_SEEK_SET, NULL);
    if (SUCCEEDED(hr)) hr = Mf.ByteStream(stream, &bytes);
    if (SUCCEEDED(hr)) hr = Mf.Reader(bytes, NULL, &s->reader);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(s->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(s->reader, FIRST_AUDIO, TRUE);
    if (SUCCEEDED(hr)) hr = Mf.MediaType(&type);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFAudioFormat_Float);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetCurrentMediaType(s->reader, FIRST_AUDIO, NULL, type);
    RELEASE(type);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_GetCurrentMediaType(s->reader, FIRST_AUDIO, &type);
    UINT32 channels = 0, rate = 0;
    if (SUCCEEDED(hr)) hr = IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
    if (SUCCEEDED(hr)) hr = IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    if (SUCCEEDED(hr) && (!channels || channels > 8 || rate < 1000 || rate > 768000)) hr = MF_E_INVALIDMEDIATYPE;
    if (SUCCEEDED(hr)) s->format = (WAVEFORMATEX){WAVE_FORMAT_IEEE_FLOAT, (WORD)channels, rate, rate * channels * 4, (WORD)(channels * 4), 32, 0};
    RELEASE(type);
    RELEASE(bytes);
    RELEASE(stream);
    if (FAILED(hr)) source_end(s);
    return hr;
}

// Decodes up to `want` bytes, from the start again at the end if `loops`. Returns 0 at the end.
static size_t decode(Source *s, uint8_t *out, size_t want, bool loops) {
    size_t done = 0;
    bool rewound = false;
    while (done < want) {
        if (!s->sample) {
            DWORD flags = 0;
            HRESULT hr = IMFSourceReader_ReadSample(s->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &s->sample);
            s->taken = 0;
            if (FAILED(hr) || flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) {
                PROPVARIANT start = {0};
                start.vt = VT_I8;
                if (FAILED(hr) || !loops || rewound || FAILED(IMFSourceReader_SetCurrentPosition(s->reader, &GUID_NULL, &start))) break;
                rewound = true;
            }
            continue;
        }
        IMFMediaBuffer *b = NULL;
        BYTE *data = NULL;
        DWORD n = 0;
        if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(s->sample, &b)) && SUCCEEDED(IMFMediaBuffer_Lock(b, &data, NULL, &n))) {
            size_t part = MIN(want - done, n - MIN(s->taken, n));
            memcpy(out + done, data + s->taken, part);
            s->taken += part;
            done += part;
            if (part) rewound = false;
            IMFMediaBuffer_Unlock(b);
        }
        RELEASE(b);
        if (s->taken >= n) RELEASE(s->sample);
    }
    return done;
}

static void track_end(void *object) { (void)object; }

static void close_output(Voice *v) {
    if (v->client) IAudioClient_Stop(v->client);
    RELEASE(v->level);
    RELEASE(v->render);
    RELEASE(v->client);
    v->started = false;
}

static void voice_end(void *object) {
    Voice *v = object;
    close_output(v);
    source_end(&v->source);
    drop(v->track);
}

static HRESULT open_output(Voice *v) {
    IMMDeviceEnumerator *e = devices();
    IMMDevice *device = NULL;
    HRESULT hr = e ? IMMDeviceEnumerator_GetDefaultAudioEndpoint(e, eRender, eConsole, &device) : E_FAIL;
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&v->client);
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize(v->client, AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY | AUDCLNT_STREAMFLAGS_NOPERSIST, VOICE_BUFFER, 0, &v->source.format, NULL);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetBufferSize(v->client, &v->frames);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(v->client, &IID_IAudioRenderClient, (void **)&v->render);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(v->client, &IID_IAudioStreamVolume, (void **)&v->level);
    if (SUCCEEDED(hr)) hr = IAudioStreamVolume_GetChannelCount(v->level, &v->outputs);
    v->set = -1;
    RELEASE(device);
    RELEASE(e);
    return hr;
}

// Moves one voice along. Returns whether it has to be looked at again soon.
static bool play(Voice *v) {
    if (atomic_load(&v->over) || atomic_load(&v->failed)) return false;
    HRESULT hr = v->source.reader ? S_OK : open_source(&v->source, v->track);
    if (SUCCEEDED(hr) && !v->client) hr = open_output(v);
    if (FAILED(hr)) goto fail;
    if (atomic_load(&v->paused)) {
        if (v->started) IAudioClient_Stop(v->client);
        v->started = false;
        return false;
    }
    float volume = atomic_load(&v->volume);
    if (volume != v->set) {
        // One by one, for any number of them. Never louder than what was asked for.
        for (UINT32 i = 0; i < v->outputs; i++) if (FAILED(hr = IAudioStreamVolume_SetChannelVolume(v->level, i, volume))) goto fail;
        v->set = volume;
    }
    UINT32 waiting = 0;
    if (FAILED(hr = IAudioClient_GetCurrentPadding(v->client, &waiting))) goto fail;
    if (v->draining && !waiting) { atomic_store(&v->over, true); close_output(v); return false; }
    UINT32 room = v->frames - waiting;
    if (!v->draining && room) {
        BYTE *to;
        if (FAILED(hr = IAudioRenderClient_GetBuffer(v->render, room, &to))) goto fail;
        UINT32 n = (UINT32)(decode(&v->source, to, (size_t)room * v->source.format.nBlockAlign, v->loops) / v->source.format.nBlockAlign);
        IAudioRenderClient_ReleaseBuffer(v->render, n, 0);
        v->draining = n < room;
    }
    if (!v->started && FAILED(hr = IAudioClient_Start(v->client))) goto fail;
    v->started = true;
    return true;
fail:
    close_output(v);
    // Another output took its place: the sound goes on there.
    if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED) return true;
    atomic_store(&v->failed, true);
    return false;
}

static SRWLOCK G_voice_lock = SRWLOCK_INIT;
static Voice *G_new_voices;
static HANDLE G_voice_event;

// All the voices share a thread, which sleeps while none sounds.
static DWORD WINAPI voices(void *unused) {
    (void)unused;
    Voice *all = NULL;
    for (bool soon = false;;) {
        WaitForSingleObject(G_voice_event, soon ? VOICE_PASS_MS : INFINITE);
        AcquireSRWLockExclusive(&G_voice_lock);
        while (G_new_voices) { Voice *v = G_new_voices; G_new_voices = v->next; v->next = all; all = v; }
        ReleaseSRWLockExclusive(&G_voice_lock);
        soon = false;
        for (Voice **at = &all; *at;) {
            Voice *v = *at;
            if (atomic_load(&v->stop)) { *at = v->next; drop(v); continue; }
            if (play(v)) soon = true;
            at = &v->next;
        }
    }
}

// Keeps an encoded file for its voices; 0 if Windows cannot decode it, with the reason in `code`.
uint64_t audio_track_load(const uint8_t *bytes, size_t n, int32_t *code) {
    Track *t = n <= UINT32_MAX / 2 ? make(sizeof *t + n, K_TRACK, track_end) : NULL;
    if (!t) { *code = E_OUTOFMEMORY; return 0; }
    t->n = n;
    memcpy(t->bytes, bytes, n);
    Source s = {0};
    HRESULT hr = open_source(&s, t);
    uint8_t frame[32];
    if (SUCCEEDED(hr) && !decode(&s, frame, s.format.nBlockAlign, false)) hr = MF_E_END_OF_STREAM;
    source_end(&s);
    *code = FAILED(hr) ? hr : 0;
    if (SUCCEEDED(hr)) return keep(t);
    drop(t);
    return 0;
}

void audio_track_free(uint64_t handle) {
    Track *t = find(handle, K_TRACK);
    if (t) forget(t);
}

uint64_t audio_voice_start(uint64_t track, int32_t loops, float volume, int32_t paused) {
    Track *t = find(track, K_TRACK);
    Voice *v = t ? make(sizeof *v, K_VOICE, voice_end) : NULL;
    if (!v) return 0;
    if (!G_voice_event) {
        G_voice_event = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE thread = G_voice_event ? CreateThread(NULL, 256 * 1024, voices, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
        if (!thread) { free(v); return 0; }
        SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
        CloseHandle(thread);
    }
    v->track = hold(t);
    v->loops = loops != 0;
    atomic_store(&v->volume, volume);
    atomic_store(&v->paused, paused != 0);
    hold(v);
    AcquireSRWLockExclusive(&G_voice_lock);
    v->next = G_new_voices;
    G_new_voices = v;
    ReleaseSRWLockExclusive(&G_voice_lock);
    SetEvent(G_voice_event);
    return keep(v);
}

int32_t audio_voice_state(uint64_t handle) {
    Voice *v = find(handle, K_VOICE);
    if (!v || atomic_load(&v->over)) return VOICE_ENDED;
    return atomic_load(&v->failed) ? VOICE_FAILED : VOICE_SOUNDING;
}

void audio_voice_pause(uint64_t handle, int32_t paused) {
    Voice *v = find(handle, K_VOICE);
    if (v && atomic_exchange(&v->paused, paused != 0) != (paused != 0)) SetEvent(G_voice_event);
}

void audio_voice_volume(uint64_t handle, float volume) {
    Voice *v = find(handle, K_VOICE);
    if (v && atomic_exchange(&v->volume, volume) != volume) SetEvent(G_voice_event);
}

void audio_voice_stop(uint64_t handle) {
    Voice *v = find(handle, K_VOICE);
    if (!v) return;
    atomic_store(&v->stop, true);
    forget(v);
    SetEvent(G_voice_event);
}
