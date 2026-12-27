---
id: 0224
type: bug
area: proc
prio: 30
parent: 0200
blocked-by:
owner:
created: 2026-12-27
summary: VLC 3.0.21 starts on NOT and opens its window, but plays nothing yet
---

# 0224 VLC 3.0: the file never reaches the playlist (32-bit); the plugin scan stalls (64-bit)

What and why.

Done when: 

## Log

- 2026-12-27: opened.
- 2026-12-27: 12-27: Fixed on the way: 0072 (msvcrt's secure-CRT exports), 0073 (no WaitOnAddress by name on kernel32: libvlccore's DllMain), 0074 (SetThreadErrorMode: plugins load), NOT's new-thread FP state (Qt's thread died of 0xc0000090). Left: vlc32 opens its main window, then 'playlist is empty': tone.mp3 is never opened (the trace has no path of it), so the argument is lost between GetCommandLineW/CommandLineToArgvW and libvlc_new's GetFilenames; other 32-bit apps get theirs (7z32, npp32). vlc (64-bit), with the FP fix, stopped in the plugin scan after three plugins missing DLLs (srt, aribcam), seven at load 23: a hang or slowness, to see. Both asked by name only (apps-check's default list leaves them out).
