---
id: 0097
type: bug
area: proc
prio: 60
parent:
blocked-by:
owner:
created: 2026-12-10
summary: msiexec's message box never shows: user32 asserts 8000 times (message.c:454, L'S' == class) on a WM_NCCREATE/WM_CREATE whose packed CREATESTRUCT class NOT encodes differently on some path
---

# 0097 M5: user32's create-message assert under msiexec (a WM_NCCREATE's packed class)

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

ReactOS's user32 unpacks a kernel-sent WM_NCCREATE/WM_CREATE's CREATESTRUCT expecting its class as 'A'+atom or 'S'+string (message.c:454). Under msiexec /? it gets neither, about 8000 times over, and its message box never shows. Some path in NOT (a dialog's, or a message sent on) packs the class differently.

Done when: msiexec /? shows its usage box in rulswtest's APP mode with no assert; the path fixed, a test covering it.

## Log

- 2026-12-10: opened.
