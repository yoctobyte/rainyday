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
