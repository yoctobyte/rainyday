---
id: 0237
type: feature
area: proc
prio: 3
parent: 0083
blocked-by:
owner:
created: 2026-12-30
summary: Firefox's sandbox launcher reads and writes its suspended child's memory (ReadProcessMemory/WriteProcessMemory, VirtualAllocEx: its interceptions) before resuming it; NOT fails it with ERROR_PARTIAL_COPY (12-30, job 54bc). Until then MOZ_DISABLE_*_SANDBOX=1.
---

# 0237 Cross-process memory on a suspended child (Chromium sandbox)

What and why.

Done when: 

## Log

- 2026-12-30: opened.
- 2026-12-31: Cause, from not/nt_spawn.c: a process made suspended (PR_PENDING) is no Linux process yet, only a plan. Its memory is the regions NtAllocateVirtualMemory gave it (p->mem: the PEB, parameters, VirtualAllocEx). Its image and ntdll are not mapped until it is resumed, by peload. So the sandbox's NtRead/WriteVirtualMemory into the child's ntdll (its interception thunks, at the parent's ntdll address) find no region and return STATUS_PARTIAL_COPY. Its NtProtectVirtualMemory there fails as well (INVALID_PAGE_PROTECTION). Fix: a suspended process is started for real. peload maps the image and ntdll, then stops before the entry (a futex or SIGSTOP), and resume lets it go. Writes go through process_vm_writev, or /proc/PID/mem for read-only pages. The child's ntdll must sit at the parent's address, as on Windows (one base per boot); check that peload does this. Bigger change: it touches every PR_PENDING path (13 uses). Done when Firefox runs with its sandbox on (apps-check firefox without MOZ_DISABLE_*_SANDBOX), plus a test of WriteProcessMemory into a suspended child's ntdll, read back after resume.
- 2027-01-01: Done: a suspended process's memory is now carried over. Reads of its image and ntdll come from the parent's copy. Writes over them become patches, and regions given to it keep their writes and protections. peload puts both in (PELOAD_MEM) before the program runs, and the PEB stand-in has ImageBaseAddress. Tests: ntsuspend right (full NOT suite PASS, job 9c91). Firefox with its sandbox on (6126) gets past the launcher's writes, no ERROR_PARTIAL_COPY, to the same crypt32 CryptHashData bad handle as with sandboxes off (0232); crashhelper.exe also faults at +0x108c5. Regressions: nppinst32, innoinst32, 7zipmsi, notepadpp (5f7c), keepassxc (74ae) PASS.
- 2027-01-01: open -> done. suspended child memory carried over; ntsuspend right; Firefox's launcher passes
