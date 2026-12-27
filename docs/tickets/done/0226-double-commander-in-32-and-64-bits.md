---
id: 0226
type: bug
area: proc
prio: 45
parent: 0200
blocked-by:
owner:
created: 2026-12-27
summary: Double Commander (FPC/LCL): main window in both bitnesses after ReactOS 0076; the 32-bit one dies later on a heap free list holding 0xc068
---

# 0226 Double Commander in 32 and 64 bits

What and why.

Done when: 

## Log

- 2026-12-27: opened.
- 2026-12-27: Started: crashed at once calling a nil SHGetKnownFolderPath (ReactOS exports it only from 0x600): patch 0076 exports it and SHGetKnownFolderIDList. Now both show the main window (job 915a). 64-bit passes. 32-bit: status 139; first fault ntdll+0x1c2a4, the free-list unlink of block 0x7acbcea8 whose Flink is 0xc068 (an atom/registered message number), same block in every run. Also in 32-bit the drive buttons show '\\' instead of 'c'. Tracing with NOT_WATCH (31485aec).
- 2026-12-27: Cause found: NOT's NtUserBuildPropList took its size (bytes) for a count and answered the no-buffer query with a count, not bytes: user32's EnumProps allocated 'count' bytes and NOT wrote 16 a property into them, in 64-bit too (LCL enumerates window properties; 0xc068 = its atom WinControlDC). Now as ReactOS's win32k (sizes in bytes, system properties left out); the 32-bit overlay maps 8-byte items to 16. ntwin and ntwin32 check EnumProps (and HeapValidate). Job 5232: doublecmd and doublecmd32 PASS twice, no exceptions; rulswtest PASS default (cfc7) and WOW32 wow32-ag (141c). Left: 32-bit drive buttons show only '\\\\' (64-bit: c and two more).
- 2026-12-27: Drive buttons: Wine's wow64 has no ProcessDeviceMap case, so ReactOS's 32-bit GetLogicalDrives had none; notext answers it (nthello32: drives ok). Job bf5b: doublecmd32 PASS with C: on its drive buttons; rulswtest WOW32 PASS (0de5). Seen in both bitnesses, not chased: the main toolbar's buttons are drawn without icons.
- 2026-12-27: open -> done. both bitnesses start, show their main window and drives, and pass apps-check without exceptions
