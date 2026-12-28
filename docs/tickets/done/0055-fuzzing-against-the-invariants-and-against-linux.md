---
id: 0055
type: feature
area: security
prio: 65
parent: 0051
blocked-by:
owner:
created: 2026-11-18
summary: random system calls against the invariant build, results compared with Linux where both answer, and gcc against pxx builds
---

# 0055 Fuzzing against the invariants, and against Linux

- A fuzzer: random system calls with argument shapes from a small table
  (pointers: valid, unmapped, kernel, wrapping; lengths: 0, page, huge),
  for minutes, under the invariant build (0054); a panic or a broken
  invariant is a finding, with the seed to replay it.
- Differential: the units' tests already run on Linux first; add the
  fuzzer's deterministic calls run on both, and compare results (errno
  classes, not exact values).
- Two compilers: the same fuzz seed on the gcc and the pxx kernel.

Done when: tools/fuzz.sh SEED MINUTES runs; an hour each on both kernels
finds nothing new (or its findings are tickets).

## Log

- 2026-11-18: opened.
- 2026-11-26: user/fuzz.c and tools/fuzz.sh SEED MINUTES [KERNEL]: a root supervisor forks generations; each drops to uid 1000 under limits (64 processes, 64 MiB, 4 MiB files, 128 fds) in a fresh /tmp/fz, opens 14 kinds of descriptor, and makes 3000 calls with arguments from a table of shapes. A watchdog SIGALRM every 20 ms (re-armed after a call that may undo it) ends blocking calls; the supervisor's 3 s limit and a uid-1000 kill(-1) end the rest. Runs under invariants=64, kmalloc.poison=1, uaccess.strict=1. The first finding: the kernel logged every unknown system call (and every user fault, a signal with no stack, ...) to the console unthrottled; a serial line takes ~10 KB/s, so any process kept the kernel writing it (sampled RIPs: console_serial_putc). Now kprintf_ratelimit (10 in 5 s, the rest counted, as Linux's printk_ratelimit) before each message a process can cause. Calls per minute: 20k before, 280k after.
- 2026-11-26: found and fixed: (1) a read of a pidfd, the vfio container or group, a fence or a dma-buf, or a 0-byte write to one, went on to the inode path with no inode (a NULL dereference: panic). Now EINVAL as on Linux; user/kindrwtest.c (fails before, passes after). (2) shmat at a given address looked for an overlap page by page: a big segment (SysV segments outlive their maker, so it took several generations to set up) was 2^35 lookups under the big lock, a hang of the whole system (sampled RIPs: sys_shmat, uvm_find). Now the range is checked and one uvm_overlap; ipctest has a 16 TiB segment at a fixed address. The fuzzer's descriptors widened to every kind a user can open (pidfd, mqueue, inotify, signalfd, pty, FIFO, /proc/self/mem, the device nodes, fsopen, more sockets). Differential: fuzz.diff=1 and tools/fuzzdiff.py; Linux (Alpine's linux-lts) boots under tools/fuzz.sh as KERNEL.
- 2026-11-26: found and fixed (3): a PROT_NONE MAP_HUGETLB mapping's pages were in user reach (uvm_install ignored the region's protection; the invariants caught it, generation 50 of seed 4); uvm_install now follows the region (user only if any access, writable only if it may be); mmap with neither MAP_SHARED nor MAP_PRIVATE is EINVAL as Linux (it was taken); mprottest has both. (4) The fuzzer's limits were not enforced (RLIMIT_AS, NPROC, FSIZE, DATA: ticket 0066), so a generation took all memory and, with no OOM killer, the root supervisor's own stack fault failed (seed 5, generation 722: fine with 4 GiB). (5) A system call runs with interrupts off from entry to return (SYSCALL masks IF): a long one (getrandom of 1 GiB: ~a minute of ChaCha20) took no timer interrupt, so no signal ended it, nothing else ran, and other interrupts waited. syscall_break() now does the timer's work from the clock in such loops (getrandom, the read/write bounce loop, sendfile, copy_file_range), yields when the slice is up, and stops at a signal (any for /dev/zero, urandom and getrandom; SIGKILL only for files, as Linux); randtest has a 1 GiB getrandom ended by a 50 ms alarm. Other long calls still hold interrupts off: worth a ticket if the fuzzer shows more. The supervisor removes SysV objects and its mqueue after each generation (they outlive their makers and filled memory). In regress: fuzz (3 min a kernel, the day's seed).
- 2026-11-26: found and fixed (6): link and rename took "." and ".." as new names (seed 7, generation 1068: a regular file named "." in the generation's directory, unlisted as an entry of its own and never removable; the supervisor's fresh directory then failed). Now EEXIST (link) and EBUSY (rename), as Linux. (7) renameat2 dropped its flags: RENAME_NOREPLACE replaced the target, RENAME_EXCHANGE was a plain rename. Now NOREPLACE is EEXIST when the name is taken, EXCHANGE swaps the two names on the in-memory filesystem (EINVAL on disk ones, as Linux's without support), WHITEOUT and unknown flags EINVAL. user/dotnametest.c (each call that makes a name, given . .. ./ ../ /tmp/.; the flags): ok on Linux, fails on the old kernel, ok now; in the quick list. The supervisor now reports what root cannot remove (fz-left, with a raw getdents of it).
- 2026-11-26: The hour, gcc kernel (seed 8, 3c19d4e's code): 11,681 generations, 20.6 M calls, nothing found. The pxx kernel's hour next (current code, pxx latest).
- 2026-11-26: open -> done. done-when met: seed 8, an hour on each kernel (current code): gcc 11,681 generations / 20.6 M calls, pxx 8,383 / 14.6 M, nothing new. Seven findings before that, each fixed with a test (docs/assurance.md); fuzz in regress (3 min a kernel).
- 2026-12-28 (kernel session): 16 one-minute runs on head c24964ee, on
  seven: seeds 2801-2808 (smp2), 2811-2814 (smp4), 2821-2824 (smp4,
  CONFIG_BIGLOCK=n). All PASS: 242-323 generations and 436000-585000 calls
  each, about 8 million calls in all, invariants on. Alongside, a read of
  the entry points (setsockopt, bpf, ioctl's common part, every function
  reading one user address twice): nothing to fix.
- 2026-12-28 (kernel session): fz-res recorded every failure as EPERM:
  libc's syscall() returns -1 with errno, and -r was taken as the errno, so
  fuzzdiff.py compared success against failure only. Fixed. With real
  errnos, the reach over 125000 calls (3 seeds, a minute each): 7.3%
  succeeded, 215 of 456 numbers never did; ENOSYS 30% (numbers 335-423,
  none on x86-64), EINVAL 22%, EFAULT 18%, EBADF 9%. Now the gap is skipped,
  and half the calls get shaped arguments only (a descriptor first for the
  97 calls that take one, AT_FDCWD at times for the *at ones; buffers,
  paths, lengths 1-4096, small flags): 10.5% succeed, 197 numbers do at
  least once (was 154), never-ok 170. The 3 runs passed. Generations of
  earlier seeds replay differently from here on.
