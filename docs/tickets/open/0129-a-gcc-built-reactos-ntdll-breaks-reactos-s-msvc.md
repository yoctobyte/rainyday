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
