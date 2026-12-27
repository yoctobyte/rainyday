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
