---
id: 0140
type: bug
area: proc
prio: 35
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: tools/ntthreadfault-check.sh: a DLL_THREAD_ATTACH fault, found by LdrpInitializeThread's handler, ends in an int3 after RtlUnwindEx returns (MSVC and clang-cl ntdll alike; gcc's does not even find the handler, 0139)
---

# 0140 An exception caught in a thread NOT made: RtlUnwindEx returns instead of reaching the except block

Found in 0139's clang-cl experiment. tools/ntthreadfault-check.sh (user/ntthreadfault.c): a DLL whose DllMain
faults on DLL_THREAD_ATTACH. On Windows, LdrpInitializeThread's _SEH2_EXCEPT catches it and the thread runs its
routine. Here, with the ISO's MSVC ntdll and with a clang-cl one, the handler is found (dispatch works), but
the unwind to it returns: `__C_specific_handler` calls RtlUnwindEx, which never returns, and the int3 the
compiler put after the call ends the process (0x80000003 at MSVC ntdll+0x5eb2d, clang-cl ntdll+0x325a4). With
gcc's ntdll the handler is not even found (0139). The same unwind on the process's first thread works
(tools/ntinitfault-check.sh, DLL_PROCESS_ATTACH). So it is likely how NOT starts a thread (nt_thread.c: the
APC frame of LdrInitializeThunk on its stack, the TEB's stack base and limit), a frame RtlpUnwindInternal
cannot walk or a limit that puts the target frame off the stack.

Done when: tools/ntthreadfault-check.sh passes with the ISO's ntdll (ROS_PATCHED without ntdll.dll).

## Log

- 2026-12-13: opened.
