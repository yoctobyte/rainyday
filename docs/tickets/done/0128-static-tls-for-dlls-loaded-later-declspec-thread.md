---
id: 0128
type: feature
area: proc
prio: 50
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: ReactOS gives static TLS only to the modules there at process start; a DLL loaded later got index 0 and no data. Now a new slot and every thread's vector replaced, as Windows does
---

# 0128 Static TLS for DLLs loaded later (__declspec(thread) through LoadLibrary): ntdll patch + ProcessTlsInformation in NOT

What and why.

Done when: 

Morning-list question 7 (poke's item 2, 12-12): a marked ntdll patch with a fallback.

ReactOS's ntdll (LdrpInitializeTls) gives TLS slots only to the modules loaded at the process's start; a DLL
loaded later by LoadLibrary keeps *AddressOfIndex 0 and gets no data block, so its __declspec(thread)
variables are the exe's slot 0 (or nothing), and its TLS callbacks are not called (TlsIndex 0).

The change, as Windows (Vista and later) does it:
- not/reactos/0022 (ntdll ldrinit.c): LdrpRunInitializeRoutines, for each module new since the process's start
  that has a TLS directory: a new slot (pinned, never reused), and every thread's vector replaced by one entry
  longer with that slot's block (the template, then zero fill: SizeOfZeroFill, which ReactOS's own allocation
  leaves out), through NtSetInformationProcess(ProcessTlsInformation, ReplaceVector); asked again with more
  vectors when there are more threads. Fallback, when this thread's vector was not replaced (a kernel without
  it: ReactOS's own): this thread's vector only, said by DPRINT; threads made later get it from LdrpAllocateTls
  either way. LdrpFreeTls bounds its index by the vector's heap size (the fallback leaves other threads'
  vectors short). The TLS callbacks are called on DLL_PROCESS_ATTACH for those DLLs too. Under the loader lock,
  so no thread starts meanwhile; old vectors are kept, not freed (a thread may be reading one).
- NOT: ProcessTlsInformation (class 35) for the current process (nt_thread.c threads_tls_replace): each running
  thread (NtCreateThread's, and every thread's TEB kept from its calls: thread_seen, also giving the first
  thread's TEB to ThreadBasicInformation) gets one of the new vectors, its old entries copied in first.
- Test: user/nttls.c and user/nttlsdll.c (the DLL compiled by clang, which makes the MSVC model, gs:0x58 and
  _tls_index; mingw gcc's __thread is emutls). Note: every mingw-linked image has a TLS directory (tlssup), so
  NOT's own DLLs loaded later (notaud.drv, mmdevapi.dll, ...) take this path too.

## Log

- 2026-12-12: opened.
- 2026-12-12: done, with one limit. Checks: tools/tls-check.sh (new) PASS. Full way: each thread its own copy
  (template 42, zero fill 0), the earlier thread, this one and a later one; both callbacks. Fallback (NOT_TLS_INFO=0):
  this thread and later ones right, the earlier thread without a slot ends cleanly (LdrpFreeTls bounded).
  The limit: any gcc-built ntdll (0022 or not) breaks ReactOS's MSVC-built where.exe and cmd's for /f in the
  suite (0129). So rulswtest stages it only with PATCHED_NTDLL=1 and the base suite keeps the ISO's ntdll;
  ros-build.sh builds it (dll/ntdll). The owner decides whether to make it the default after 0129.
- 2026-12-12: open -> done. tls-check PASS (full way and fallback); patched ntdll opt-in (PATCHED_NTDLL=1) until 0129
- 2026-12-12: the limit is gone: 0129 was a version mismatch (ntdll built from 0db2415, the system32 from 56ca095),
  not gcc. ntdll is now built from 56ca095 with 0022 and is the default in rulswtest again.

