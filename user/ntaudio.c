/* ntaudio: sound through NOT's winmm driver (ticket 0101): the mixer there (its volume set and read back), a tone
   played through waveOut (its buffers done, the position moved), and a WAV file played by PlaySound. Each says
   the FNV-1a hash of the samples it gave: the suite compares them with not-audio's record (its file backend).
   And, with "ds", DirectSound (ReactOS's: Wine's, over winmm): a buffer played, its cursor moved. It needs
   Rainyday's winmm (not/reactos/0009): ReactOS's cuts its mixer timer's pointer to 32 bits, and the program faults. */
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned long long fnv(const BYTE *b, DWORD n, unsigned long long h)
{
    for (DWORD i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

static void tone(short *s, int n, int rate, double hz, int ch)
{
    for (int i = 0; i < n; i++)
        for (int c = 0; c < ch; c++)
            s[i * ch + c] = (short)(8000 * sin(2 * 3.14159265358979 * hz * i / rate));
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    printf("ntaudio: %u wave out, %u mixer\n", waveOutGetNumDevs(), mixerGetNumDevs());
    /* the mixer: its line, its volume set and read back */
    HMIXER mx;
    if (!mixerOpen(&mx, 0, 0, 0, MIXER_OBJECTF_MIXER)) {
        MIXERLINEW l = { sizeof l };
        l.dwComponentType = MIXERLINE_COMPONENTTYPE_DST_SPEAKERS;
        MIXERCONTROLW c = { sizeof c };
        MIXERLINECONTROLSW lc = { sizeof lc };
        if (!mixerGetLineInfoW((HMIXEROBJ)mx, &l, MIXER_GETLINEINFOF_COMPONENTTYPE)) {
            lc.dwLineID = l.dwLineID, lc.dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME, lc.cControls = 1;
            lc.cbmxctrl = sizeof c, lc.pamxctrl = &c;
            if (!mixerGetLineControlsW((HMIXEROBJ)mx, &lc, MIXER_GETLINECONTROLSF_ONEBYTYPE)) {
                MIXERCONTROLDETAILS_UNSIGNED v = { 0x8000 }, r = { 0 };
                MIXERCONTROLDETAILS d = { sizeof d, c.dwControlID, 1, { 0 }, sizeof v, &v };
                mixerSetControlDetails((HMIXEROBJ)mx, &d, MIXER_SETCONTROLDETAILSF_VALUE);
                d.paDetails = &r;
                mixerGetControlDetails((HMIXEROBJ)mx, &d, MIXER_GETCONTROLDETAILSF_VALUE);
                printf("ntaudio: mixer \"%ls\", %lu controls, volume set %#lx read %#lx\n", l.szName, l.cControls,
                       v.dwValue, r.dwValue);
                v.dwValue = 0xFFFF;     /* (back up: the samples played below as they are) */
                d.paDetails = &v;
                mixerSetControlDetails((HMIXEROBJ)mx, &d, MIXER_SETCONTROLDETAILSF_VALUE);
            }
        }
        mixerClose(mx);
    }
    /* a tone through waveOut: three buffers of 0.2 s, 22050 Hz mono 16-bit */
    WAVEFORMATEX f = { WAVE_FORMAT_PCM, 1, 22050, 44100, 2, 16, 0 };
    HANDLE ev = CreateEventW(0, FALSE, FALSE, 0);
    HWAVEOUT wo;
    MMRESULT r = waveOutOpen(&wo, WAVE_MAPPER, &f, (DWORD_PTR)ev, 0, CALLBACK_EVENT);
    printf("ntaudio: waveOutOpen %u\n", r);
    if (!r) {
        static short s[3][4410];
        WAVEHDR h[3];
        unsigned long long hash = 0xcbf29ce484222325ull;
        DWORD t0 = GetTickCount();
        for (int i = 0; i < 3; i++) {
            tone(s[i], 4410, 22050, 440.0 * (i + 2) / 2, 1);
            hash = fnv((BYTE *)s[i], sizeof s[i], hash);
            h[i] = (WAVEHDR){ (LPSTR)s[i], sizeof s[i] };
            waveOutPrepareHeader(wo, &h[i], sizeof h[i]);
            waveOutWrite(wo, &h[i], sizeof h[i]);
        }
        int done = 0;
        while (done < 3 && GetTickCount() - t0 < 20000) {
            WaitForSingleObject(ev, 1000);
            done = 0;
            for (int i = 0; i < 3; i++)
                done += (h[i].dwFlags & WHDR_DONE) != 0;
        }
        MMTIME t = { TIME_SAMPLES };
        waveOutGetPosition(wo, &t, sizeof t);
        printf("ntaudio: %d buffers done, position %lu samples\n", done, t.u.sample);
        for (int i = 0; i < 3; i++)
            waveOutUnprepareHeader(wo, &h[i], sizeof h[i]);
        printf("ntaudio: waveOutClose %u\n", waveOutClose(wo));
        printf("ntaudio: tone %u bytes, hash %016llx\n", (unsigned)sizeof s, hash);
    }
    /* a WAV file, by PlaySound: 0.3 s, 11025 Hz stereo 16-bit */
    {
        enum { N = 3307 };
        static short d[N * 2];
        tone(d, N, 11025, 660, 2);
        WCHAR p[MAX_PATH];
        GetTempPathW(MAX_PATH, p);
        lstrcatW(p, L"ntaudio.wav");
        HANDLE fh = CreateFileW(p, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
        DWORD w, dl = sizeof d, riff = 36 + dl;
        WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 2, 11025, 44100, 4, 16, 0 };
        WriteFile(fh, "RIFF", 4, &w, 0), WriteFile(fh, &riff, 4, &w, 0), WriteFile(fh, "WAVEfmt ", 8, &w, 0);
        DWORD fl = 16;
        WriteFile(fh, &fl, 4, &w, 0), WriteFile(fh, &wf, 16, &w, 0);
        WriteFile(fh, "data", 4, &w, 0), WriteFile(fh, &dl, 4, &w, 0), WriteFile(fh, d, dl, &w, 0);
        CloseHandle(fh);
        BOOL ok = PlaySoundW(p, 0, SND_FILENAME | SND_SYNC | SND_NODEFAULT);
        printf("ntaudio: PlaySound %d, %lu bytes, hash %016llx\n", ok, dl, fnv((BYTE *)d, dl, 0xcbf29ce484222325ull));
        DeleteFileW(p);
    }
    /* DirectSound: a secondary buffer of 0.5 s, played once */
    if (argc > 1 && !strcmp(argv[1], "ds")) {
        IDirectSound *ds;
        HRESULT hr = DirectSoundCreate(0, &ds, 0);
        printf("ntaudio: DirectSoundCreate %#lx\n", hr);
        if (SUCCEEDED(hr)) {
            hr = IDirectSound_SetCooperativeLevel(ds, GetDesktopWindow(), DSSCL_PRIORITY);
            WAVEFORMATEX wf = { WAVE_FORMAT_PCM, 2, 22050, 88200, 4, 16, 0 };
            DSBUFFERDESC bd = { sizeof bd, DSBCAPS_GETCURRENTPOSITION2 | DSBCAPS_GLOBALFOCUS, 44100, 0, &wf };
            IDirectSoundBuffer *b;
            hr = IDirectSound_CreateSoundBuffer(ds, &bd, &b, 0);
            printf("ntaudio: CreateSoundBuffer %#lx\n", hr);
            if (SUCCEEDED(hr)) {
                void *p1, *p2;
                DWORD n1, n2, pos = 0, moved = 0;
                if (SUCCEEDED(IDirectSoundBuffer_Lock(b, 0, 44100, &p1, &n1, &p2, &n2, 0))) {
                    tone(p1, n1 / 4, 22050, 550, 2);
                    IDirectSoundBuffer_Unlock(b, p1, n1, p2, n2);
                }
                hr = IDirectSoundBuffer_Play(b, 0, 0, 0);
                DWORD t0 = GetTickCount(), st = DSBSTATUS_PLAYING;
                while (GetTickCount() - t0 < 5000 && (st & DSBSTATUS_PLAYING)) {
                    Sleep(50);
                    if (SUCCEEDED(IDirectSoundBuffer_GetCurrentPosition(b, &pos, 0)) && pos)
                        moved = 1;
                    IDirectSoundBuffer_GetStatus(b, &st);
                }
                DWORD took = GetTickCount() - t0;   /* (0.5 s of sound: played at its pace, 0141) */
                printf("ntaudio: DirectSound played %#lx, cursor moved %lu, stopped %d\n", hr, moved,
                       !(st & DSBSTATUS_PLAYING));
                printf("ntaudio: DirectSound took its time %d\n", took >= 200 && took < 3000);
                printf("ntaudio: DirectSound took %lu ms\n", took);   /* (for the record; not compared) */
                IDirectSoundBuffer_Release(b);
            }
            IDirectSound_Release(ds);
        }
    }
    printf("ntaudio: done\n");
    return 0;
}
