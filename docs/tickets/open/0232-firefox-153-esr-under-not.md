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
- 2026-12-30: 12-30: rerun on sys-ak (job c466): unchanged, a breakpoint (MOZ_CRASH) at xul+0xfef39 after JS_InitWithFailureDiagnostic (xul+0xbaac0) returned a message. That function's failure strings: ICU4CLibrary::Initialize() failed at xul+0xbcb20, taken when the UErrorCode stored at xul+0x9859ea8 (written at +0xbc761 from the stack slot 0x190(%rsp)) is > 0; js::InitDateTimeState() failed at +0xbcd26; js::jit::InitializeJit() failed at +0xbd075; two initSingleton() failed strings. Which one fires is not known yet. Next: a NOT_TRACE=stack run, or a breakpoint-free check of the stack slot: a small program that loads xul.dll is too heavy. A probe of ICU4C's own init is possible with Mozilla's ICU data built into xul: icu's u_init is not exported, so tracing will be quicker.
- 2026-12-30: 12-30: the MOZ_CRASH reason (NOT's new breakpoint rax print) was 'js::jit::InitializeJit() failed': notext refused RtlAddGrowableFunctionTable; now over ReactOS's RtlInstallFunctionTableCallback (ntunwind checks it). Next: MOZ_RELEASE_ASSERT kSharedStringMapMagic, a pagefile section's views did not share (each its own anonymous memory); now a memfd, MAP_SHARED (ntsection). Next: wined3d on ReactOS's opengl32 (gl=1, and apps-check staged Mesa after the entry's own steps: fixed). Next: a NULL DirectWrite factory (dwrite loaded at run time, not staged: dlls+=). Running.
- 2026-12-30: 12-30 later: with 0091 (sys-al), NtFilterToken, job queries, thread impersonation tokens and notext's kernel32 stub overrides, Firefox's sandbox launcher gets to writing into its suspended child (ERROR_PARTIAL_COPY: 0237). With MOZ_DISABLE_*_SANDBOX=1 its children start; its main process then crashes in ReactOS advapi32's CryptHashData (+0x68, a hash handle 0x100000000) called from ReactOS's crypt32 (job bfa3). Next: crypt32's caller (signature checks), after the release.
- 2027-01-02: 2c037dae: a commit into a waiting child's reserved region takes the commit's protection (sandbox thunks reserved NOACCESS, committed RWX; WriteProcessMemory refused): SpawnTarget's ResultCode 40 gone. Next: the parent's sandbox FATAL (int3, firefox.exe+0x481e3, a LogMessage of severity 3).
- 2027-01-02: Parent's int3 (exmem): NOTREACHED in sandbox service_resolver.cc:37: the broker resolves each hooked call in ntdll by name, NtOpenKeyEx was not exported. ReactOS 0094 exports it (302); tree sys-an built, ntsandbox NtOpenKeyEx found, status 0. Firefox on sys-an next; default tree switch after the 01-03 full suite.
- 2027-01-02: With 0094 the parent's FATAL is gone; now every content process faults in ntdll strncmp from firefox.exe's NtMapViewOfSection hook (DLL blocklist): its first call takes the view for kernel32's image and compares the export name. ReactOS's child builds its own activation context (Windows: the creator) and maps the private assembly's DLL (actctx get_manifest_in_pe_file) as a data view first: the export RVA is past it. ReactOS 0095 maps it as an image view (data view fallback); test user/ntactctx.c. Also seen: crashhelper.exe fastfail 7 (abort), to look at.
- 2027-01-02: 0095 verified (sys-ao: ntactctx MEM_IMAGE right; content processes past the blocklist hook). Next fault: 0x80000100 (ole32 stub PropertyLengthAsVariant) from firefox.exe's RtlRunOnceExecuteOnce: firefox.exe imports 9 Vista/7 calls from ntdll that ReactOS has only in ntdll_vista; NOT's impfix leaves the ntdll entry as ordinal 1 and Firefox's launcher handles the program's ntdll imports itself in its children. ReactOS 0096: ntdll exports them (ntdll_vista forwards), plus RtlQueryPerformanceCounter/Frequency; ntsandbox checks the 9. Job 45d9 (sys-ap).
