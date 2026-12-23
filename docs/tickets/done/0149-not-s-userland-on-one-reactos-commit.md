---
id: 0149
type: chore
area: build
prio: 45
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: One ReactOS commit for all of NOT's userland instead of two (56ca095 core, 0db2415 shell): no current x64 system32 to match exists upstream; options for the owner
---

# 0149 NOT's userland on one ReactOS commit

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Found 2026-12-13: iso.reactos.org's x64 live CDs (the only x64 kind is msvc-win-dbg) all hold one ISO, built 2026-04-29 at 56ca095: the file named g0db2415 (dev-1354) is byte-identical to ours (SHA-256 b9774ab7...), and the newest, dev-1444-g5f2bf27, has the same date and size and its ntoskrnl says 56ca095; none has 0db2415's own kbdit142.dll. The x64 builder has not changed its output since April; x86 builds are current. So the tests' system32 cannot move to 0db2415 or later by download. Options: (A) build the whole system32 ourselves with clang-cl from one commit (ninja's livecd/bootcd targets; we build ~20 DLLs that way today): one commit, nothing prebuilt, but a long build at -j2 and every test then on all-new binaries; the clean end state. (B) everything at 56ca095: port 0db2415's Vista shell code (0012, 0019's shell items) back: ReactOS rewriting, which the owner ruled out. (C) keep the two trees until ReactOS's x64 builder is current again; not/upstream.conf already pins both. Recommended: C now, A as its own project when wanted. Owner's call (morning list).
- 2026-12-13: open -> blocked.
- 2026-12-22: blocked -> working. the owner's go (12-22, via poke): option A as its own project
- 2026-12-22: 12-22: tools/ros-system32.sh builds ReactOS's live CD at one commit (master 2f40c31, 131 commits past 0db2415) with clang-cl and all of not/reactos, and assembles its reactos/ tree (system32, Fonts, winsxs) from the live CD's own file list; on seven (its job queue, 8 threads: 17 min from clean) or plexus. At 2f40c31, 0008 and 0011 needed versions (not/reactos/2f40c31/: ReactOS's Wine-11.18 locale sync, 37986cf, moved the Vista locale calls into locale.c, some compiled only for 0x600+). tree.patch: rpcrt4's thunks from thunks.c's GNU asm under clang-cl (WINE_ASM_GNU), tapiui's Romanian byte escapes, _mm_movemask_epi8 back (wrongly taken out with the MMX ones); the ml64 shim: MASM hex literals, GNU as for macro-made PUBLICs. Left out, unused by NOT: ntoskrnl's, the HAL's and boot video's MASM, NTVDM. Next: the suite and the app checks on it (ROS_PATCHED= empty).
- 2026-12-22: First suite on the 2f40c31 tree: every program failed 0xC0000145 (five NT calls beyond NOT's table, 296-300). NOT now serves them (not/nt_nls.c: NtInitializeNlsFiles, NtGetNlsSectionPtr mapping locale.nls, sortdefault.nls, l_intl/c_NNN and norm*.nls; NtGetNextProcess/Thread none; NtGetCurrentProcessorNumberEx 0); the suite and not-bundle ship the new NLS files. Then: the time zone (Wine 11.18's kernel32 reads TimeZoneInformation and the zone's Time Zones key: NOT writes both from the host's zone, nt_tz.c), the user locale (rtl answered LOCALE_USER_DEFAULT with the UI language and GetUserDefaultUILanguage with the user locale: patch not/reactos/2f40c31/0040), fc.exe (the new shlwapi imports shcore and kernelbase_ros), MsgWaitForMultipleObjects (user32 asks win32k's ONEPARAM GETINPUTEVENT for a wake event: NOT makes one per thread, set from the queue's bits; MSQCLEARWAKEMASK), arp's messages (llvm-rc took MESSAGETABLE as a type by that name, not 11: FormatMessage found no message in any clang-cl-built module, the pinned set's kernel32 too; tools/ros-clangcl/rc defines it, build.sh remakes .res when the shim changes), and the suite's ntaudio records (read before not-audio wrote them: it waits up to 5 s). The old-DLL suite passes with NOT's new calls (seven 20261222-202049-0a0b).
- 2026-12-22: When it lands (the default switched): tell the website session ("Pxx blog-style front page") that docs/windows/how-it-works.md's libraries text changes (one ReactOS commit, no longer 56ca095 + 0db2415).
- 2026-12-23: the app checks on the one-commit tree (seven 20261222-223351-95bc): 7-Zip and its installer passed, the rest failed. Two causes: (1) NOT's window-class table (256) full: comctl32 6 registers some 60 classes in every GUI process, four long-lived ones filled it; now 2048. (2) services.exe died at its first RPC exception (RegisterEventSourceW): NT's unwinder walked off the stack in NdrClientCall2, a Wine asm function with no .pdata under clang-cl (wine/asm.h's __ASM_SEH needs __SEH__, gcc's); tree.patch turns it on with WINE_ASM_GNU. Also NtFlushVirtualMemory, ThreadTimes, csr UserpGetThreadConsoleDesktop. tools/ros-default.sh makes the tree the default where it is built (committed locally during the release freeze; pushed only once the rebuilt tree passes the apps).
- 2026-12-23: the one-commit tree with 0041-0043 (user32 exports, crypt32's IP names and partial chains) and 0036's fiber stack fix (BaseFiberStartup aligns rsp: CreateFiberEx's Rsp is the 16-aligned stack base, so w64devkit's sh faulted on a movaps): all 17 app checks, sdlrender and the suite PASS (seven 20261223-081901-6831, tree in seven's cache as in/ros-2f40c31-sys-g). Also: winprint.dll sits at spool/prtprocs/x64 in this tree (rulswtest looks there). Next: 0044's tree (RtlUnwindEx, 0169) through the same set, then the default.
- 2026-12-23: the one-commit tree with 0044 too (amd64 RtlUnwindEx's collided unwind, 0169): all 17 app checks, sdlrender and the suite PASS (seven 20261223-104222-25f5). It is the default now: tools/ros-default.sh's /scratch/rainyday/ros-2f40c31-sys on plexus holds it (sys-h), seven-run.sh's default in/ros-2f40c31-sys-h. Option A done. Lands with the release freeze's end; then the website session (docs/windows/how-it-works.md's libraries text) and Nodisx are told.
- 2026-12-23: working -> done. the one-commit tree is the default: every app check, sdl and the suite pass on it
