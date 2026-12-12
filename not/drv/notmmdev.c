/* mmdevapi.dll: NOT's MMDevice API and WASAPI basics (ticket 0124). ReactOS ships no mmdevapi (its tree's, Wine's,
   is left out of its build and wants Wine's audio drivers), so Vista's sound API is NOT's own here, over the same
   helper as winmm's driver (not/drv/notaud.c: its FIFO, its frames; not/not-audio.c plays them on the host).
   One render endpoint, "NOT Speakers", always there (no host sound: not-audio's null sink takes it at its pace);
   no capture endpoints.
     IMMDeviceEnumerator (CLSID_MMDeviceEnumerator): EnumAudioEndpoints, GetDefaultAudioEndpoint, GetDevice; the
       notification callbacks taken (no device ever changes)
     IMMDevice, IMMEndpoint, IPropertyStore (its names, its format), IMMDeviceCollection
     IAudioClient (shared mode; any PCM or float format not-audio's players take: the host converts), with
       IAudioRenderClient, IAudioClock, ISimpleAudioVolume; event-driven or polled
     IAudioEndpointVolume: the master volume and mute, the mixer's (notaud.drv's registry value, every program's)
   A client's buffer drains into the FIFO a period at a time from a thread of its own; the FIFO, full, holds that
   thread back, so the padding falls as fast as the host plays. Exclusive mode, capture, sessions' own interfaces
   (IAudioSessionManager), loopback: not here (E_NOINTERFACE, AUDCLNT_E_*). */
#define COBJMACROS
#define CINTERFACE
#define INITGUID
#include <windows.h>
#include <initguid.h>
#include <objbase.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <math.h>

#define FRAME_MAX   4096                /* (PIPE_BUF: notaud.c's frames) */
#define HDR         16
#define MAGIC       0x41544f4e

DEFINE_GUID(NOT_CLSID_MMDeviceEnumerator, 0xbcde0395, 0xe52f, 0x467c, 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e);
DEFINE_GUID(NOT_KSDATAFORMAT_SUBTYPE_PCM, 0x00000001, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
DEFINE_GUID(NOT_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b,
            0x71);

static const WCHAR dev_id[] = L"{0.0.0.00000000}.{6e4f5401-0000-4000-8000-4e4f54000001}";
static const WCHAR dev_name[] = L"NOT Speakers";
static const WCHAR fifo_default[] = L"Z:\\var\\lib\\not\\audio";
static LONG dll_refs, streams;
static HANDLE fifo = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION fifo_lock;

/* ---- the helper's FIFO (notaud.c's frames: 1 OPEN, 2 DATA, 3 CLOSE, 4 VOLUME) ---- */

static void fifo_path(WCHAR *p, DWORD n)
{
    HKEY k;
    DWORD t, sz = n * sizeof(WCHAR);
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\NOT\\Audio", 0, KEY_READ, &k)) {
        LONG r = RegQueryValueExW(k, L"Fifo", 0, &t, (BYTE *)p, &sz);
        RegCloseKey(k);
        if (!r && t == REG_SZ)
            return;
    }
    lstrcpynW(p, fifo_default, (int)n);
}

static BOOL send_frame(DWORD stream, WORD type, const void *data, DWORD len)
{
    BYTE f[FRAME_MAX];
    DWORD w;
    EnterCriticalSection(&fifo_lock);
    if (fifo == INVALID_HANDLE_VALUE) {
        WCHAR p[MAX_PATH];
        fifo_path(p, MAX_PATH);
        fifo = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    }
    HANDLE h = fifo;
    LeaveCriticalSection(&fifo_lock);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    ((DWORD *)f)[0] = MAGIC;
    ((DWORD *)f)[1] = stream;
    ((WORD *)f)[4] = type;
    ((WORD *)f)[5] = (WORD)len;
    ((DWORD *)f)[3] = 0;
    if (len)
        CopyMemory(f + HDR, data, len);
    return WriteFile(h, f, HDR + len, &w, 0) && w == HDR + len;
}

static void volume_get(DWORD v[3])      /* (notaud.c's: HKCU\Software\NOT\Audio "Volume": left, right, mute) */
{
    HKEY k;
    DWORD t, sz = 12, x[3];
    v[0] = v[1] = 0xFFFF, v[2] = 0;
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\NOT\\Audio", 0, KEY_READ, &k)) {
        if (!RegQueryValueExW(k, L"Volume", 0, &t, (BYTE *)x, &sz) && t == REG_BINARY && sz == 12)
            CopyMemory(v, x, 12);
        RegCloseKey(k);
    }
}

static void volume_set(const DWORD v[3])
{
    HKEY k;
    if (!RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\NOT\\Audio", 0, 0, 0, KEY_WRITE, 0, &k, 0)) {
        RegSetValueExW(k, L"Volume", 0, REG_BINARY, (const BYTE *)v, 12);
        RegCloseKey(k);
    }
    send_frame(0, 4, v, 12);
}

/* ---- a format: what not-audio's players take (PCM 8/16/24/32, float 32; 1-8 channels) ---- */

static BOOL format_ok(const WAVEFORMATEX *f, BOOL *isfloat)
{
    WORD tag = f->wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE *x = (const WAVEFORMATEXTENSIBLE *)f;
        tag = IsEqualGUID(&x->SubFormat, &NOT_KSDATAFORMAT_SUBTYPE_PCM) ? WAVE_FORMAT_PCM :
              IsEqualGUID(&x->SubFormat, &NOT_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) ? WAVE_FORMAT_IEEE_FLOAT : 0;
    }
    if (!f->nChannels || f->nChannels > 8 || f->nSamplesPerSec < 1000 || f->nSamplesPerSec > 384000 ||
        f->nBlockAlign != f->nChannels * f->wBitsPerSample / 8)
        return FALSE;
    *isfloat = tag == WAVE_FORMAT_IEEE_FLOAT;
    if (tag == WAVE_FORMAT_PCM)
        return f->wBitsPerSample == 8 || f->wBitsPerSample == 16 || f->wBitsPerSample == 24 || f->wBitsPerSample == 32;
    return tag == WAVE_FORMAT_IEEE_FLOAT && f->wBitsPerSample == 32;
}

static WAVEFORMATEX *mix_format(void)   /* (48 kHz, stereo, float: Windows' shared default) */
{
    WAVEFORMATEXTENSIBLE *x = CoTaskMemAlloc(sizeof *x);
    if (!x)
        return 0;
    ZeroMemory(x, sizeof *x);
    x->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    x->Format.nChannels = 2;
    x->Format.nSamplesPerSec = 48000;
    x->Format.wBitsPerSample = 32;
    x->Format.nBlockAlign = 8;
    x->Format.nAvgBytesPerSec = 48000 * 8;
    x->Format.cbSize = 22;
    x->Samples.wValidBitsPerSample = 32;
    x->dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    x->SubFormat = NOT_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return &x->Format;
}

/* ---- the audio client ---- */

#define PERIOD  100000                  /* (10 ms in REFERENCE_TIME's 100 ns: the default period) */
#define MINPER  30000

typedef struct client {
    IAudioClient IAudioClient_iface;
    IAudioRenderClient IAudioRenderClient_iface;
    IAudioClock IAudioClock_iface;
    ISimpleAudioVolume ISimpleAudioVolume_iface;
    LONG refs;
    CRITICAL_SECTION lock;
    BOOL inited, started, quit, isfloat;
    WAVEFORMATEX *fmt;
    UINT32 block, rate, frames, period;   /* (frames: the buffer's; period: frames a pass) */
    BYTE *ring, *stage;
    UINT32 rpos, padding, getn;           /* (rpos: the next frame out; getn: GetBuffer's, until released) */
    UINT64 played;                        /* frames gone to the helper (IAudioClock's position) */
    HANDLE event, wake, thread;
    DWORD stream, flags;
    float vol;
    BOOL mute;
} client;

static client *of_ac(IAudioClient *i) { return CONTAINING_RECORD(i, client, IAudioClient_iface); }
static client *of_rc(IAudioRenderClient *i) { return CONTAINING_RECORD(i, client, IAudioRenderClient_iface); }
static client *of_ck(IAudioClock *i) { return CONTAINING_RECORD(i, client, IAudioClock_iface); }
static client *of_sv(ISimpleAudioVolume *i) { return CONTAINING_RECORD(i, client, ISimpleAudioVolume_iface); }

static void scale(client *c, BYTE *b, UINT32 n)  /* (the session's volume: float and 16-bit samples) */
{
    float v = c->mute ? 0.0f : c->vol;
    if (v >= 0.9999f)
        return;
    if (c->isfloat)
        for (UINT32 i = 0; i + 4 <= n; i += 4) {
            float x;
            CopyMemory(&x, b + i, 4);
            x *= v;
            CopyMemory(b + i, &x, 4);
        }
    else if (c->fmt->wBitsPerSample == 16)
        for (UINT32 i = 0; i + 2 <= n; i += 2) {
            short x;
            CopyMemory(&x, b + i, 2);
            x = (short)(x * v);
            CopyMemory(b + i, &x, 2);
        }
}

static DWORD WINAPI pump(void *p)       /* (a period at a time into the FIFO; the event set after each) */
{
    client *c = p;
    BYTE out[FRAME_MAX - HDR];
    UINT32 per_frame = (UINT32)(sizeof out / c->block);
    DWORD ms = c->period * 1000 / c->rate;
    if (!ms)
        ms = 1;
    for (;;) {
        EnterCriticalSection(&c->lock);
        BOOL quit = c->quit, run = c->started;
        UINT32 take = c->padding < c->period ? c->padding : c->period, at = c->rpos;
        LeaveCriticalSection(&c->lock);
        if (quit)
            break;
        if (!run) {
            WaitForSingleObject(c->wake, INFINITE);
            continue;
        }
        if (!take) {                    /* (nothing queued: as a device playing silence, a period later) */
            WaitForSingleObject(c->wake, ms);
            if (c->event)
                SetEvent(c->event);
            continue;
        }
        for (UINT32 done = 0; done < take;) {
            UINT32 n = take - done, f = (at + done) % c->frames;
            if (n > per_frame)
                n = per_frame;
            if (n > c->frames - f)
                n = c->frames - f;      /* (the ring's end: the rest from its start) */
            CopyMemory(out, c->ring + (SIZE_T)f * c->block, (SIZE_T)n * c->block);
            scale(c, out, n * c->block);
            send_frame(c->stream, 2, out, n * c->block);   /* (blocks while the FIFO is full: the host's pace) */
            done += n;
        }
        EnterCriticalSection(&c->lock);
        c->rpos = (c->rpos + take) % c->frames;
        c->padding -= take;
        c->played += take;
        LeaveCriticalSection(&c->lock);
        if (c->event)
            SetEvent(c->event);
    }
    return 0;
}

static HRESULT WINAPI ac_QueryInterface(IAudioClient *i, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IAudioClient)) {
        *ppv = i;
        IAudioClient_AddRef(i);
        return S_OK;
    }
    *ppv = 0;
    return E_NOINTERFACE;
}

static ULONG WINAPI ac_AddRef(IAudioClient *i) { return InterlockedIncrement(&of_ac(i)->refs); }

static ULONG WINAPI ac_Release(IAudioClient *i)
{
    client *c = of_ac(i);
    LONG r = InterlockedDecrement(&c->refs);
    if (r)
        return r;
    if (c->thread) {
        EnterCriticalSection(&c->lock);
        c->quit = TRUE;
        LeaveCriticalSection(&c->lock);
        SetEvent(c->wake);
        WaitForSingleObject(c->thread, INFINITE);
        CloseHandle(c->thread);
    }
    if (c->inited)
        send_frame(c->stream, 3, 0, 0);
    if (c->wake)
        CloseHandle(c->wake);
    DeleteCriticalSection(&c->lock);
    CoTaskMemFree(c->fmt);
    HeapFree(GetProcessHeap(), 0, c->ring);
    HeapFree(GetProcessHeap(), 0, c->stage);
    HeapFree(GetProcessHeap(), 0, c);
    InterlockedDecrement(&dll_refs);
    return 0;
}

static HRESULT WINAPI ac_Initialize(IAudioClient *i, AUDCLNT_SHAREMODE mode, DWORD flags, REFERENCE_TIME dur,
                                    REFERENCE_TIME per, const WAVEFORMATEX *f, LPCGUID session)
{
    client *c = of_ac(i);
    BOOL isfloat;
    (void)session;
    if (!f)
        return E_POINTER;
    if (mode != AUDCLNT_SHAREMODE_SHARED)
        return AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED;
    if (flags & AUDCLNT_STREAMFLAGS_LOOPBACK)
        return AUDCLNT_E_WRONG_ENDPOINT_TYPE;
    if (c->inited)
        return AUDCLNT_E_ALREADY_INITIALIZED;
    if (!format_ok(f, &isfloat))
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (per && per < MINPER)
        per = MINPER;
    if (!per)
        per = PERIOD;
    if (dur < 2 * per)
        dur = 2 * per;                  /* (at least two periods: one playing, one filled) */
    if (dur > 20000000)
        dur = 20000000;
    SIZE_T fl = sizeof(WAVEFORMATEX) + f->cbSize;
    c->fmt = CoTaskMemAlloc(fl);
    if (!c->fmt)
        return E_OUTOFMEMORY;
    CopyMemory(c->fmt, f, fl);
    c->isfloat = isfloat;
    c->block = f->nBlockAlign;
    c->rate = f->nSamplesPerSec;
    c->frames = (UINT32)(dur * c->rate / 10000000);
    c->period = (UINT32)(per * c->rate / 10000000);
    if (!c->period)
        c->period = 1;
    c->ring = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)c->frames * c->block);
    c->stage = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)c->frames * c->block);
    c->wake = CreateEventW(0, FALSE, FALSE, 0);
    if (!c->ring || !c->stage || !c->wake)
        return E_OUTOFMEMORY;
    c->flags = flags;
    c->stream = 0x80000000u | GetCurrentProcessId() << 8 | (DWORD)(InterlockedIncrement(&streams) & 0xFF);
    struct { DWORD rate; WORD ch, bits, isfloat, z; } o = { c->rate, f->nChannels, f->wBitsPerSample, (WORD)isfloat, 0 };
    if (!send_frame(c->stream, 1, &o, sizeof o))
        return AUDCLNT_E_DEVICE_INVALIDATED;    /* (no helper: no FIFO) */
    c->thread = CreateThread(0, 0, pump, c, 0, 0);
    if (!c->thread)
        return E_OUTOFMEMORY;
    SetThreadPriority(c->thread, THREAD_PRIORITY_TIME_CRITICAL);
    c->inited = TRUE;
    return S_OK;
}

static HRESULT WINAPI ac_GetBufferSize(IAudioClient *i, UINT32 *n)
{
    client *c = of_ac(i);
    if (!n)
        return E_POINTER;
    if (!c->inited)
        return AUDCLNT_E_NOT_INITIALIZED;
    *n = c->frames;
    return S_OK;
}

static HRESULT WINAPI ac_GetStreamLatency(IAudioClient *i, REFERENCE_TIME *t)
{
    if (!t)
        return E_POINTER;
    if (!of_ac(i)->inited)
        return AUDCLNT_E_NOT_INITIALIZED;
    *t = PERIOD;
    return S_OK;
}

static HRESULT WINAPI ac_GetCurrentPadding(IAudioClient *i, UINT32 *n)
{
    client *c = of_ac(i);
    if (!n)
        return E_POINTER;
    if (!c->inited)
        return AUDCLNT_E_NOT_INITIALIZED;
    EnterCriticalSection(&c->lock);
    *n = c->padding;
    LeaveCriticalSection(&c->lock);
    return S_OK;
}

static HRESULT WINAPI ac_IsFormatSupported(IAudioClient *i, AUDCLNT_SHAREMODE mode, const WAVEFORMATEX *f,
                                           WAVEFORMATEX **closest)
{
    BOOL isfloat;
    (void)i;
    if (!f || (mode == AUDCLNT_SHAREMODE_SHARED && !closest))
        return E_POINTER;
    if (closest)
        *closest = 0;
    if (mode != AUDCLNT_SHAREMODE_SHARED)
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (format_ok(f, &isfloat))
        return S_OK;
    *closest = mix_format();
    return *closest ? S_FALSE : E_OUTOFMEMORY;
}

static HRESULT WINAPI ac_GetMixFormat(IAudioClient *i, WAVEFORMATEX **f)
{
    (void)i;
    if (!f)
        return E_POINTER;
    *f = mix_format();
    return *f ? S_OK : E_OUTOFMEMORY;
}

static HRESULT WINAPI ac_GetDevicePeriod(IAudioClient *i, REFERENCE_TIME *def, REFERENCE_TIME *min)
{
    (void)i;
    if (!def && !min)
        return E_POINTER;
    if (def)
        *def = PERIOD;
    if (min)
        *min = MINPER;
    return S_OK;
}

static HRESULT WINAPI ac_Start(IAudioClient *i)
{
    client *c = of_ac(i);
    if (!c->inited)
        return AUDCLNT_E_NOT_INITIALIZED;
    if ((c->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) && !c->event)
        return AUDCLNT_E_EVENTHANDLE_NOT_SET;
    EnterCriticalSection(&c->lock);
    BOOL was = c->started;
    c->started = TRUE;
    LeaveCriticalSection(&c->lock);
    if (was)
        return AUDCLNT_E_NOT_STOPPED;
    SetEvent(c->wake);
    return S_OK;
}

static HRESULT WINAPI ac_Stop(IAudioClient *i)
{
    client *c = of_ac(i);
    if (!c->inited)
        return AUDCLNT_E_NOT_INITIALIZED;
    EnterCriticalSection(&c->lock);
    BOOL was = c->started;
    c->started = FALSE;
    LeaveCriticalSection(&c->lock);
    return was ? S_OK : S_FALSE;
}

static HRESULT WINAPI ac_Reset(IAudioClient *i)
{
    client *c = of_ac(i);
    if (!c->inited)
        return AUDCLNT_E_NOT_INITIALIZED;
    EnterCriticalSection(&c->lock);
    HRESULT r = c->started ? AUDCLNT_E_NOT_STOPPED : c->getn ? AUDCLNT_E_BUFFER_OPERATION_PENDING : S_OK;
    if (r == S_OK)
        c->padding = 0, c->played = 0;
    LeaveCriticalSection(&c->lock);
    return r;
}

static HRESULT WINAPI ac_SetEventHandle(IAudioClient *i, HANDLE e)
{
    client *c = of_ac(i);
    if (!e)
        return E_INVALIDARG;
    if (!c->inited)
        return AUDCLNT_E_NOT_INITIALIZED;
    if (!(c->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK))
        return AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED;
    c->event = e;
    return S_OK;
}

static HRESULT WINAPI ac_GetService(IAudioClient *i, REFIID riid, void **ppv)
{
    client *c = of_ac(i);
    if (!ppv)
        return E_POINTER;
    *ppv = 0;
    if (!c->inited)
        return AUDCLNT_E_NOT_INITIALIZED;
    if (IsEqualIID(riid, &IID_IAudioRenderClient))
        *ppv = &c->IAudioRenderClient_iface;
    else if (IsEqualIID(riid, &IID_IAudioClock))
        *ppv = &c->IAudioClock_iface;
    else if (IsEqualIID(riid, &IID_ISimpleAudioVolume))
        *ppv = &c->ISimpleAudioVolume_iface;
    else
        return E_NOINTERFACE;
    InterlockedIncrement(&c->refs);
    return S_OK;
}

static const IAudioClientVtbl ac_vtbl = {
    ac_QueryInterface, ac_AddRef, ac_Release, ac_Initialize, ac_GetBufferSize, ac_GetStreamLatency,
    ac_GetCurrentPadding, ac_IsFormatSupported, ac_GetMixFormat, ac_GetDevicePeriod, ac_Start, ac_Stop, ac_Reset,
    ac_SetEventHandle, ac_GetService,
};

/* the services: each the client's own reference */
#define SERVICE_UNKNOWN(pfx, T, of, IID_)                                                                            \
    static HRESULT WINAPI pfx##_QueryInterface(T *i, REFIID riid, void **ppv)                                      \
    {                                                                                                              \
        if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_)) {                                          \
            *ppv = i;                                                                                              \
            InterlockedIncrement(&of(i)->refs);                                                                    \
            return S_OK;                                                                                           \
        }                                                                                                          \
        *ppv = 0;                                                                                                  \
        return E_NOINTERFACE;                                                                                      \
    }                                                                                                              \
    static ULONG WINAPI pfx##_AddRef(T *i) { return InterlockedIncrement(&of(i)->refs); }                         \
    static ULONG WINAPI pfx##_Release(T *i) { return ac_Release(&of(i)->IAudioClient_iface); }

SERVICE_UNKNOWN(rc, IAudioRenderClient, of_rc, IID_IAudioRenderClient)
SERVICE_UNKNOWN(ck, IAudioClock, of_ck, IID_IAudioClock)
SERVICE_UNKNOWN(sv, ISimpleAudioVolume, of_sv, IID_ISimpleAudioVolume)

static HRESULT WINAPI rc_GetBuffer(IAudioRenderClient *i, UINT32 n, BYTE **data)
{
    client *c = of_rc(i);
    if (!data)
        return E_POINTER;
    *data = 0;
    EnterCriticalSection(&c->lock);
    HRESULT r = c->getn ? AUDCLNT_E_OUT_OF_ORDER : n > c->frames - c->padding ? AUDCLNT_E_BUFFER_TOO_LARGE : S_OK;
    if (r == S_OK && n) {
        c->getn = n;
        *data = c->stage;               /* (filled there; copied into the ring when released) */
    }
    LeaveCriticalSection(&c->lock);
    return r;
}

static HRESULT WINAPI rc_ReleaseBuffer(IAudioRenderClient *i, UINT32 n, DWORD flags)
{
    client *c = of_rc(i);
    EnterCriticalSection(&c->lock);
    if (n > c->getn || (!c->getn && n)) {
        LeaveCriticalSection(&c->lock);
        return AUDCLNT_E_INVALID_SIZE;
    }
    if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
        ZeroMemory(c->stage, (SIZE_T)n * c->block);
    if (flags & AUDCLNT_BUFFERFLAGS_SILENT && !c->isfloat && c->fmt->wBitsPerSample == 8)
        FillMemory(c->stage, (SIZE_T)n * c->block, 0x80);
    UINT32 w = (c->rpos + c->padding) % c->frames;
    for (UINT32 k = 0; k < n;) {        /* (into the ring, wrapping) */
        UINT32 m = n - k < c->frames - w ? n - k : c->frames - w;
        CopyMemory(c->ring + (SIZE_T)w * c->block, c->stage + (SIZE_T)k * c->block, (SIZE_T)m * c->block);
        k += m;
        w = (w + m) % c->frames;
    }
    c->padding += n;
    c->getn = 0;
    LeaveCriticalSection(&c->lock);
    SetEvent(c->wake);
    return S_OK;
}

static const IAudioRenderClientVtbl rc_vtbl = {
    rc_QueryInterface, rc_AddRef, rc_Release, rc_GetBuffer, rc_ReleaseBuffer,
};

static HRESULT WINAPI ck_GetFrequency(IAudioClock *i, UINT64 *f)
{
    if (!f)
        return E_POINTER;
    *f = of_ck(i)->rate;                /* (the position in frames) */
    return S_OK;
}

static HRESULT WINAPI ck_GetPosition(IAudioClock *i, UINT64 *pos, UINT64 *qpc)
{
    client *c = of_ck(i);
    if (!pos)
        return E_POINTER;
    EnterCriticalSection(&c->lock);
    *pos = c->played;
    LeaveCriticalSection(&c->lock);
    if (qpc) {
        LARGE_INTEGER t, f;
        QueryPerformanceCounter(&t);
        QueryPerformanceFrequency(&f);
        *qpc = f.QuadPart ? (UINT64)((double)t.QuadPart * 10000000.0 / (double)f.QuadPart) : 0;
    }
    return S_OK;
}

static HRESULT WINAPI ck_GetCharacteristics(IAudioClock *i, DWORD *ch)
{
    (void)i;
    if (!ch)
        return E_POINTER;
    *ch = 0;
    return S_OK;
}

static const IAudioClockVtbl ck_vtbl = {
    ck_QueryInterface, ck_AddRef, ck_Release, ck_GetFrequency, ck_GetPosition, ck_GetCharacteristics,
};

static HRESULT WINAPI sv_SetMasterVolume(ISimpleAudioVolume *i, float v, LPCGUID ctx)
{
    (void)ctx;
    if (v < 0.0f || v > 1.0f)
        return E_INVALIDARG;
    of_sv(i)->vol = v;
    return S_OK;
}

static HRESULT WINAPI sv_GetMasterVolume(ISimpleAudioVolume *i, float *v)
{
    if (!v)
        return E_POINTER;
    *v = of_sv(i)->vol;
    return S_OK;
}

static HRESULT WINAPI sv_SetMute(ISimpleAudioVolume *i, BOOL m, LPCGUID ctx)
{
    (void)ctx;
    of_sv(i)->mute = m;
    return S_OK;
}

static HRESULT WINAPI sv_GetMute(ISimpleAudioVolume *i, BOOL *m)
{
    if (!m)
        return E_POINTER;
    *m = of_sv(i)->mute;
    return S_OK;
}

static const ISimpleAudioVolumeVtbl sv_vtbl = {
    sv_QueryInterface, sv_AddRef, sv_Release, sv_SetMasterVolume, sv_GetMasterVolume, sv_SetMute, sv_GetMute,
};

static HRESULT client_new(void **ppv)
{
    client *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *c);
    if (!c)
        return E_OUTOFMEMORY;
    c->IAudioClient_iface.lpVtbl = (IAudioClientVtbl *)&ac_vtbl;
    c->IAudioRenderClient_iface.lpVtbl = (IAudioRenderClientVtbl *)&rc_vtbl;
    c->IAudioClock_iface.lpVtbl = (IAudioClockVtbl *)&ck_vtbl;
    c->ISimpleAudioVolume_iface.lpVtbl = (ISimpleAudioVolumeVtbl *)&sv_vtbl;
    c->refs = 1;
    c->vol = 1.0f;
    InitializeCriticalSection(&c->lock);
    InterlockedIncrement(&dll_refs);
    *ppv = &c->IAudioClient_iface;
    return S_OK;
}

/* ---- the endpoint's volume: the master, the mixer's ---- */

typedef struct epvol {
    IAudioEndpointVolume IAudioEndpointVolume_iface;
    LONG refs;
} epvol;

static HRESULT WINAPI ev_QueryInterface(IAudioEndpointVolume *i, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IAudioEndpointVolume)) {
        *ppv = i;
        IAudioEndpointVolume_AddRef(i);
        return S_OK;
    }
    *ppv = 0;
    return E_NOINTERFACE;
}

static ULONG WINAPI ev_AddRef(IAudioEndpointVolume *i)
{
    return InterlockedIncrement(&CONTAINING_RECORD(i, epvol, IAudioEndpointVolume_iface)->refs);
}

static ULONG WINAPI ev_Release(IAudioEndpointVolume *i)
{
    epvol *e = CONTAINING_RECORD(i, epvol, IAudioEndpointVolume_iface);
    LONG r = InterlockedDecrement(&e->refs);
    if (!r) {
        HeapFree(GetProcessHeap(), 0, e);
        InterlockedDecrement(&dll_refs);
    }
    return r;
}

static HRESULT WINAPI ev_RegisterControlChangeNotify(IAudioEndpointVolume *i, IAudioEndpointVolumeCallback *cb)
{
    (void)i;
    return cb ? S_OK : E_POINTER;
}

static HRESULT WINAPI ev_UnregisterControlChangeNotify(IAudioEndpointVolume *i, IAudioEndpointVolumeCallback *cb)
{
    (void)i;
    return cb ? S_OK : E_POINTER;
}

static HRESULT WINAPI ev_GetChannelCount(IAudioEndpointVolume *i, UINT *n)
{
    (void)i;
    if (!n)
        return E_POINTER;
    *n = 2;
    return S_OK;
}

static float to_db(float s) { return s <= 0.0001f ? -96.0f : 20.0f * log10f(s); }
static float from_db(float d) { return d <= -96.0f ? 0.0f : powf(10.0f, d / 20.0f); }

static HRESULT set_chan(int ch, float s)        /* (ch -1: both) */
{
    DWORD v[3];
    if (s < 0.0f || s > 1.0f)
        return E_INVALIDARG;
    volume_get(v);
    DWORD x = (DWORD)(s * 65535.0f + 0.5f);
    if (ch != 1)
        v[0] = x;
    if (ch != 0)
        v[1] = x;
    volume_set(v);
    return S_OK;
}

static float get_chan(int ch)
{
    DWORD v[3];
    volume_get(v);
    return (ch == 1 ? v[1] : ch == 0 ? v[0] : (v[0] > v[1] ? v[0] : v[1])) / 65535.0f;
}

static HRESULT WINAPI ev_SetMasterVolumeLevel(IAudioEndpointVolume *i, float db, LPCGUID ctx)
{
    (void)i, (void)ctx;
    return set_chan(-1, from_db(db));
}

static HRESULT WINAPI ev_SetMasterVolumeLevelScalar(IAudioEndpointVolume *i, float s, LPCGUID ctx)
{
    (void)i, (void)ctx;
    return set_chan(-1, s);
}

static HRESULT WINAPI ev_GetMasterVolumeLevel(IAudioEndpointVolume *i, float *db)
{
    (void)i;
    if (!db)
        return E_POINTER;
    *db = to_db(get_chan(-1));
    return S_OK;
}

static HRESULT WINAPI ev_GetMasterVolumeLevelScalar(IAudioEndpointVolume *i, float *s)
{
    (void)i;
    if (!s)
        return E_POINTER;
    *s = get_chan(-1);
    return S_OK;
}

static HRESULT WINAPI ev_SetChannelVolumeLevel(IAudioEndpointVolume *i, UINT ch, float db, LPCGUID ctx)
{
    (void)i, (void)ctx;
    return ch > 1 ? E_INVALIDARG : set_chan((int)ch, from_db(db));
}

static HRESULT WINAPI ev_SetChannelVolumeLevelScalar(IAudioEndpointVolume *i, UINT ch, float s, LPCGUID ctx)
{
    (void)i, (void)ctx;
    return ch > 1 ? E_INVALIDARG : set_chan((int)ch, s);
}

static HRESULT WINAPI ev_GetChannelVolumeLevel(IAudioEndpointVolume *i, UINT ch, float *db)
{
    (void)i;
    if (!db)
        return E_POINTER;
    if (ch > 1)
        return E_INVALIDARG;
    *db = to_db(get_chan((int)ch));
    return S_OK;
}

static HRESULT WINAPI ev_GetChannelVolumeLevelScalar(IAudioEndpointVolume *i, UINT ch, float *s)
{
    (void)i;
    if (!s)
        return E_POINTER;
    if (ch > 1)
        return E_INVALIDARG;
    *s = get_chan((int)ch);
    return S_OK;
}

static HRESULT WINAPI ev_SetMute(IAudioEndpointVolume *i, BOOL m, LPCGUID ctx)
{
    DWORD v[3];
    (void)i, (void)ctx;
    volume_get(v);
    v[2] = m ? 1 : 0;
    volume_set(v);
    return S_OK;
}

static HRESULT WINAPI ev_GetMute(IAudioEndpointVolume *i, BOOL *m)
{
    DWORD v[3];
    (void)i;
    if (!m)
        return E_POINTER;
    volume_get(v);
    *m = v[2] != 0;
    return S_OK;
}

static HRESULT WINAPI ev_GetVolumeStepInfo(IAudioEndpointVolume *i, UINT *step, UINT *count)
{
    (void)i;
    if (!step && !count)
        return E_POINTER;
    if (count)
        *count = 101;
    if (step)
        *step = (UINT)(get_chan(-1) * 100.0f + 0.5f);
    return S_OK;
}

static HRESULT WINAPI ev_VolumeStepUp(IAudioEndpointVolume *i, LPCGUID ctx)
{
    float s = get_chan(-1) + 0.01f;
    (void)i, (void)ctx;
    return set_chan(-1, s > 1.0f ? 1.0f : s);
}

static HRESULT WINAPI ev_VolumeStepDown(IAudioEndpointVolume *i, LPCGUID ctx)
{
    float s = get_chan(-1) - 0.01f;
    (void)i, (void)ctx;
    return set_chan(-1, s < 0.0f ? 0.0f : s);
}

static HRESULT WINAPI ev_QueryHardwareSupport(IAudioEndpointVolume *i, DWORD *m)
{
    (void)i;
    if (!m)
        return E_POINTER;
    *m = 0;
    return S_OK;
}

static HRESULT WINAPI ev_GetVolumeRange(IAudioEndpointVolume *i, float *min, float *max, float *inc)
{
    (void)i;
    if (!min || !max || !inc)
        return E_POINTER;
    *min = -96.0f, *max = 0.0f, *inc = 0.375f;
    return S_OK;
}

static const IAudioEndpointVolumeVtbl ev_vtbl = {
    ev_QueryInterface, ev_AddRef, ev_Release, ev_RegisterControlChangeNotify, ev_UnregisterControlChangeNotify,
    ev_GetChannelCount, ev_SetMasterVolumeLevel, ev_SetMasterVolumeLevelScalar, ev_GetMasterVolumeLevel,
    ev_GetMasterVolumeLevelScalar, ev_SetChannelVolumeLevel, ev_SetChannelVolumeLevelScalar, ev_GetChannelVolumeLevel,
    ev_GetChannelVolumeLevelScalar, ev_SetMute, ev_GetMute, ev_GetVolumeStepInfo, ev_VolumeStepUp, ev_VolumeStepDown,
    ev_QueryHardwareSupport, ev_GetVolumeRange,
};

/* ---- the property store: the endpoint's names and format ---- */

typedef struct props {
    IPropertyStore IPropertyStore_iface;
    LONG refs;
} props;

static const PROPERTYKEY *const keys[] = {
    &PKEY_Device_FriendlyName, &PKEY_Device_DeviceDesc, &PKEY_DeviceInterface_FriendlyName,
};

static HRESULT WINAPI ps_QueryInterface(IPropertyStore *i, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IPropertyStore)) {
        *ppv = i;
        IPropertyStore_AddRef(i);
        return S_OK;
    }
    *ppv = 0;
    return E_NOINTERFACE;
}

static ULONG WINAPI ps_AddRef(IPropertyStore *i)
{
    return InterlockedIncrement(&CONTAINING_RECORD(i, props, IPropertyStore_iface)->refs);
}

static ULONG WINAPI ps_Release(IPropertyStore *i)
{
    props *p = CONTAINING_RECORD(i, props, IPropertyStore_iface);
    LONG r = InterlockedDecrement(&p->refs);
    if (!r) {
        HeapFree(GetProcessHeap(), 0, p);
        InterlockedDecrement(&dll_refs);
    }
    return r;
}

static HRESULT WINAPI ps_GetCount(IPropertyStore *i, DWORD *n)
{
    (void)i;
    if (!n)
        return E_POINTER;
    *n = sizeof keys / sizeof *keys + 1;
    return S_OK;
}

static HRESULT WINAPI ps_GetAt(IPropertyStore *i, DWORD k, PROPERTYKEY *key)
{
    (void)i;
    if (!key)
        return E_POINTER;
    if (k < sizeof keys / sizeof *keys)
        *key = *keys[k];
    else if (k == sizeof keys / sizeof *keys)
        *key = PKEY_AudioEngine_DeviceFormat;
    else
        return E_INVALIDARG;
    return S_OK;
}

static HRESULT WINAPI ps_GetValue(IPropertyStore *i, REFPROPERTYKEY key, PROPVARIANT *v)
{
    (void)i;
    if (!v)
        return E_POINTER;
    PropVariantInit(v);
    for (size_t k = 0; k < sizeof keys / sizeof *keys; k++)
        if (IsEqualGUID(&key->fmtid, &keys[k]->fmtid) && key->pid == keys[k]->pid) {
            const WCHAR *s = k == 2 ? L"NOT Audio" : dev_name;
            SIZE_T n = (lstrlenW(s) + 1) * sizeof(WCHAR);
            v->pwszVal = CoTaskMemAlloc(n);
            if (!v->pwszVal)
                return E_OUTOFMEMORY;
            CopyMemory(v->pwszVal, s, n);
            v->vt = VT_LPWSTR;
            return S_OK;
        }
    if (IsEqualGUID(&key->fmtid, &PKEY_AudioEngine_DeviceFormat.fmtid) && key->pid == PKEY_AudioEngine_DeviceFormat.pid) {
        WAVEFORMATEX *f = mix_format();
        if (!f)
            return E_OUTOFMEMORY;
        v->vt = VT_BLOB;
        v->blob.cbSize = sizeof(WAVEFORMATEXTENSIBLE);
        v->blob.pBlobData = (BYTE *)f;
        return S_OK;
    }
    return S_OK;                        /* (not here: VT_EMPTY, as Windows) */
}

static HRESULT WINAPI ps_SetValue(IPropertyStore *i, REFPROPERTYKEY key, REFPROPVARIANT v)
{
    (void)i, (void)key, (void)v;
    return STG_E_ACCESSDENIED;
}

static HRESULT WINAPI ps_Commit(IPropertyStore *i)
{
    (void)i;
    return S_OK;
}

static const IPropertyStoreVtbl ps_vtbl = {
    ps_QueryInterface, ps_AddRef, ps_Release, ps_GetCount, ps_GetAt, ps_GetValue, ps_SetValue, ps_Commit,
};

/* ---- the device (one, static: its references counted but never freed) ---- */

static IMMDevice device;
static IMMEndpoint endpoint;

static HRESULT WINAPI dv_QueryInterface(IMMDevice *i, REFIID riid, void **ppv)
{
    (void)i;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMMDevice))
        *ppv = &device;
    else if (IsEqualIID(riid, &IID_IMMEndpoint))
        *ppv = &endpoint;
    else {
        *ppv = 0;
        return E_NOINTERFACE;
    }
    return S_OK;
}

static ULONG WINAPI dv_AddRef(IMMDevice *i) { (void)i; return 2; }
static ULONG WINAPI dv_Release(IMMDevice *i) { (void)i; return 1; }

static HRESULT WINAPI dv_Activate(IMMDevice *i, REFIID riid, DWORD ctx, PROPVARIANT *params, void **ppv)
{
    (void)i, (void)ctx, (void)params;
    if (!ppv)
        return E_POINTER;
    *ppv = 0;
    if (IsEqualIID(riid, &IID_IAudioClient))
        return client_new(ppv);
    if (IsEqualIID(riid, &IID_IAudioEndpointVolume)) {
        epvol *e = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *e);
        if (!e)
            return E_OUTOFMEMORY;
        e->IAudioEndpointVolume_iface.lpVtbl = (IAudioEndpointVolumeVtbl *)&ev_vtbl;
        e->refs = 1;
        InterlockedIncrement(&dll_refs);
        *ppv = &e->IAudioEndpointVolume_iface;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static HRESULT WINAPI dv_OpenPropertyStore(IMMDevice *i, DWORD mode, IPropertyStore **out)
{
    (void)i, (void)mode;
    if (!out)
        return E_POINTER;
    props *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *p);
    if (!p)
        return E_OUTOFMEMORY;
    p->IPropertyStore_iface.lpVtbl = (IPropertyStoreVtbl *)&ps_vtbl;
    p->refs = 1;
    InterlockedIncrement(&dll_refs);
    *out = &p->IPropertyStore_iface;
    return S_OK;
}

static HRESULT WINAPI dv_GetId(IMMDevice *i, LPWSTR *id)
{
    (void)i;
    if (!id)
        return E_POINTER;
    SIZE_T n = sizeof dev_id;
    *id = CoTaskMemAlloc(n);
    if (!*id)
        return E_OUTOFMEMORY;
    CopyMemory(*id, dev_id, n);
    return S_OK;
}

static HRESULT WINAPI dv_GetState(IMMDevice *i, DWORD *s)
{
    (void)i;
    if (!s)
        return E_POINTER;
    *s = DEVICE_STATE_ACTIVE;
    return S_OK;
}

static const IMMDeviceVtbl dv_vtbl = {
    dv_QueryInterface, dv_AddRef, dv_Release, dv_Activate, dv_OpenPropertyStore, dv_GetId, dv_GetState,
};
static IMMDevice device = { (IMMDeviceVtbl *)&dv_vtbl };

static HRESULT WINAPI ep_QueryInterface(IMMEndpoint *i, REFIID riid, void **ppv)
{
    (void)i;
    return dv_QueryInterface(&device, riid, ppv);
}
static ULONG WINAPI ep_AddRef(IMMEndpoint *i) { (void)i; return 2; }
static ULONG WINAPI ep_Release(IMMEndpoint *i) { (void)i; return 1; }

static HRESULT WINAPI ep_GetDataFlow(IMMEndpoint *i, EDataFlow *f)
{
    (void)i;
    if (!f)
        return E_POINTER;
    *f = eRender;
    return S_OK;
}

static const IMMEndpointVtbl ep_vtbl = { ep_QueryInterface, ep_AddRef, ep_Release, ep_GetDataFlow };
static IMMEndpoint endpoint = { (IMMEndpointVtbl *)&ep_vtbl };

/* ---- a collection: the device, or none ---- */

typedef struct coll {
    IMMDeviceCollection IMMDeviceCollection_iface;
    LONG refs;
    UINT n;
} coll;

static HRESULT WINAPI co_QueryInterface(IMMDeviceCollection *i, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMMDeviceCollection)) {
        *ppv = i;
        IMMDeviceCollection_AddRef(i);
        return S_OK;
    }
    *ppv = 0;
    return E_NOINTERFACE;
}

static ULONG WINAPI co_AddRef(IMMDeviceCollection *i)
{
    return InterlockedIncrement(&CONTAINING_RECORD(i, coll, IMMDeviceCollection_iface)->refs);
}

static ULONG WINAPI co_Release(IMMDeviceCollection *i)
{
    coll *c = CONTAINING_RECORD(i, coll, IMMDeviceCollection_iface);
    LONG r = InterlockedDecrement(&c->refs);
    if (!r) {
        HeapFree(GetProcessHeap(), 0, c);
        InterlockedDecrement(&dll_refs);
    }
    return r;
}

static HRESULT WINAPI co_GetCount(IMMDeviceCollection *i, UINT *n)
{
    if (!n)
        return E_POINTER;
    *n = CONTAINING_RECORD(i, coll, IMMDeviceCollection_iface)->n;
    return S_OK;
}

static HRESULT WINAPI co_Item(IMMDeviceCollection *i, UINT k, IMMDevice **d)
{
    if (!d)
        return E_POINTER;
    *d = 0;
    if (k >= CONTAINING_RECORD(i, coll, IMMDeviceCollection_iface)->n)
        return E_INVALIDARG;
    *d = &device;
    return S_OK;
}

static const IMMDeviceCollectionVtbl co_vtbl = { co_QueryInterface, co_AddRef, co_Release, co_GetCount, co_Item };

/* ---- the enumerator ---- */

typedef struct enumr {
    IMMDeviceEnumerator IMMDeviceEnumerator_iface;
    LONG refs;
} enumr;

static HRESULT WINAPI en_QueryInterface(IMMDeviceEnumerator *i, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMMDeviceEnumerator)) {
        *ppv = i;
        IMMDeviceEnumerator_AddRef(i);
        return S_OK;
    }
    *ppv = 0;
    return E_NOINTERFACE;
}

static ULONG WINAPI en_AddRef(IMMDeviceEnumerator *i)
{
    return InterlockedIncrement(&CONTAINING_RECORD(i, enumr, IMMDeviceEnumerator_iface)->refs);
}

static ULONG WINAPI en_Release(IMMDeviceEnumerator *i)
{
    enumr *e = CONTAINING_RECORD(i, enumr, IMMDeviceEnumerator_iface);
    LONG r = InterlockedDecrement(&e->refs);
    if (!r) {
        HeapFree(GetProcessHeap(), 0, e);
        InterlockedDecrement(&dll_refs);
    }
    return r;
}

static HRESULT WINAPI en_EnumAudioEndpoints(IMMDeviceEnumerator *i, EDataFlow flow, DWORD mask,
                                            IMMDeviceCollection **out)
{
    (void)i;
    if (!out)
        return E_POINTER;
    if (flow != eRender && flow != eCapture && flow != eAll)
        return E_INVALIDARG;
    coll *c = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *c);
    if (!c)
        return E_OUTOFMEMORY;
    c->IMMDeviceCollection_iface.lpVtbl = (IMMDeviceCollectionVtbl *)&co_vtbl;
    c->refs = 1;
    c->n = flow != eCapture && (mask & DEVICE_STATE_ACTIVE) ? 1 : 0;
    InterlockedIncrement(&dll_refs);
    *out = &c->IMMDeviceCollection_iface;
    return S_OK;
}

static HRESULT WINAPI en_GetDefaultAudioEndpoint(IMMDeviceEnumerator *i, EDataFlow flow, ERole role, IMMDevice **d)
{
    (void)i, (void)role;
    if (!d)
        return E_POINTER;
    *d = 0;
    if (flow != eRender)
        return flow == eCapture ? HRESULT_FROM_WIN32(ERROR_NOT_FOUND) : E_INVALIDARG;
    *d = &device;
    return S_OK;
}

static HRESULT WINAPI en_GetDevice(IMMDeviceEnumerator *i, LPCWSTR id, IMMDevice **d)
{
    (void)i;
    if (!id || !d)
        return E_POINTER;
    *d = 0;
    if (lstrcmpiW(id, dev_id))
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    *d = &device;
    return S_OK;
}

static HRESULT WINAPI en_RegisterEndpointNotificationCallback(IMMDeviceEnumerator *i, IMMNotificationClient *c)
{
    (void)i;
    return c ? S_OK : E_POINTER;        /* (nothing ever changes: never called) */
}

static HRESULT WINAPI en_UnregisterEndpointNotificationCallback(IMMDeviceEnumerator *i, IMMNotificationClient *c)
{
    (void)i;
    return c ? S_OK : E_POINTER;
}

static const IMMDeviceEnumeratorVtbl en_vtbl = {
    en_QueryInterface, en_AddRef, en_Release, en_EnumAudioEndpoints, en_GetDefaultAudioEndpoint, en_GetDevice,
    en_RegisterEndpointNotificationCallback, en_UnregisterEndpointNotificationCallback,
};

/* ---- the class factory, the DLL ---- */

static HRESULT WINAPI cf_QueryInterface(IClassFactory *i, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory)) {
        *ppv = i;
        return S_OK;
    }
    *ppv = 0;
    return E_NOINTERFACE;
}

static ULONG WINAPI cf_AddRef(IClassFactory *i) { (void)i; return 2; }
static ULONG WINAPI cf_Release(IClassFactory *i) { (void)i; return 1; }

static HRESULT WINAPI cf_CreateInstance(IClassFactory *i, IUnknown *outer, REFIID riid, void **ppv)
{
    (void)i;
    if (!ppv)
        return E_POINTER;
    *ppv = 0;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    enumr *e = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *e);
    if (!e)
        return E_OUTOFMEMORY;
    e->IMMDeviceEnumerator_iface.lpVtbl = (IMMDeviceEnumeratorVtbl *)&en_vtbl;
    e->refs = 1;
    InterlockedIncrement(&dll_refs);
    HRESULT r = en_QueryInterface(&e->IMMDeviceEnumerator_iface, riid, ppv);
    en_Release(&e->IMMDeviceEnumerator_iface);
    return r;
}

static HRESULT WINAPI cf_LockServer(IClassFactory *i, BOOL lock)
{
    (void)i;
    if (lock)
        InterlockedIncrement(&dll_refs);
    else
        InterlockedDecrement(&dll_refs);
    return S_OK;
}

static const IClassFactoryVtbl cf_vtbl = { cf_QueryInterface, cf_AddRef, cf_Release, cf_CreateInstance, cf_LockServer };
static IClassFactory factory = { (IClassFactoryVtbl *)&cf_vtbl };

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = 0;
    if (!IsEqualGUID(clsid, &NOT_CLSID_MMDeviceEnumerator))
        return CLASS_E_CLASSNOTAVAILABLE;
    return cf_QueryInterface(&factory, riid, ppv);
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return dll_refs ? S_FALSE : S_OK;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, void *res)
{
    (void)res;
    if (why == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        InitializeCriticalSection(&fifo_lock);
    }
    return TRUE;
}
