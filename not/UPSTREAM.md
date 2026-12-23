# NOT's userland: what it is made of, and what we change

Ticket 0146, from the owner's decision of 2026-12-13: we know what we build and test against, and every change
on top of upstream code has a place and a reason. The versions and hashes are in `not/upstream.conf`;
`tools/upstream-check.sh` checks the disk against it.

## The layers

| # | Layer | What it is | Ours? |
|---|-------|------------|-------|
| 0 | Kernel (RULSW) | Sees a PE at exec, marks the process NT, forwards its NT system calls to NOT. Nothing else NT. | yes, rainyday's |
| 1 | NOT | NT's executive and win32k in user space: PE loading, processes, memory, objects, registry, windows, GDI, input. | yes |
| 2 | ReactOS | The Windows userland (ntdll, kernel32, user32, gdi32, comctl32, shell32, ...), from one commit, `ROS_ONE_COMMIT` (2f40c31), built by `tools/ros-system32.sh`. | no |
| 3 | Our ReactOS patches | `not/reactos/NNNN-*.patch`, and `not/reactos/2f40c31/` for that commit's own versions and its own patches. | yes |
| 4 | Build compatibility | `tools/ros-clangcl/` (wrapper) and its `tree.patch`: ReactOS built with clang-cl on Linux. | yes |
| 5 | notext.dll | `not/drv/notext.c`: exports ReactOS's DLLs lack, which NOT's loader adds (impfix). | yes |
| 6 | Whole DLLs from elsewhere | wine-mono (.NET), Mesa (opengl32); Wine's at `WINE_TAG` (tools/wine-build.sh): Direct3D 10/11, DXGI, Direct2D, dwrite's PE half (0145), the VS 2015+ runtime (0100). Taken as they are. | no |

## Where a change goes (in this order)

1. **NOT**, if it is what Windows' kernel or win32k does. Keep the kernel to forwarding.
2. **notext.dll**, if a ReactOS DLL lacks a small export, and no ReactOS code needs changing.
3. **A ReactOS patch**, for a bug in ReactOS or a feature only NOT can give (the host's dialogs). Small, one
   purpose each; when NOT is not there, the change falls back to ReactOS's own behaviour.
4. **The compatibility patch**, only for what the clang-cl build needs and the wrapper cannot do.
5. **A whole DLL from Wine or another project**, unchanged and pinned, when ReactOS lacks the DLL itself.
6. **Not at all**, if it is something Wine itself does not have in PE form (DirectWrite's FreeType part,
   Direct3D 12, GStreamer's decoding). It waits until upstream has it.

Never: rewriting ReactOS's sources around our compiler or our design (owner, 0139).

## The ReactOS patches (layer 3)

Since 0149 NOT's ReactOS is one commit, 2f40c31 (`ROS_ONE_COMMIT`). `tools/ros-system32.sh` applies every
`not/reactos/NNNN-*.patch` and every `not/reactos/2f40c31/NNNN-*.patch`, in number order; where both have one of the
same name, the commit's own version is taken. The earlier two trees (56ca095 for the core DLLs, 0db2415 for the
shell) and their patches in `not/reactos/56ca095/` are kept only for the old way of building
(`tools/ros-build.sh`); 0023 and 0030 belong to it alone.

**What only NOT gives: the host's desktop, NOT's clock** (ReactOS's own way when NOT is absent):
0002 comdlg32 file chooser, 0017 shell32 folder chooser, 0018 comdlg32 IFileDialog, 0020 comdlg32 colour
chooser, 0021 user32 message box, 0001 kernel32 time from the TSC (NOT's KUSER_SHARED_DATA clock).

**Newer Windows exports ReactOS lacks** (Vista and 7 calls programs import):
0008 kernel32 (2f40c31's own version), 0011 kernel32 date/time formats (likewise), 0012 and 0019 shell32 shell
items, 0013 uxtheme, 0025 ws2_32 address conversions, 0026 iphlpapi interfaces and addresses, 0027 msvcrt
difftime, 0014 dwmapi and 0024 avrt built always, 0036 kernel32 fibers on amd64, 0042 user32 display config and
DPI-aware calls, 0045 kernel32 GetQueuedCompletionStatusEx (Go's runtime), 0046 kernel32 RaiseFailFastException
(Java's HotSpot).

**Bugs in ReactOS** (candidates to send upstream, the owner's call):
0003 ws2_32 canonical names, 0004 iphlpapi IcmpSendEcho2 on x64, 0005 ftp receive buffers, 0006 taskmgr and
0007 msconfig tab pages, 0009 winmm 64-bit timer data, 0010 comctl32 icon metric ordinals, 0015 user32 PNG
icons, 0016 comctl32 GetWindowSubclass, 0022 ntdll static TLS for later DLLs, 0028 iphlpapi DNS server name,
0029 schannel certificate check and cipher info, 0031 localspl double free and output file, 0032 gdi32 printer
DCs and inverted tests, 0033 winspool driverless printers, 0034 ntdll a failed load's status, 0035 advapi32's
OWNER RIGHTS SID, 0037 and 0038 the heap's decommit and big blocks, 0039 comctl32 toolbar buttons, 0040 the
user default locale, 0041 ucrt strnlen, 0043 crypt32 SSL policy (IP address names, partial chains), 0044 amd64
RtlUnwindEx's collided unwind (MinGW's C++ cleanups).

## The compatibility patch (layer 4)

`tools/ros-clangcl/tree.patch`, applied file by file (a part upstream has made already is skipped):
a directory's case (runtmchk), host tools on Linux, MMX intrinsics gone in clang 20, an MSVC-only link flag,
a byte escape in comdlg32's Romanian strings. The rest of the clang-cl build is in the wrapper's shims.

## notext.dll (layer 5)

`not/drv/notext.def`: CancelIoEx, CancelSynchronousIo, FlushProcessWriteBuffers, GetCurrentProcessorNumberEx,
TryAcquireSRWLockExclusive, the K32* process-module calls, inet_pton, and a HeapCreate override. For Wine's
Direct3D DLLs (0145): SetThreadDescription, ResolveDelayLoadedAPI (delay-loaded imports), and gdi32's
D3DKMTOpenAdapterFromGdiDisplayName, D3DKMTOpenAdapterFromLuid, D3DKMTCreateDevice, D3DKMTCloseAdapter,
D3DKMTDestroyDevice, D3DKMTSetVidPnSourceOwner (one adapter, fixed handles), D3DKMTQueryVideoMemoryInfo,
D3DKMTCreateDCFromMemory, D3DKMTDestroyDCFromMemory, D3DKMTEscape ("not supported": wined3d's own fallbacks).
For dwrite's PE half: RtlFindExportedRoutineByName (an export-table lookup), and gdi32's GetFontRealizationInfo,
GetFontFileInfo, GetFontFileData (failing: no DirectWrite fonts from GDI ones).
For round 3's programs (12-16: mpv, WinMerge, KeePassXC): CreateFile2 (CreateFileW), RegDeleteKeyValueW,
NotifyIpInterfaceChange and CancelMibChangeNotify2 (accepted, never sent), SHGetKnownFolderPath (the known folders
with a CSIDL, through SHGetFolderPathW), SetCurrentProcessExplicitAppUserModelID, SHGetPropertyStoreFromParsingName
(E_NOTIMPL), AdjustWindowRectExForDpi and GetSystemMetricsForDpi (one DPI: the plain calls), RegisterTouchWindow,
UnregisterTouchWindow, GetTouchInputInfo, CloseTouchInputHandle (no touch), GetDisplayConfigBufferSizes,
QueryDisplayConfig, DisplayConfigGetDeviceInfo ("not supported"), SetWindowDisplayAffinity,
RegisterPowerSettingNotification and UnregisterPowerSettingNotification (accepted, never sent),
BCryptDeriveKeyPBKDF2 ("not supported"). For 0195 (Node.js 16): ConvertInterfaceIndexToLuid (no LUID known, as
ConvertInterfaceLuidToNameW), EventRegister, EventUnregister, EventWriteTransfer (no event tracing: registered,
never enabled), ResolveLocaleName (the name, its language's default or the user's, by ReactOS's own locale
calls). For round 4 and since (w64devkit, Python, Teeworlds): msvcrt's _time32, AddDllDirectory and
RemoveDllDirectory (a list of the program's own, searched after its directory), CopyFile2 (CopyFileExW, no
progress routine), PssCaptureSnapshot, PssQuerySnapshot, PssFreeSnapshot (a snapshot of the process's basic
information only), SetWaitableTimerEx (SetWaitableTimer, its tolerable delay a hint), GetIfTable2Ex ("not
supported", as ConvertInterfaceLuidToNameW: no MIB_IF_ROW2 tables in ReactOS), and overrides of ReactOS's kernel32
(an `ovr_kernel32_` export, every import of it sent here): CreateWaitableTimerExW (a stub that raised there),
InitializeProcThreadAttributeList, UpdateProcThreadAttribute and DeleteProcThreadAttributeList (the handle list
honoured by inheriting all inheritable handles, the rest as if not asked). For Wine 11's wow64.dll and wow64cpu.dll
(0200, 32-bit programs), the ntdll exports ReactOS's lacks: NtGetNextProcess, NtGetNextThread,
NtInitializeNlsFiles and NtGetNlsSectionPtr (system call stubs at NOT's own numbers, 297-300); NT6 calls answering
STATUS_NOT_IMPLEMENTED until a 32-bit program needs them (NtAlertMultipleThreadByThreadId,
NtAlertThreadByThreadId, NtAllocateReserveObject, NtAllocateVirtualMemoryEx, NtCancelIoFileEx,
NtCancelSynchronousIoFile, NtCommitTransaction, NtCompareObjects, NtContinueEx,
NtConvertBetweenAuxiliaryCounterAndPerformanceCounter, NtCreateKeyTransacted, NtCreateSectionEx, NtCreateThreadEx,
NtCreateTransaction, NtCreateUserProcess, NtFlushBuffersFileEx, NtFlushProcessWriteBuffers, NtMapViewOfSectionEx,
NtOpenKeyEx, NtOpenKeyTransacted, NtOpenKeyTransactedEx, NtQueryLicenseValue, NtQuerySystemInformationEx,
NtQueueApcThreadEx2, NtRemoveIoCompletionEx, NtRollbackTransaction, NtSetInformationVirtualMemory,
NtSetIoCompletionEx, NtTraceControl, NtUnmapViewOfSectionEx, NtWaitForAlertByThreadId, RtlWow64SetThreadContext,
RtlWow64GetThreadSelectorEntry); RtlIsProcessorFeaturePresent, RtlIsCurrentProcess, RtlExitUserProcess,
RtlCreateProcessParametersEx (ReactOS's RtlCreateProcessParameters, normalized if asked),
RtlWow64GetProcessMachines (by ProcessWow64Information), RtlWow64GetThreadContext (the calling thread's CS 0x23
and SS 0x2B only), the cross-process work lists' RtlWow64PopAllCrossProcessWorkFromWorkList,
RtlWow64PopCrossProcessWorkFromFreeList, RtlWow64PushCrossProcessWorkOntoFreeList,
RtlWow64PushCrossProcessWorkOntoWorkList and RtlOpenCrossProcessEmulatorWorkConnection (none: empty),
RtlGetExtendedContextLength, RtlInitializeExtendedContext, RtlCopyExtendedContext (no XSTATE context: "not
supported"), Wine's __wine_dbg_header and __wine_dbg_output (no output), and an override of wow64.dll's
Wow64SystemServiceEx (`ovr_wow64_`: ReactOS's i386 NT call numbers mapped onto Wine's table, not/drv/wow64map.h from
tools/mkwow64map.py). Called through user32, advapi32, shell32, ole32 looked up when first
used: notext.dll itself imports kernel32, ntdll and ws2_32 only.

`not/drv/notvk.c` (layer 5 too, a whole DLL of ours): vulkan-1.dll, Vulkan's loader as on a machine with no
Vulkan driver (vkCreateInstance VK_ERROR_INCOMPATIBLE_DRIVER), so that a program importing Vulkan (mpv) loads.

## Open

- One ReactOS commit instead of two: done (0149), 2f40c31, built from source.
- Wine 11.0 (0145): Direct3D 11 and Direct2D run, built from the signed tarball and in the image (not-bundle).
  Not yet: ReactOS's own d3d8/d3d9/ddraw onto Wine 11's wined3d; DirectWrite's fonts (Wine's Unix side: not ours).
