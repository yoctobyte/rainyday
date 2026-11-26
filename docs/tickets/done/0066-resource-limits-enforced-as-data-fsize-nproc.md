---
id: 0066
type: bug
area: proc
prio: 75
parent: 0015
blocked-by:
owner:
created: 2026-11-26
summary: RLIMIT_AS, RLIMIT_DATA, RLIMIT_FSIZE and RLIMIT_NPROC are kept and shown in /proc/PID/limits but never enforced (only CPU, STACK, CORE, NOFILE, MEMLOCK, MSGQUEUE, RTPRIO are). A user cannot be limited: one fills the process table (root can then not fork), or all memory (with no OOM killer, a page fault of any process then fails: the fuzzer's root supervisor died of SIGSEGV on its own stack, ticket 0055). Enforce them as Linux does: NPROC at fork/clone (EAGAIN; root and CAP_SYS_RESOURCE/ADMIN exempt), AS on every growth of an address space (mmap, brk, mremap, the stack; ENOMEM), DATA on brk and private writable mappings, FSIZE on writes, truncate and fallocate (EFBIG and SIGXFSZ). Done when: a test of each, on Linux first; the fuzzer's limits hold (its generations within the VM's memory).
---

# 0066 Resource limits enforced: AS, DATA, FSIZE, NPROC

What and why.

Done when: 

## Log

- 2026-11-26: opened.
- 2026-11-26: done in the kernel: NPROC at fork/clone (the caller's real user's processes and threads, as Linux counts them; root, CAP_SYS_RESOURCE, CAP_SYS_ADMIN exempt; EAGAIN). AS and DATA through uvm_may_grow (Linux's may_expand_vm): map_region (a fixed map over regions counts only what it adds), brk and mremap in place (uvm_grow), mremap's move, device maps; DATA is private writable memory, the heap included. FSIZE: a write at the limit EFBIG and SIGXFSZ, one across it cut; truncate, ftruncate (growing) and fallocate (not KEEP_SIZE) past it EFBIG and SIGXFSZ. user/rlimittest.c: ok on Linux 6.18 as root, four FAILs on the old kernel, ok now; in the quick list (80/80). The fuzzer's generations are held to 12 processes of 48 MiB now, within the VM: seed 6 ran 10 minutes on each kernel with no finding (3.6 M calls on gcc).
- 2026-11-26: open -> done.
