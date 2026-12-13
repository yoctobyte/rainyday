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
