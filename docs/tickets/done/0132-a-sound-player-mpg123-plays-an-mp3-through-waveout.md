---
id: 0132
type: feature
area: proc
prio: 50
parent: 0131
blocked-by:
owner:
created: 2026-12-12
summary: mpg123 1.33.7 (signed) plays user/apps/tone.mp3 through waveOut and WASAPI; avrt built (0024); tonecheck counts each channel's cycles
---

# 0132 A sound player: mpg123 plays an MP3 through waveOut and WASAPI

poke's app round, item 3a: a real sound player. mpg123 for Windows (LGPL-2.1, mpg123.de's x64 build, its
.sig good from the maintainer's key D021FF8E...60D5CAFE, which mpg123.de lists) loads its output modules as
plugins: output_win32 (waveOut, NOT's winmm driver) and output_win32_wasapi (NOT's mmdevapi).

The fixture, user/apps/tone.mp3, is 2 s of 440 Hz left and 660 Hz right (ffmpeg, libmp3lame, 128k).
not-audio's file backend keeps each stream; user/apps/tonecheck.sh counts each channel's cycles, with 1%
hysteresis so the quiet ends' noise is not counted. Expected: 880 and 1320, which proves the whole song came
through in the right channels, not only that bytes went by.

Done when: apps-check's mpg123 passes both paths.

## Log

- 2026-12-12: opened.
- 2026-12-12: found: avrt.dll is not on the x64 live CD (ReactOS builds it for 0x600 exports only); output_win32_wasapi imports it. not/reactos/0024 builds it always (applies at 56ca095 and 0db2415), ros-build ships it from the core tree
- 2026-12-12: found: a console program's output in APPPRE never reached the log (NOT's console takes the terminal): it goes to a /tmp/bg-*.out file now. rulswtest: APPPOST, commands after the program
- 2026-12-12: open -> done. apps-check mpg123 PASS: waveOut 2.04 s and WASAPI 2.03 s, 879 and 1319 cycles each
