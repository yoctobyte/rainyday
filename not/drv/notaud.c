/* notaud.drv: NOT's sound driver for winmm (ticket 0101). ReactOS's winmm takes its devices from the drivers its
   registry names (Drivers32: "wave", "mixer"); ReactOS's own, wdmaud, needs kernel audio that NOT has none of.
   This one plays through the host instead: one wave-out device whose buffers go, in frames, into the FIFO of NOT's
   audio helper (not/not-audio.c, which plays them through the host's sound server, PipeWire or PulseAudio), and one
   mixer: the master volume and mute, kept in the registry (every program sees the same) and sent to the helper,
   which applies them. A buffer is done when the helper has taken it: the FIFO, full, holds the writer back, so
   programs are paced by the host's playing.

   The FIFO's frames (each at most PIPE_BUF bytes: written whole, whoever else writes): a header, then its payload.
     u32 magic 'NOTA', u32 stream (the process and its device opened), u16 type, u16 payload length, u32 0
     1 OPEN:   u32 rate, u16 channels, u16 bits, u16 float (1: IEEE float), u16 0
     2 DATA:   the samples, as opened
     3 CLOSE
     4 VOLUME: u32 left, u32 right (0..65535), u32 mute (stream 0: the master) */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <mmreg.h>

#define FRAME_MAX   4096                /* (PIPE_BUF) */
#define HDR         16
#define MAGIC       0x41544f4e          /* 'NOTA' */

static const WCHAR fifo_default[] = L"Z:\\var\\lib\\not\\audio";
static HANDLE fifo = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION lock;
static LONG streams;

static void fifo_path(WCHAR *p, DWORD n)   /* (HKLM\Software\NOT\Audio "Fifo", else NOT's state directory's) */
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

static BOOL there(void)                 /* (a helper to play to: its FIFO) */
{
    WCHAR p[MAX_PATH];
    fifo_path(p, MAX_PATH);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static BOOL send_frame(DWORD stream, WORD type, const void *data, DWORD len)
{
    BYTE f[FRAME_MAX];
    DWORD w;
    EnterCriticalSection(&lock);
    if (fifo == INVALID_HANDLE_VALUE) {
        WCHAR p[MAX_PATH];
        fifo_path(p, MAX_PATH);
        fifo = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    }
    HANDLE h = fifo;
    LeaveCriticalSection(&lock);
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

/* ---- the master volume: the registry's (HKCU\Software\NOT\Audio "Volume": left, right, mute) ---- */

static void volume_get(DWORD v[3])
{
    HKEY k;
    DWORD t, sz = 12;
    v[0] = v[1] = 0xFFFF, v[2] = 0;
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\NOT\\Audio", 0, KEY_READ, &k)) {
        DWORD x[3];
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

/* ---- wave out ---- */

struct wout {
    WAVEOPENDESC desc;
    WORD cbflags;                       /* (DriverCallback's: the callback's kind) */
    DWORD stream, block;                /* (block: bytes a sample frame) */
    WAVEHDR *head, *tail;               /* (the queue: lpNext) */
    HANDLE wake, thread;
    BOOL paused, quit;
    ULONGLONG played;                   /* (bytes taken by the helper) */
    CRITICAL_SECTION cs;
};

static void notify(struct wout *w, UINT msg, DWORD_PTR p1)
{
    DriverCallback(w->desc.dwCallback, w->cbflags, (HDRVR)w->desc.hWave, msg, w->desc.dwInstance, p1, 0);
}

static DWORD WINAPI wout_thread(void *arg)
{
    struct wout *w = arg;
    for (;;) {
        EnterCriticalSection(&w->cs);
        WAVEHDR *h = w->paused ? 0 : w->head;
        BOOL quit = w->quit;
        LeaveCriticalSection(&w->cs);
        if (quit)
            return 0;
        if (!h) {
            WaitForSingleObject(w->wake, INFINITE);
            continue;
        }
        /* (a buffer in frames: whole sample frames each) */
        DWORD chunk = (FRAME_MAX - HDR) / w->block * w->block, off = 0;
        while (off < h->dwBufferLength) {
            DWORD n = h->dwBufferLength - off < chunk ? h->dwBufferLength - off : chunk;
            if (!send_frame(w->stream, 2, h->lpData + off, n))
                break;
            off += n;
            EnterCriticalSection(&w->cs);
            w->played += n;
            BOOL stop = w->head != h;   /* (reset meanwhile) */
            LeaveCriticalSection(&w->cs);
            if (stop)
                break;
        }
        EnterCriticalSection(&w->cs);
        BOOL mine = w->head == h;
        if (mine) {
            w->head = h->lpNext;
            if (!w->head)
                w->tail = 0;
        }
        LeaveCriticalSection(&w->cs);
        if (mine) {
            h->dwFlags = (h->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
            notify(w, WOM_DONE, (DWORD_PTR)h);
        }
    }
}

#define FMT(d) ((const WAVEFORMATEX *)(d)->lpFormat)      /* (the headers say WAVEFORMAT: it is WAVEFORMATEX) */

static BOOL format_ok(const WAVEFORMATEX *f, WORD *isfloat)
{
    static const GUID base = { 0, 0, 0x10, { 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71 } };  /* (KSDATAFORMAT_SUBTYPE_*'s) */
    WORD tag = f->wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22) {
        GUID g = ((const WAVEFORMATEXTENSIBLE *)f)->SubFormat;
        DWORD t = g.Data1;
        g.Data1 = 0;
        tag = IsEqualGUID(&g, &base) && (t == WAVE_FORMAT_PCM || t == WAVE_FORMAT_IEEE_FLOAT) ? (WORD)t : 0;
    }
    *isfloat = tag == WAVE_FORMAT_IEEE_FLOAT;
    if (tag == WAVE_FORMAT_PCM)
        return (f->wBitsPerSample == 8 || f->wBitsPerSample == 16 || f->wBitsPerSample == 24 ||
                f->wBitsPerSample == 32) && f->nChannels >= 1 && f->nChannels <= 8 && f->nSamplesPerSec >= 1000 &&
               f->nSamplesPerSec <= 192000;
    if (tag == WAVE_FORMAT_IEEE_FLOAT)
        return f->wBitsPerSample == 32 && f->nChannels >= 1 && f->nChannels <= 8;
    return FALSE;
}

static DWORD wout_open(DWORD_PTR *user, WAVEOPENDESC *d, DWORD flags)
{
    WORD isfloat;
    if (!d || !d->lpFormat)
        return MMSYSERR_INVALPARAM;
    if (!format_ok(FMT(d), &isfloat))
        return WAVERR_BADFORMAT;
    if (flags & WAVE_FORMAT_QUERY)
        return MMSYSERR_NOERROR;
    struct wout *w = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *w);
    if (!w)
        return MMSYSERR_NOMEM;
    w->desc = *d;
    w->cbflags = HIWORD(flags & CALLBACK_TYPEMASK);
    w->block = FMT(d)->nBlockAlign ? FMT(d)->nBlockAlign : 1;
    w->stream = GetCurrentProcessId() << 8 | (DWORD)(InterlockedIncrement(&streams) & 0xFF);
    struct { DWORD rate; WORD ch, bits, fl, z; } o = { FMT(d)->nSamplesPerSec, FMT(d)->nChannels,
                                                      FMT(d)->wBitsPerSample, isfloat, 0 };
    if (!send_frame(w->stream, 1, &o, sizeof o)) {
        HeapFree(GetProcessHeap(), 0, w);
        return MMSYSERR_NODRIVER;
    }
    InitializeCriticalSection(&w->cs);
    w->wake = CreateEventW(0, FALSE, FALSE, 0);
    w->thread = CreateThread(0, 0, wout_thread, w, 0, 0);
    *user = (DWORD_PTR)w;
    notify(w, WOM_OPEN, 0);
    return MMSYSERR_NOERROR;
}

static DWORD wout_reset(struct wout *w)     /* (every buffer back, done) */
{
    EnterCriticalSection(&w->cs);
    WAVEHDR *h = w->head;
    w->head = w->tail = 0;
    w->paused = FALSE;
    LeaveCriticalSection(&w->cs);
    for (WAVEHDR *n; h; h = n) {
        n = h->lpNext;
        h->dwFlags = (h->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
        notify(w, WOM_DONE, (DWORD_PTR)h);
    }
    return MMSYSERR_NOERROR;
}

DWORD WINAPI wodMessage(UINT dev, UINT msg, DWORD_PTR user, DWORD_PTR p1, DWORD_PTR p2)
{
    struct wout *w = (struct wout *)user;
    switch (msg) {
    case DRVM_INIT: case DRVM_EXIT: case DRVM_ENABLE: case DRVM_DISABLE:
        return MMSYSERR_NOERROR;
    case WODM_GETNUMDEVS:
        return there() ? 1 : 0;
    case WODM_GETDEVCAPS: {
        WAVEOUTCAPSW c = { 0 };
        if (dev)
            return MMSYSERR_BADDEVICEID;
        c.wMid = 0xFF, c.wPid = 0x100, c.vDriverVersion = 0x0100;
        lstrcpyW(c.szPname, L"NOT: the host's sound");
        c.dwFormats = 0xFFFFF;
        c.wChannels = 2;
        c.dwSupport = WAVECAPS_VOLUME | WAVECAPS_LRVOLUME | WAVECAPS_SAMPLEACCURATE;
        CopyMemory((void *)p1, &c, p2 < sizeof c ? p2 : sizeof c);
        return MMSYSERR_NOERROR;
    }
    case WODM_OPEN:
        return dev ? MMSYSERR_BADDEVICEID : wout_open((DWORD_PTR *)user, (WAVEOPENDESC *)p1, (DWORD)p2);
    case WODM_CLOSE:
        if (!w)
            return MMSYSERR_INVALHANDLE;
        if (w->head)
            return WAVERR_STILLPLAYING;
        EnterCriticalSection(&w->cs);
        w->quit = TRUE;
        LeaveCriticalSection(&w->cs);
        SetEvent(w->wake);
        WaitForSingleObject(w->thread, INFINITE);
        CloseHandle(w->thread);
        CloseHandle(w->wake);
        send_frame(w->stream, 3, 0, 0);
        notify(w, WOM_CLOSE, 0);
        DeleteCriticalSection(&w->cs);
        HeapFree(GetProcessHeap(), 0, w);
        return MMSYSERR_NOERROR;
    case WODM_WRITE: {
        WAVEHDR *h = (WAVEHDR *)p1;
        if (!w || !h)
            return MMSYSERR_INVALPARAM;
        if (!(h->dwFlags & WHDR_PREPARED))
            return WAVERR_UNPREPARED;
        if (h->dwFlags & WHDR_INQUEUE)
            return WAVERR_STILLPLAYING;
        h->dwFlags = (h->dwFlags & ~WHDR_DONE) | WHDR_INQUEUE;
        h->lpNext = 0;
        EnterCriticalSection(&w->cs);
        if (w->tail)
            w->tail->lpNext = h;
        else
            w->head = h;
        w->tail = h;
        LeaveCriticalSection(&w->cs);
        SetEvent(w->wake);
        return MMSYSERR_NOERROR;
    }
    case WODM_PREPARE: case WODM_UNPREPARE:
        return MMSYSERR_NOTSUPPORTED;   /* (winmm's own) */
    case WODM_PAUSE:
        if (w) {
            EnterCriticalSection(&w->cs);
            w->paused = TRUE;
            LeaveCriticalSection(&w->cs);
        }
        return MMSYSERR_NOERROR;
    case WODM_RESTART:
        if (w) {
            EnterCriticalSection(&w->cs);
            w->paused = FALSE;
            LeaveCriticalSection(&w->cs);
            SetEvent(w->wake);
        }
        return MMSYSERR_NOERROR;
    case WODM_RESET:
        return w ? wout_reset(w) : MMSYSERR_INVALHANDLE;
    case WODM_BREAKLOOP:
        return MMSYSERR_NOERROR;
    case WODM_GETPOS: {
        MMTIME *t = (MMTIME *)p1;
        if (!w || !t)
            return MMSYSERR_INVALPARAM;
        EnterCriticalSection(&w->cs);
        ULONGLONG b = w->played;
        LeaveCriticalSection(&w->cs);
        DWORD rate = FMT(&w->desc)->nSamplesPerSec, samples = (DWORD)(b / w->block);
        switch (t->wType) {
        case TIME_SAMPLES: t->u.sample = samples; break;
        case TIME_MS: t->u.ms = (DWORD)((ULONGLONG)samples * 1000 / rate); break;
        default: t->wType = TIME_BYTES; t->u.cb = (DWORD)b; break;
        }
        return MMSYSERR_NOERROR;
    }
    case WODM_GETVOLUME: {
        DWORD v[3];
        volume_get(v);
        *(DWORD *)p1 = (v[1] << 16) | (v[0] & 0xFFFF);
        return MMSYSERR_NOERROR;
    }
    case WODM_SETVOLUME: {
        DWORD v[3];
        volume_get(v);
        v[0] = p1 & 0xFFFF, v[1] = (p1 >> 16) & 0xFFFF;
        volume_set(v);
        return MMSYSERR_NOERROR;
    }
    case WODM_GETPITCH: case WODM_SETPITCH: case WODM_GETPLAYBACKRATE: case WODM_SETPLAYBACKRATE:
        return MMSYSERR_NOTSUPPORTED;
    }
    return MMSYSERR_NOTSUPPORTED;
}

/* ---- the mixer: one destination (the speakers), two controls: 0 the volume, 1 the mute. Its line's ID is
   Windows' for a first destination (0xFFFF0000: programs, sndvol32 the first, take it as known) ---- */

#define LINE_ID 0xFFFF0000u

static MIXEROPENDESC mixdesc;
static DWORD mixflags;

static void line_fill(MIXERLINEW *l)
{
    DWORD cb = l->cbStruct;
    ZeroMemory(l, cb);
    l->cbStruct = cb;
    l->dwDestination = 0, l->dwSource = 0, l->dwLineID = LINE_ID;
    l->fdwLine = MIXERLINE_LINEF_ACTIVE;
    l->dwComponentType = MIXERLINE_COMPONENTTYPE_DST_SPEAKERS;
    l->cChannels = 2, l->cConnections = 0, l->cControls = 2;
    lstrcpyW(l->szShortName, L"Volume");
    lstrcpyW(l->szName, L"Master Volume");
    l->Target.dwType = MIXERLINE_TARGETTYPE_WAVEOUT;
    l->Target.dwDeviceID = 0;
    l->Target.wMid = 0xFF, l->Target.wPid = 0x100, l->Target.vDriverVersion = 0x0100;
    lstrcpyW(l->Target.szPname, L"NOT: the host's sound");
}

static void control_fill(MIXERCONTROLW *c, DWORD id)
{
    ZeroMemory(c, sizeof *c);
    c->cbStruct = sizeof *c;
    c->dwControlID = id;
    if (id == 0) {
        c->dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
        lstrcpyW(c->szShortName, L"Volume");
        lstrcpyW(c->szName, L"Master Volume");
        c->Bounds.dwMinimum = 0, c->Bounds.dwMaximum = 0xFFFF;
        c->Metrics.cSteps = 0x10000 / 0x800;
    } else {
        c->dwControlType = MIXERCONTROL_CONTROLTYPE_MUTE;
        c->fdwControl = MIXERCONTROL_CONTROLF_UNIFORM;
        lstrcpyW(c->szShortName, L"Mute");
        lstrcpyW(c->szName, L"Master Mute");
        c->Bounds.dwMinimum = 0, c->Bounds.dwMaximum = 1;
    }
}

static DWORD mix_controls(MIXERLINECONTROLSW *lc, DWORD flags)
{
    if (!lc || lc->cbmxctrl < sizeof(MIXERCONTROLW))
        return MMSYSERR_INVALPARAM;
    switch (flags & MIXER_GETLINECONTROLSF_QUERYMASK) {
    case MIXER_GETLINECONTROLSF_ALL:
        if (lc->dwLineID != LINE_ID)
            return MIXERR_INVALLINE;
        if (lc->cControls < 2)
            return MMSYSERR_INVALPARAM;
        control_fill(lc->pamxctrl, 0);
        control_fill((MIXERCONTROLW *)((BYTE *)lc->pamxctrl + lc->cbmxctrl), 1);
        return MMSYSERR_NOERROR;
    case MIXER_GETLINECONTROLSF_ONEBYID:
        if (lc->dwControlID > 1)
            return MIXERR_INVALCONTROL;
        control_fill(lc->pamxctrl, lc->dwControlID);
        lc->dwLineID = LINE_ID;
        return MMSYSERR_NOERROR;
    case MIXER_GETLINECONTROLSF_ONEBYTYPE:
        if (lc->dwLineID != LINE_ID)
            return MIXERR_INVALLINE;
        if (lc->dwControlType == MIXERCONTROL_CONTROLTYPE_VOLUME)
            control_fill(lc->pamxctrl, 0);
        else if (lc->dwControlType == MIXERCONTROL_CONTROLTYPE_MUTE)
            control_fill(lc->pamxctrl, 1);
        else
            return MIXERR_INVALCONTROL;
        return MMSYSERR_NOERROR;
    }
    return MMSYSERR_NOTSUPPORTED;
}

static DWORD mix_details(MIXERCONTROLDETAILS *d, DWORD flags, BOOL set)
{
    DWORD v[3];
    if (!d || d->dwControlID > 1)
        return MIXERR_INVALCONTROL;
    if ((flags & MIXER_GETCONTROLDETAILSF_QUERYMASK) != MIXER_GETCONTROLDETAILSF_VALUE)
        return MMSYSERR_NOTSUPPORTED;
    DWORD ch = d->cChannels ? d->cChannels : 1;
    volume_get(v);
    if (d->dwControlID == 0) {
        MIXERCONTROLDETAILS_UNSIGNED *u = d->paDetails;
        if (d->cbDetails < sizeof *u)
            return MMSYSERR_INVALPARAM;
        if (set) {
            v[0] = u[0].dwValue & 0xFFFF;
            v[1] = (ch > 1 ? u[1].dwValue : u[0].dwValue) & 0xFFFF;
        } else {
            u[0].dwValue = ch > 1 ? v[0] : (v[0] > v[1] ? v[0] : v[1]);
            if (ch > 1)
                u[1].dwValue = v[1];
        }
    } else {
        MIXERCONTROLDETAILS_BOOLEAN *b = d->paDetails;
        if (d->cbDetails < sizeof *b)
            return MMSYSERR_INVALPARAM;
        if (set)
            v[2] = b[0].fValue != 0;
        else
            b[0].fValue = (LONG)v[2];
    }
    if (set) {
        volume_set(v);
        if (mixdesc.dwCallback)        /* (the mixer's window or callback: the change seen) */
            DriverCallback(mixdesc.dwCallback, HIWORD(mixflags & CALLBACK_TYPEMASK), (HDRVR)mixdesc.hmx,
                           MM_MIXM_CONTROL_CHANGE, mixdesc.dwInstance, d->dwControlID, 0);
    }
    return MMSYSERR_NOERROR;
}

DWORD WINAPI mxdMessage(UINT dev, UINT msg, DWORD_PTR user, DWORD_PTR p1, DWORD_PTR p2)
{
    (void)user;
    switch (msg) {
    case DRVM_INIT: case DRVM_EXIT: case DRVM_ENABLE: case DRVM_DISABLE:
        return MMSYSERR_NOERROR;
    case MXDM_GETNUMDEVS:
        return there() ? 1 : 0;
    case MXDM_GETDEVCAPS: {
        MIXERCAPSW c = { 0 };
        if (dev)
            return MMSYSERR_BADDEVICEID;
        c.wMid = 0xFF, c.wPid = 0x100, c.vDriverVersion = 0x0100;
        lstrcpyW(c.szPname, L"NOT: the host's sound");
        c.cDestinations = 1;
        CopyMemory((void *)p1, &c, p2 < sizeof c ? p2 : sizeof c);
        return MMSYSERR_NOERROR;
    }
    case MXDM_OPEN:
        if (dev)
            return MMSYSERR_BADDEVICEID;
        if (p1)
            mixdesc = *(MIXEROPENDESC *)p1;
        mixflags = (DWORD)p2;
        return MMSYSERR_NOERROR;
    case MXDM_CLOSE:
        ZeroMemory(&mixdesc, sizeof mixdesc);
        return MMSYSERR_NOERROR;
    case MXDM_GETLINEINFO: {
        MIXERLINEW *l = (MIXERLINEW *)p1;
        if (!l || l->cbStruct < sizeof *l)
            return MMSYSERR_INVALPARAM;
        switch (p2 & MIXER_GETLINEINFOF_QUERYMASK) {
        case MIXER_GETLINEINFOF_DESTINATION:
            if (l->dwDestination != 0)
                return MIXERR_INVALLINE;
            break;
        case MIXER_GETLINEINFOF_LINEID:
            if (l->dwLineID != LINE_ID)
                return MIXERR_INVALLINE;
            break;
        case MIXER_GETLINEINFOF_COMPONENTTYPE:
            if (l->dwComponentType != MIXERLINE_COMPONENTTYPE_DST_SPEAKERS)
                return MIXERR_INVALLINE;
            break;
        case MIXER_GETLINEINFOF_TARGETTYPE:
            if (l->Target.dwType != MIXERLINE_TARGETTYPE_WAVEOUT)
                return MIXERR_INVALLINE;
            break;
        default:
            return MIXERR_INVALLINE;    /* (no source lines) */
        }
        line_fill(l);
        return MMSYSERR_NOERROR;
    }
    case MXDM_GETLINECONTROLS:
        return mix_controls((MIXERLINECONTROLSW *)p1, (DWORD)p2);
    case MXDM_GETCONTROLDETAILS:
        return mix_details((MIXERCONTROLDETAILS *)p1, (DWORD)p2, FALSE);
    case MXDM_SETCONTROLDETAILS:
        return mix_details((MIXERCONTROLDETAILS *)p1, (DWORD)p2, TRUE);
    }
    return MMSYSERR_NOTSUPPORTED;
}

/* (no wave in, no aux devices, no MIDI: winmm asks) */
DWORD WINAPI widMessage(UINT dev, UINT msg, DWORD_PTR user, DWORD_PTR p1, DWORD_PTR p2)
{
    (void)dev, (void)user, (void)p1, (void)p2;
    return msg == WIDM_GETNUMDEVS || msg == DRVM_INIT || msg == DRVM_EXIT ? 0 : MMSYSERR_NOTSUPPORTED;
}

DWORD WINAPI auxMessage(UINT dev, UINT msg, DWORD_PTR user, DWORD_PTR p1, DWORD_PTR p2)
{
    (void)dev, (void)user, (void)p1, (void)p2;
    return msg == AUXDM_GETNUMDEVS || msg == DRVM_INIT || msg == DRVM_EXIT ? 0 : MMSYSERR_NOTSUPPORTED;
}

LRESULT WINAPI DriverProc(DWORD_PTR id, HDRVR h, UINT msg, LPARAM p1, LPARAM p2)
{
    switch (msg) {
    case DRV_LOAD: case DRV_FREE: case DRV_OPEN: case DRV_CLOSE: case DRV_ENABLE: case DRV_DISABLE:
    case DRV_INSTALL: case DRV_REMOVE:
        return 1;
    case DRV_QUERYCONFIGURE:
        return 0;
    }
    return DefDriverProc(id, h, msg, p1, p2);
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void *r)
{
    (void)r;
    if (why == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        InitializeCriticalSection(&lock);
    }
    return TRUE;
}
