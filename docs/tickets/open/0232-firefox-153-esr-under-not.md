---
id: 0232
type: bug
area: proc
prio: 3
parent: 0083
blocked-by:
owner:
created: 2026-12-28
summary: Firefox 153 ESR: imports resolve; its main process ends on a delay load
---

# 0232 Firefox 153 ESR under NOT

What and why.

Done when: 

## Log

- 2026-12-28: opened.
- 2026-12-28: 12-28: apps-check firefox (153.9 ESR headless, a page to a PNG). Fixed on the way: impfix's API sets (mozglue's Windows 7 sets), not-winrt's cryptbase.dll and ktmw32.dll, notext's 21 calls plus CM_Register_Notification, NtSetSecurityObject, ConsolepAttach. Now (job 20261228-073112-064e) the main process ends with 0xc06d007e (a delay load's module not found) at kernel32+0x7309, stack xul+0x96b8510, +0x2cecdd2: all 36 DLLs xul.dll delay-loads exist, so a dependency of one. NOT_TRACE=exception now names a delay load's DLL; ReactOS 0082 maps the WinRT sets (two of them delay-loaded by xul) to combase. Next: a run with both (the next tree build).
- 2026-12-28: 12-28 later: the delay load was api-ms-win-core-winrt-string-l1-1-0 (NOT_TRACE=exception now names it): not-winrt builds the WinRT sets as forwarders to combase; NtUserCreateWindowStation/CreateDesktop and SPI_GETCARETTIMEOUT added. Now the main process stops on MOZ_CRASH at xul+0xfef39 (line 122): JS_Init's failure string (the function at xul+0xbaac0) non-NULL. Its candidates: WellKnownParserAtoms::initSingleton, SharedImmutableStringsCache::initSingleton, ICU4CLibrary::Initialize, InitDateTimeState; the ICU one is tested as a UErrorCode > 0 (cmpl $0, jle) and is likely. The main thread's traced NT calls (memory, registry, system and process information) all succeed before it (job 20261228-094614-78b9). Next: which ICU call fails: u_init with the data built into xul, its default locale (GetUserDefaultLocaleName), its time zone (GetDynamicTimeZoneInformation, the registry's Time Zones).
