---
id: 0138
type: bug
area: proc
prio: 30
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: during LdrpInitializeProcess, ntdll's RtlRaiseStatus (handler two frames up, LdrpSnapIAT's _SEH2) faults in RtlVirtualUnwind (UWOP_PUSH_NONVOL through Rsp 0xfffff80049000000); 0135 worked around it
---

# 0138 An exception raised in the loader at startup faults in RtlVirtualUnwind before reaching its handler

Found in 0135. A missing import made LdrpSnapThunk call RtlRaiseStatus(STATUS_ENTRYPOINT_NOT_FOUND). Its
caller, LdrpSnapIAT, catches it with _SEH2 one frame up. The dispatch still faulted in RtlVirtualUnwind+0x463,
an UWOP_PUSH_NONVOL reading through the unwind context's Rsp, which was 0xfffff80049000000. An earlier op of
the same frame had set it, probably UWOP_SET_FPREG from a junk Rbp.

The faults then nested until the stack was full. __seh2$$filter frames are on the stack, so the filter ran
and it was the unwind (RtlUnwindEx) that failed.

RaiseException from the program's own code is caught fine (the suite's "RaiseException caught"). So the
failure is either in walking ntdll's own gcc frames during the loader's start, or in the frames NOT puts below
LdrInitializeThunk. Those are peload's pe_start, and LdrInitializeThunk's `mov rbp, 0; .setframe rbp, 0`.

Patch 0034 (0135) avoids the raise: the snap returns the status, as Windows does. Any other exception during
the loader's start would still hit this.

Moving peload's start CONTEXT off the stack made no difference.

Done when: an exception raised and caught inside ntdll while the process starts (a test: a DLL's import
snapped with the old raise, or an ntdll _SEH2 path that is hit at startup) is caught without a fault.

## Log

- 2026-12-13: opened.
- 2026-12-13: cause found, and it is not NOT's frames. With NOT_TRACE=exception and the whole log (APPLOG),
  the first fault is in `__seh2$$filter__232`, LdrpSnapIAT's filter, which __C_specific_handler calls:
  `mov %rbx,-0x68(%rbp); mov %rsi,-0x78(%rbp)` ahead of the jump to `__seh2_global_filter_func`, which is
  the thing that sets rbp to the frame. rbp was still the caller's, 0xfffff80049000000. The RtlVirtualUnwind
  fault came after, from the dispatch of that fault. Why gcc puts code there (PSEH2's gcc amd64 macros,
  sdk/lib/pseh/include/pseh/pseh2_64.h): `_SEH3$_EMIT_DEFS`'s asm goto names the filter and finally labels as
  targets. gcc therefore sees a path from the end of the try into them and puts that edge's register stores at
  the label. In the except case it also thinks the filter funclet falls through into the except block, which
  keeps variables live there. A scan of every filter and finally entry (objdump, code ahead of the jmp other
  than `mov %rbp,%rax` and the lea) found 35 in our patched set: ntdll (LdrLoadDll,
  LdrpRunInitializeRoutines, LdrpSnapIAT, RtlCreateUserProcess), kernel32 11 (OutputDebugStringA,
  QueryDosDeviceW, EnumResourceNamesW...), user32 6 (IntCallWindowProcA/W, User32CallHookProcFromKernel...),
  crypt32 10 (ASN.1 decoders), ws2_32 getsockopt, comctl32 TREEVIEW_GetItemT, winspool SpoolerInit. They work
  only when rbp happens to be the function's own frame.
  Patch 0035 (all trees). Its first form (all registers clobbered on the single asm goto, plus
  `__builtin_unreachable()`) left the entries clean but made gcc put begin_try in a reload block after the
  try: 33 of ntdll's 50 scopes were empty, and the DllMain test's exception went unhandled. Address-only
  bounds (`"i"(&&label)`) gave 1-byte scopes. The final form:
  - the filter's and finally's entry is a stub in the label's asm itself (mov %rbp,%rax; lea; jmp), so
    nothing gcc puts at the C label runs;
  - the asm goto for the filter and except labels clobbers all registers but rbp and rsp;
  - the try's bounds are in an asm goto of their own, without clobbers;
  - `__builtin_unreachable()` follows each jump.
  tools/pseh-check.py checks the built DLLs: entries, and scopes of a byte or less. New test
  tools/ntinitfault-check.sh (user/ntinitfault.c): a DLL whose DllMain faults at process start must end the
  process with 0xc0000142 (status 66) and no fault. On the old set: status 5, the same unhandled 0xc0000005 at
  ntdll+0x46633. With 0035: PASS. Found on the way, not fixed here: gcc lays out parts of a try body outside
  its scope, as it always did (0139).
- 2026-12-13: open -> done. ntinitfault-check PASS (a DLL's DllMain fault at process start caught by ntdll: 0xc0000142); every filter/finally entry in the patched set clean (tools/pseh-check.py); suite, ntmissing, ntgdiprint, ntprint and all 11 apps PASS. Body layout outside scopes: 0139.
