---
id: 0101
type: feature
area: proc
prio: 50
parent:
blocked-by:
owner:
created: 2026-12-10
summary: winmm/wdmaud and mixers to the host's sound server (PipeWire or PulseAudio) through a helper process, as the display helpers: sndvol32 finds no mixer devices, mplay32 plays nothing; DirectSound over it
---

# 0101 M5: sound through the host (winmm, mixers, DirectSound)

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

winmm's wave/mixer devices come from wdmaud (kernel audio in ReactOS); NOT has none, so sndvol32 finds no mixer and mplay32 plays nothing. A helper process talking to the host's PipeWire/PulseAudio, as not-x11/not-wl do for the display; DirectSound over winmm or the same helper.

Done when: sndvol32 shows a mixer; a WAV plays through the host (checked by the helper's own record of the samples in the test backend).

## Log

- 2026-12-10: opened.
- 2026-12-11: done.
  - **notaud.drv** (not/drv/notaud.c, a PE winmm driver; Drivers32 "wave"): one wave-out device and one mixer
    (Master Volume, Master Mute; line ID 0xFFFF0000, which sndvol32 assumes). Buffers go in frames of at most
    PIPE_BUF bytes into a FIFO (Z:\var\lib\not\audio; HKLM\Software\NOT\Audio "Fifo" overrides). The FIFO
    holding the writer back paces playback. The volume is kept in HKCU\Software\NOT\Audio "Volume".
  - **not-audio** (not/not-audio.c, static): reads the FIFO and plays each stream through the host's
    pw-cat or pacat, applying the master volume. The `file:DIR` backend keeps the samples and logs each
    stream's bytes and FNV-1a hash. not-start runs it (NOT_AUDIO=none: off); not-bundle ships both.
  - user.reg: a default LineStates entry, so sndvol32 shows the master line.
  - **DirectSound:** ReactOS's dsound is Wine's over winmm and works through the driver. ReactOS's winmm
    cut timeSetEvent's user pointer to 32 bits, so dsound's mixer timer faulted on x64; fixed by
    not/reactos/0009 (ros-build.sh now builds winmm).
  - **Checks:** user/ntaudio.c in rulswtest. Mixer volume set and read back; 3 waveOut buffers done at
    position 13230; PlaySound of a WAV. The helper's byte counts and hashes match what the program gave.
    With 0009's winmm (`ntaudio.exe ds`), a DirectSound buffer plays and its cursor moves. In APP mode,
    sndvol32 shows the Master Volume column (balance, volume, mute).
  - **Not checked:** sound out of real speakers. The VM has no host sound server, so the pw-cat/pacat
    path is untested end to end; pw-cat's arguments follow its manual.
  - Seen while testing, at host load ~22: one-off failures of ntm3's "suspended thread stays still"
    (a 50 ms timing check) and of ntxproc's cross-process sends. Both passed on rerun.
