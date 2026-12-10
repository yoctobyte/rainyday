---
id: 0100
type: feature
area: proc
prio: 60
parent:
blocked-by:
owner:
created: 2026-12-10
summary: Today's MSVC-built programs need the Universal CRT forwarders (api-ms-win-crt-*, none in ReactOS's system32) and vcruntime140/msvcp140: Wine's, built into NOT's system32; checked with a real VS 2015+ program
---

# 0100 M5: modern runtimes: UCRT forwarders and the VC++ 2015+ runtime

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

Most of today's Windows programs are built with Visual Studio 2015 or later: they import api-ms-win-crt-*.dll (none in ReactOS's system32) and vcruntime140/msvcp140. Wine has the forwarders and its own msvcp140/vcruntime140 over ucrtbase.

Done when: a VS 2015+ console and GUI program (fetched, not shipped) runs under NOT.

## Log

- 2026-12-10: opened.
