---
id: 0124
type: feature
area: proc
prio: 50
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: WASAPI/MMDevice through NOT's own mmdevapi over not-audio; aplay (ALSA) fallback; a real-time null sink; pw-cat fixed and checked end to end
---

# 0124 Sound after 0101: WASAPI basics (NOT's mmdevapi), ALSA fallback, a null sink, the tone checked through PipeWire

What and why.

Done when: 

poke 12-12 (owner's order): sound to the host through a helper (not-snd: here not-audio, 0101's), PipeWire or
Pulse first, ALSA as fallback, a null sink without a host; winmm/waveOut, DirectSound and the MMDevice/WASAPI
basics; checked with a tone, the result recorded.

0101 already did: winmm (notaud.drv: wave out, the mixer), DirectSound (Wine's over winmm), not-audio with
pw-cat or pacat and a test file backend. Missing: WASAPI (ReactOS ships no mmdevapi: its tree's, Wine's, is
left out of the build, no longer compiles there, and wants Wine's audio drivers), ALSA, a null sink (without a
player not-audio just ended: no FIFO, so no wave device either), and any check of the real players.

## Log

- 2026-12-12: opened.
- 2026-12-12: open -> working. started
- 2026-12-12: Built (not committed yet):
- not-audio: picks the first output that is really there: PipeWire's socket and pw-cat, then PulseAudio's socket and pacat, then a writable /dev/snd playback device and aplay (ALSA; Windows' packed 24-bit as S24_3LE), else the new null sink. The null sink drops samples at the rate they would play, kept 0.2 s ahead, so programs' positions and timing behave as with a card. A stream whose player dies goes on in the null sink. NOT_AUDIO=null|aplay is new; none still means no helper.
- Bug from 0101: pw-cat was run without --raw, so it took stdin for a sound file and failed at once. Nothing ever played through PipeWire; 0101 could not see it, having no sound server to test with. Fixed.
- WASAPI: not/drv/notmmdev.c is NOT's own mmdevapi.dll. MMDeviceEnumerator offers one render endpoint, 'NOT Speakers', and no capture. Shared-mode IAudioClient (any PCM/float format the players take) with IAudioRenderClient, IAudioClock and ISimpleAudioVolume, event-driven or polled; IAudioEndpointVolume is the mixer's master volume. A client's buffer drains a period at a time into the same FIFO; while the FIFO is full the drain waits, so the padding falls at the host's pace. Registered in machine.reg; built by not-audio-build.sh; shipped by not-bundle.
- rulswtest stages mmdevapi.dll beside notaud.drv. The WASAPI check is its own: tools/wasapi-check.sh runs user/ntwasapi.c in APP mode, which stages its COM imports. Putting ole32 and its COM DLLs into the suite's base set made ntcon hang (2 of 2 runs): a console request NOT never answered, shown by the timing change. That is ticket 0127, not this one.
- Checks: tools/wasapi-check.sh (VM): endpoint, name, mix format 48 kHz/2/float; a half-second 440 Hz tone drained, position 24000 of 24000; its hash the same as not-audio's record; endpoint volume set and read back. tools/not-audio-host-test.sh (host, nothing of the session's sound reached): the null sink's pace (2 s in 2.00 s); a dead player's stream going on; aplay through ALSA's file plugin, the tone bit-exact; pw-cat through a private PipeWire (dummy driver, pipe-tunnel sink, a private WirePlumber with every hardware monitor off), the tone bit-exact after 8192 bytes of the server's silence. Recorded result: all four PASS.
- 2026-12-12: working -> done. Checked: wasapi-check (VM) PASS, not-audio-host-test (null, gone, aplay, pw-cat through a private PipeWire: the tone bit-exact) PASS, plain suite PASS. The ntcon hang seen on the way is 0127.
- 2026-12-12: the WASAPI check is back in rulswtest's base set (ntwasapi, with the COM DLLs staged) now that 0127,
  the console output dropped by a slow terminal, is fixed; tools/wasapi-check.sh is gone.

