---
id: 0129
type: bug
area: proc
prio: 55
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: with ntdll built by our gcc (ros-build.sh, same commit, 0022 or not) in place of the ISO's MSVC one, where.exe stops after its first lookup; blocks 0128's ntdll as the default
---

# 0129 A gcc-built ReactOS ntdll breaks ReactOS's MSVC-built where.exe (PATH search) and cmd's for /f

What and why.

Done when: 

Found 12-12 doing 0128. The ISO's ntdll is MSVC-built (Build_MSVC_x64, with DPRINTs); ros-build.sh builds ntdll
with mingw gcc (Release). With that ntdll in system32, the suite's "where.exe sort.exe" run from Z:\tmp\w prints
"Could not find files" (status 1), and cmd's `for /f %i in ('hostname')` gives nothing; the rest of the suite
passes. Not 0022: an ntdll from the same tree without it does the same. From system32 where.exe succeeds (it finds
sort.exe in the current directory first).

What the NOT log shows: where.exe's first lookup, pattern "sort.exe" (PATHEXT's empty first entry) in Z:\tmp\w,
fails (STATUS_NO_SUCH_FILE) in both; with the ISO's ntdll it then tries sort.exe.COM, .EXE, ... and the PATH's
directories; with ours it goes straight to its error message. where.c's loop after a failed FindFirstFileExW
just goes on, so its state seems corrupted.

Ruled out, each by a probe run with both ntdlls (same results): the environment (PATH, PATHEXT, COMSPEC; the
block), FindFirstFileExW on those names (failing and finding), msvcrt's realloc/HeapReAlloc growth, msvcrt's
wcstok (by GetProcAddress) and TlsAlloc/TlsGetValue, callee-saved registers (rbx rbp rdi rsi r12-r15
xmm6-xmm15) across FindFirstFileExW, GetEnvironmentVariableW, heap calls, SetLastError, GetFullPathNameW; no
exception in the log.

Next: disassemble where.exe's WhereSearchFiles/WhereSearchGeneric and break there (a NOT_BREAK at its address,
or a register dump on its call to FindFirstFileExW); or call where.exe's path with an MSVC-built probe; or build
ntdll Debug (DBG=1) like the ISO's. Until then, 0128's ntdll is only staged with PATCHED_NTDLL=1.

## Log

- 2026-12-12: opened.
- 2026-12-12: found and fixed (poke's 2-hour box). Not gcc and not 0022: a version mismatch. The system32 the tests
  use (/scratch/rainyday/ros-iso/system32) is ReactOS 0.4.16-dev-2669-g56ca095 (MSVC, 2026-04-29: its ntoskrnl
  says so), not the 0db2415 of the ISO's name that ros-build.sh builds from. Between the two, RTL's
  RtlQueryEnvironmentVariable (ef70bdf990, 05-02) and kernel32's GetEnvironmentVariable (242937b122, 05-04) changed
  together: the old kernel32 passes MaximumLength = (nSize - 1) chars and the old RTL accepts a value that fills
  it without its NUL; the new RTL wants room for the NUL. So with a 0db2415 ntdll under the 56ca095 kernel32, a
  variable asked for with exactly the size GetEnvironmentVariableW(name, NULL, 0) gave comes back empty (the size
  again): where.exe's PATH and PATHEXT were empty, so it searched only the current directory; cmd's for /f the same.
  Shown by a probe (RtlQueryEnvironmentVariable_U at MaximumLength 64..72; kernel32 at nSize 33..35) with both
  ntdlls. (My earlier env probe used a fixed 2048-char buffer and could not see it; another round of probes ran
  with the ISO's ntdll by mistake after the PATCHED_NTDLL gate went in.)
  Fix: tools/ros-build.sh builds ntdll from the system32's own commit (ROS_NTDLL_COMMIT, default 56ca095), in a tree
  of its own (/scratch/rainyday/ros-56ca095, a worktree) with only the patches that touch dll/ntdll; 0022 applies
  there unchanged. That ntdll is the default again in rulswtest (PATCHED_NTDLL=0: the ISO's).
  Follow-up: the other patched DLLs are still built from 0db2415 over a 56ca095 system32; each mixes only as far
  as its ABI with the others held still between the two (the patched kernel32 being "tried apart" may be this).
- 2026-12-12: open -> done. Fixed: ntdll built from the system32's commit (56ca095); suite PASS with it as the default, tls-check PASS
- 2026-12-12: follow-up done in 0130: all core DLLs from 56ca095 now, the shell set from 0db2415 with an import check
