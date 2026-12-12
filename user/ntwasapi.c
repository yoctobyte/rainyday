/* ntwasapi: WASAPI through NOT's mmdevapi (ticket 0124; not/drv/notmmdev.c), run by tools/wasapi-check.sh: the
   default render endpoint, its name, its mix format; a shared, event-driven client fed half a second of a 440 Hz
   tone and drained, its position; the endpoint volume set and read back. Then not-audio's record (its file
   backend's log, Z:\\tmp\\audio\\audio.log): the check compares the tone's bytes and hash with it. */
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <math.h>
#include <stdio.h>

static unsigned long long fnv(const BYTE *b, DWORD n, unsigned long long h)
{
    for (DWORD i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

static void wasapi(void)
{
    static const CLSID cls = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
    IMMDeviceEnumerator *en = 0;
    IMMDevice *dev = 0;
    IAudioClient *ac = 0;
    IAudioRenderClient *rc = 0;
    IAudioClock *ck = 0;
    WAVEFORMATEX *mf = 0;
    HRESULT hr = CoInitializeEx(0, COINIT_MULTITHREADED);
    hr = CoCreateInstance(&cls, 0, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&en);
    if (FAILED(hr)) {
        printf("ntwasapi: no enumerator %#lx\n", hr);
        return;
    }
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev);
    IMMDevice *cap = 0;
    HRESULT hc = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eCapture, eConsole, &cap);
    IMMDeviceCollection *col = 0;
    UINT nr = 0;
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &col))) {
        IMMDeviceCollection_GetCount(col, &nr);
        IMMDeviceCollection_Release(col);
    }
    printf("ntwasapi: render default %#lx, %u render endpoints, capture default %#lx\n", hr, nr, hc);
    if (FAILED(hr))
        goto out;
    IPropertyStore *ps;
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &ps))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(IPropertyStore_GetValue(ps, &PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            printf("ntwasapi: \"%ls\"\n", v.pwszVal);
        PropVariantClear(&v);
        IPropertyStore_Release(ps);
    }
    hr = IMMDevice_Activate(dev, &IID_IAudioClient, CLSCTX_ALL, 0, (void **)&ac);
    if (FAILED(hr) || FAILED(IAudioClient_GetMixFormat(ac, &mf))) {
        printf("ntwasapi: no client %#lx\n", hr);
        goto out;
    }
    HANDLE ev = CreateEventW(0, FALSE, FALSE, 0);
    UINT32 frames = 0;
    hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 1000000, 0, mf, 0);
    if (SUCCEEDED(hr))
        hr = IAudioClient_SetEventHandle(ac, ev);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetBufferSize(ac, &frames);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetService(ac, &IID_IAudioRenderClient, (void **)&rc);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetService(ac, &IID_IAudioClock, (void **)&ck);
    printf("ntwasapi: %lu Hz, %u channels, %u bits, initialized %#lx, buffer %u frames\n", mf->nSamplesPerSec,
           mf->nChannels, mf->wBitsPerSample, hr, frames);
    if (FAILED(hr))
        goto out;
    UINT32 total = mf->nSamplesPerSec / 2, given = 0, ch = mf->nChannels;
    unsigned long long hash = 0xcbf29ce484222325ull;
    DWORD t0 = GetTickCount();
    BOOL started = FALSE;
    while (given < total && GetTickCount() - t0 < 10000) {
        UINT32 pad = 0, n;
        IAudioClient_GetCurrentPadding(ac, &pad);
        n = frames - pad;
        if (n > total - given)
            n = total - given;
        BYTE *b;
        if (n && SUCCEEDED(IAudioRenderClient_GetBuffer(rc, n, &b))) {
            float *f = (float *)b;
            for (UINT32 i = 0; i < n; i++)
                for (UINT32 c = 0; c < ch; c++)
                    f[i * ch + c] = (float)(0.25 * sin(2 * 3.14159265358979 * 440 * (given + i) / mf->nSamplesPerSec));
            hash = fnv(b, n * mf->nBlockAlign, hash);
            IAudioRenderClient_ReleaseBuffer(rc, n, 0);
            given += n;
        }
        if (!started) {
            IAudioClient_Start(ac);
            started = TRUE;
        }
        WaitForSingleObject(ev, 2000);
    }
    UINT32 pad = 1;
    while (pad && GetTickCount() - t0 < 10000) {
        WaitForSingleObject(ev, 2000);
        IAudioClient_GetCurrentPadding(ac, &pad);
    }
    UINT64 pos = 0, freq = 0;
    IAudioClock_GetFrequency(ck, &freq);
    IAudioClock_GetPosition(ck, &pos, 0);
    hr = IAudioClient_Stop(ac);
    printf("ntwasapi drained %d, position %llu of %u frames (frequency %llu), stopped %#lx\n", pad == 0,
           (unsigned long long)pos, total, (unsigned long long)freq, hr);
    printf("ntwasapi tone %u bytes, hash %016llx\n", total * mf->nBlockAlign, hash);
    IAudioEndpointVolume *vol;
    if (SUCCEEDED(IMMDevice_Activate(dev, &IID_IAudioEndpointVolume, CLSCTX_ALL, 0, (void **)&vol))) {
        float a = 0, b = 0;
        IAudioEndpointVolume_GetMasterVolumeLevelScalar(vol, &a);
        IAudioEndpointVolume_SetMasterVolumeLevelScalar(vol, 0.25f, 0);
        IAudioEndpointVolume_GetMasterVolumeLevelScalar(vol, &b);
        printf("ntwasapi endpoint volume set 0.25 read %.2f\n", b);
        IAudioEndpointVolume_SetMasterVolumeLevelScalar(vol, a, 0);
        IAudioEndpointVolume_Release(vol);
    }
out:
    if (ck)
        IAudioClock_Release(ck);
    if (rc)
        IAudioRenderClient_Release(rc);
    if (ac)
        IAudioClient_Release(ac);
    CoTaskMemFree(mf);
    if (en)
        IMMDeviceEnumerator_Release(en);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    wasapi();
    Sleep(1000);                        /* (the helper's record of the stream, closed) */
    FILE *f = fopen("Z:\\tmp\\audio\\audio.log", "r");
    char l[256];
    while (f && fgets(l, sizeof l, f))
        printf("ntwasapi: audio: %s", l);
    if (f)
        fclose(f);
    printf("ntwasapi: done\n");
    return 0;
}
