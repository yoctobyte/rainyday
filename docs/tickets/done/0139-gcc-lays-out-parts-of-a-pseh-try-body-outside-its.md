---
id: 0139
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: ReactOS's gcc amd64 PSEH takes a try's scope from two labels; gcc puts some of the body's blocks (calls under an if, cold paths) outside them, so an exception there is not caught (ntdll's DLL_THREAD_ATTACH call, among others)
---

# 0139 gcc lays out parts of a PSEH try body outside its scope (amd64)

Found in 0138. In ReactOS's PSEH2 for gcc on amd64 (sdk/lib/pseh/include/pseh/pseh2_64.h), a try's scope
in __C_specific_handler's table is [__seh2$$begin_try__N, __seh2$$end_try__N). The two are labels at the
body's start and end in the C code. gcc does not keep a body's blocks between them. Calls under an `if`, the
cold paths and threaded jumps go elsewhere in the function, often after its end. An exception raised there
is not seen by the try's filter, and it goes on up, usually to an unhandled-exception end. ReactOS's amd64
builds are MSVC's, so this gcc path is less tried.

Measured with tools/pseh-check.py OBJ:SRC (an object built with -g; each instruction of the body's lines
must be in the scope). It is the same with and without 0035. ntdll's ldr/ldrinit.c has 4 of 9 tries with
code outside. One is 598, LdrpInitializeThread's DLL_THREAD_ATTACH call of each DLL's entry point: 11 of its
16 instructions, the call among them. ldr/ldrapi.c has 3 of 7. Neither -fno-reorder-blocks,
-fno-thread-jumps nor -freorder-blocks-algorithm=simple fixes it. Also: scopes of one byte or less in the
built DLLs (tools/pseh-check.py DLL). ntdll has 4 (175 628 2741 4188), kernel32 about 15, user32 1, both
before and after 0035.

Ways out, to weigh:
- A try body that gcc cannot spread: an asm goto at the start and end of each basic block is not possible
  from a macro. A body in a nested function (as i386's PSEH once did) is one call, inside the scope, but
  `return` and `goto` out of a body then need _SEH2_YIELD/_SEH2_LEAVE. ReactOS's code mostly uses them.
- A state variable (MSVC x86's trylevel): the scope covers more, and the filter stub checks a frame slot set
  on entry to and exit from the body. break, continue, return and goto out of a body are the risk.
- Another compiler for the ReactOS DLLs, with real SEH (clang-cl or MSVC targets): an owner question, and a
  big one.

Done when: tools/pseh-check.py OBJ:SRC finds no body code outside its scope in ntdll's ldr/*.c, or the
DLLs come from a compiler with real SEH. A test: an exception in a DLL's DLL_THREAD_ATTACH is caught
(the thread goes on, as on Windows).

## Log

- 2026-12-13: opened.
- 2026-12-13: Where it bites: rulswtest keeps the ISO's MSVC kernel32, so kernel32's gcc scopes don't run (a probe test of IsBad*Ptr and lstrlen on a bad pointer passed on the MSVC one; dropped). Empty or inverted scopes in the gcc DLLs that do run: ntdll LdrpSnapIAT 175 (forwarder snap), LdrpRunShimEngineInitRoutine, AVrfpLoadAndInitializeProvider, RtlMultipleFreeHeap; user32 IconTitleWndProc; msvcrt __CxxFrameHandler and __RTCastToVoid; ws2_32 getsockopt; kernelbase_ros lstrlenA. The pattern in LdrpSnapIAT 175 (a loop): gcc made begin_try's block a small entry stub, placed after the try, which jumps back into the body. The LdrpSnapThunk call lies just before end_try, but not after begin_try. A label is a join point that bb-reorder can put anywhere, so no flag fixes it (tried: -fno-reorder-blocks, -fno-thread-jumps, -freorder-blocks-algorithm=simple). It needs one of the redesigns above, or another compiler (morning list, 12-13).
- 2026-12-13: the facts for the owner's choice (poke: time-boxed, about 2 h; used about 1h40).
  **clang-cl.** ntdll and user32 from 56ca095 (with our patches) build with the host's clang 21 (Ubuntu
  llvm-21, nothing built), lld-link and llvm-lib/-rc/-mt: tools/ros-clangcl/ (build.sh,
  toolchain-clangcl.cmake, shims cl/ml64/rc, tree.patch). What it took:
  - ReactOS's MSVC toolchain file with USE_CLANG_CL. The tools are given by path, because `link` is coreutils'
    on Linux, and the compiler test is skipped (there is no MSVC CRT).
  - tree.patch: sdk/lib/CMakeLists.txt RunTmChk -> runtmchk (case); host-tools.cmake forces `cl` only on a
    Windows host; msvc.cmake's /d2:-FH4- link flag (MSVC's only) not with clang; xmmintrin.h and emmintrin.h:
    the inline __m64 (MMX) functions are not offered on clang >= 20, which removed those builtins.
  - asm: llvm-ml64 does not take ReactOS's MASM (OPTION DOTNAME, its macros), and clang's own assembler does
    not take asmpp's output (.func, `.if x ne 0`). So the shims use the gcc build's way: asm.inc's GNU form
    (the cl shim, for /EP /D_USE_ML), real .asm through ReactOS's asmpp (with its .inc.h includes and MASM
    ALIAS as a COFF weak external), and binutils' as. All C goes through clang-cl. The GNU-form ksamd64.inc
    comes from the gcc build dir.
  - llvm-rc needs /C 65001 (ReactOS's .rc files are UTF-8).
  - kernel32 (an import library ntdll and user32 need): our patch 0008 made BaseProcessInitPostImport
    unconditional, so at 0x502 it is exported twice. gcc tolerates that; MSVC's import stubs do not (fixed
    in the tree for the test; 0008 would need it).
  Build time: ntdll and user32 from an empty build dir, configure and host tools included, 166 s; 78 s with
  the host tools already built (-j2, nice, host load about 12). For scale, gcc rebuilt ntdll, kernel32 and
  user32 after a header change in 194 s.
  Scopes (tools/seh-scopes.py: the real __C_specific_handler tables, from .pdata/.xdata): clang-cl ntdll
  has 45 functions and 60 scopes, none empty. It splits a try whose blocks are not together into several
  scope records, as MSVC does. gcc's has 43 and 50, 4 empty. user32: clang-cl 42 and 62, none empty; gcc 36
  and 49, 1 empty; the ISO's MSVC one 35 and 48, none empty.
  At run time, with the clang-cl ntdll and user32 in place of gcc's: rulswtest PASS, ntinitfault PASS,
  ntmissing PASS. New test tools/ntthreadfault-check.sh (a DLL_THREAD_ATTACH fault): gcc's ntdll does not
  find the handler (unhandled 0xc0000005 at the DLL). clang-cl's ntdll finds it, as the ISO's MSVC one does,
  but then both end in an int3 after RtlUnwindEx returns. That is the same for MSVC, so it is NOT's or the
  thread start's (0140), not the compiler's.
  Not done: the other DLLs of the set (crypt32, msvcrt and the rest) with clang-cl, the apps, and ros-build
  with clang-cl. Expect more of the same kind: case, asm, MSVC-only flags.
  **The nested-function redesign, roughly.** What it means: each try body becomes a gcc nested function
  that the try calls. The scope then covers one call, inside a single basic block, which gcc cannot spread.
  The filter and finally stay as they are now (0035). The size:
  - The macros are about 150 lines.
  - The sources: in the DLLs we build, 248 _SEH2_TRY and 212 Wine __TRY. Bodies that leave other than by
    falling off the end must be rewritten: 70 bare `return`s, 73 `break`/`continue` and 9 `goto`s, in 26
    files. Locals written in a body are reached through the static chain (r10, no trampoline while the
    nested function's address is not taken). Each body also needs noinline.
  - Risks: silent miscompiles where a rewrite is missed (break/continue in a body inside a loop), and ReactOS
    upstream never took this route on amd64.
  My estimate: 2 to 4 days with a checker like tools/pseh-check.py's body check over every object. The
  clang-cl route instead touches the build: 2 to 3 days to bring ros-build's whole set and the apps to PASS.
  It also gives the compilers ReactOS itself uses on amd64 (MSVC).
- 2026-12-13: Owner's decision: ReactOS's DLLs move to clang-cl (tools/ros-clangcl), with our wrapper where it can do the job and a small compatibility patch file where it can't. No rewriting of ReactOS sources (the nested-function and state-variable routes are out), and no Windows-ABI or SEH mode in PXX. clang is already on PXX's corpus plan (frank-user); a PXX-built clang can replace the host's later. Next: ros-build with clang-cl for the whole set, then the suite, the checks and the apps. Patch 0035 goes once ntdll is clang-cl's.
- 2026-12-13: Closed by 0142: ReactOS's DLLs are built with clang-cl now, whose scopes are the compiler's own; patch 0035 is gone with gcc's PSEH.
- 2026-12-13: open -> done.
