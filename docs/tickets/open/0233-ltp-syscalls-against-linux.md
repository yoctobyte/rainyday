---
id: 0233
type: chore
area: proc
prio: 50
parent:
blocked-by:
owner: kernel session
created: 2026-12-28
summary: The Linux Test Project's syscalls set on Rainyday against Linux in the same VMs: what differs, fixed in batches; what is too big, listed here.
---

## How it is run (kept out of the repo)

LTP 20260930 (ltp-full tarball, sha256 checked), testcases/kernel/syscalls
built static on seven, 1569 programs, 1552 runtest lines. Each chunk of
100 runtest lines runs in one VM (busybox initramfs, the tests in it, 180 s
a test, -m 2G -smp 2): "LTPRES tag rc secs" and the TFAIL/TBROK lines on
the console. The same chunks on Alpine's linux-lts 6.18 in the same setup,
then compared by result class (pass, conf, broken, fail). Three VMs at a
time fit in a 16-20 GB seven job, six do not.

## 2026-12-28: runtest lines 1-600 (chunks 00-05)

Rainyday passed 338 of 600 before, 366 after batches 1-2 (Linux 389).
Linux's "broken" are mostly modules
and tools its initramfs lacks; Rainyday passes 18 that Linux breaks on.

Fixed (two batches):
- a path with no NUL in PATH_MAX was EFAULT, not ENAMETOOLONG (the copy
  knew, user_string lost it): now carried to the 25 user_path callers and
  chroot (chroot03, fchmodat02)
- chroot: path, search permission, then the capability, as Linux (chroot04)
- an empty path against a descriptor that is not a directory: ENOENT
- F_GETLK reported the newest conflicting lock, not the first by offset
  (fcntl11, fcntl21)
- epoll_create(-1) succeeded (the int was read as 64 bits); epoll_pwait2
  took a negative timeout; epoll_ctl took /dev/null, /dev/zero and fsopen
  descriptors (no poll there on Linux); epoll_wait with more ready than
  maxevents always told the same ones: it rotates now (epoll_wait14)
- dup3 flags, faccessat2 mode, fstatat flags, adjtimex ADJ_ADJTIME alone,
  clock_nanosleep on a thread's CPU clock (EOPNOTSUPP), arch_prctl
  ARCH_GET/SET_CPUID (1, ENODEV: no CPUID faulting)
- getsockname/getpeername: negative length EINVAL, a null name with room
  EFAULT; getsockopt: negative optlen EINVAL
- fsync/fdatasync on what has no fsync on Linux (null, zero, random, ttys,
  the event files): EINVAL
- F_SETSIG/F_GETSIG (the signal O_ASYNC sends; sockets only, as SIGIO here)
- TCGETA (the old struct termio, read only)
- add_key: a keyring with a payload pointer and plen 0 is fine
- keys: KEYCTL_MOVE (and its capability bit), DESCRIBE and GET_SECURITY
  leave a too-small buffer alone, GET_SECURITY without view is ENOKEY,
  keyrings named from '.' cannot be joined (CVE-2016-9604)
- /proc/sys/kernel/tainted (0), /proc/sys/fs/pipe-max-size (read only: the
  ring is fixed), /proc/sys/kernel/keys/{maxkeys,maxbytes,root_*} (read
  only)

## Too big for a batch, or a decision

- bpf: hash maps (bpf_map01), and the programs LTP's bpf_prog01 loads
  (bpfdev.c has array and LPM maps and a small verifier: 0206)
- EPOLLEXCLUSIVE: one event wakes one of the waiters (epoll_wait16)
- request_key's negative keys (keyctl07)
- inotify12 (an event told twice)
- NS_GET_USERNS from a child user namespace (ioctl_ns06): 0070, no real
  user namespaces (owner's decision)
- /proc/sys/net/ipv4/conf/lo/tag (clone09)
- mq_notify's SIGEV_THREAD (the libc's netlink socket; mq_notify01, 03)
- process_vm_readv/writev's checks (process_vm_readv01, writev01)
- ptrace: PTRACE_POKEUSER of the debug registers, PTRACE_GETSIGINFO on a
  stopped child (ptrace08-11)
- mseal (mseal01), MAP_GROWSDOWN (mmap18), mincore of a child's locked
  pages (mincore04), MAP_LOCKED (mmap14), MADV_REMOVE (madvise02)
- prctl: PR_SET_TSC (prctl10), timer slack inherited (prctl08), the
  checks prctl02 makes
- name_to_handle_at/open_by_handle_at's argument checks (02 of each)
- KEYCTL_RESTRICT_KEYRING (keyctl22)
- writing read-only sysctls fails at close with EIO, Linux at the write
  (mq_open01, fcntl35, keyctl02): one change in procfs
- realpath01 (getcwd's search permission), mount08 (mounting a
  /proc/PID/fd link), nice05 (scheduler: nice shares on one CPU)
- tests TCONF here that pass on Linux: mostly a loop device and mkfs
  (access04, chmod06, chown04, creat06...): look at once the rest is done

## 2026-12-28: runtest lines 601-1000 (chunks 06-09; 10 halted at reboot01)

Rainyday 252 pass, Linux 359 (Linux's 87 broken: modules, tools).
Rainyday passes 14 Linux breaks on (mount, open_tree, move_mount ...).

Fixed (batch 3):
- O_ASYNC and F_SETSIG on pipes: the read end's owner told of data, the
  write end's of room (fcntl31); FIONREAD on a pipe (pipe12)
- F_SETLKW that would close a circle of POSIX lock waiters: EDEADLK, ten
  steps followed, as Linux (fcntl17)
- msgctl/shmctl IPC_INFO, MSG_INFO, SHM_INFO wrote a whole msqid_ds or
  shmid_ds back over the caller's smaller struct (msgctl12 killed so)
- readv family: a length negative as ssize_t, or a sum that is, EINVAL
  (preadv02, pwritev02); readlink with bufsiz <= 0 EINVAL (readlink03,
  readlinkat02); clock_nanosleep took a negative second (nanosleep04)
- mlock with RLIMIT_MEMLOCK 0 EPERM; mlockall past the limit ENOMEM;
  VmLck in /proc/PID/status (mlock02, mlock202, mlockall03, mlock201,
  mlock203, munlockall01)
- msync MS_INVALIDATE of locked pages EBUSY (msync03); mmap of length 0
  EINVAL before the file's mode (mmap06); a shared /dev/zero map from a
  read-only descriptor could be made writable by mprotect (mprotect01);
  MAP_SHARED_VALIDATE with an unknown flag EOPNOTSUPP (mmap20)
- landlock_create_ruleset with a size over a page E2BIG (landlock01)
- pidfd_send_signal takes an open /proc/PID (pidfd_send_signal01, 02)
- mq_notify checks the sigevent before the descriptor (mq_notify02)
- O_NOATIME on a file not one's own EPERM (open02); O_CREAT through a
  symlink to a directory EISDIR (open11)
- kcmp KCMP_FS tells CLONE_FS's sharing (kcmp03)
- /proc/sys/kernel/osrelease, version (newuname01); fs/pipe-user-pages-
  soft, -hard 0, no limit (pipe15)
- leases: F_SETLEASE, F_GETLEASE; an open for writing (or any, for a write
  lease) or a truncate tells the holder by SIGIO or F_SETSIG's signal and
  waits for it to let go or downgrade, or lease-break-time (45 s, root
  sets it); O_NONBLOCK opens EWOULDBLOCK; waiting openers count as opens,
  as Linux's (fcntl23-27, fcntl33; locktest)
- a namespace's first SysV IPC object is id 0, as Linux's (msgctl06 took
  a first id for an index)

## 2026-12-28: runtest lines 1001-1552 (chunks 10-15)

Rainyday 330 pass of 552, Linux 380 (Linux's 99 broken: modules,
tools); Rainyday passes 24 Linux breaks on (rename, statfs, utime ...).
Batch 3's tests rerun: 52 of the 60 pass.

Fixed (batch 4):
- preadv, pwritev with a negative offset EINVAL (-1 is the file's own
  offset for the v2 calls only: preadv02, pwritev02)
- pidfd_send_signal on an open /proc/PID (its directory knew no pid)
- MAP_LOCKED: locked and brought in, as mlock (mmap14, msync03)
- F_SETOWN's process group (-pgid) read as an int (fcntl31)
- sched_getparam, setparam, setscheduler, getattr, setattr: NULL or a
  negative pid EINVAL before the copy (sched_getparam03 ...)
- tkill, tgkill with an id <= 0 EINVAL; setpgid's negative group first,
  as an int; settimeofday before 1970 EINVAL; syslog's NULL buffer
  EINVAL; sync_file_range on a FIFO ESPIPE; wait4(INT_MIN) ESRCH;
  futex_waitv's NULL waiters EINVAL; select checks exceptfds' descriptors
- SA_RESETHAND resets the handler only, its flags stay (sigaction01)
- timer_create takes SIGEV_THREAD as a signal, as Linux (timer_create01)
- timerfd's absolute times by the clock as it reads now, not as ticks
  since boot (timerfd01)
- SHM_LOCK sets SHM_LOCKED in the mode (shmctl07); IPC times from the
  realtime clock with its part second (shmctl01)
- /proc/sysvipc/shm, msg, sem; /proc/sys/kernel/shmmax, shmmni, shmall,
  msgmax, msgmnb, msgmni, sem, read only (shmctl03, shmget03)

Left to rainyday-2 (net/socket.c, theirs now): send on a never connected
TCP socket EPIPE, shutdown of one ENOTCONN, socketpair01's errno.

Too big or open: request_key's negative and revoked keys (request_key02,
04, 06), SCHED_DEADLINE, setgroups past 32 groups, splice's checks
(splice03, 06, 07), vmsplice (01, 04 time out), statx03, memfd_create01's
reopen through /proc, unshare03 (nr_open), tgkill02 (the RT queue
limit), timer_settime02, 03 (overrun), futex_cmp_requeue02, realpath01,
unlinkat01, setxattr03 (FS_IOC_SETFLAGS immutable), /proc/sys/kernel/printk
(syslog11).

- (batch 4, after js73) select's nfds an int; setpgid to a group that
  is not there EPERM; settime checks the time before the capability;
  sync_file_range on a device ESPIPE; syslog's console level 1 to 8;
  POSIX timers' absolute times by the clock as it reads now, and
  timer_gettime, timerfd_gettime without the tick added for never early;
  /proc/sys/kernel/shmmax, shmmni, shmall, msgmax, msgmnb, msgmni
  written by root, per IPC namespace, taken (ENOSPC, EINVAL past them;
  ipctest). Checked on seven (js74): 4 arch builds, quick list 187/187,
  units 14/14, the batch's LTP tests pass but CPU-time timers firing
  early (timer_settime01) and timer_settime02, 03.

- (batch 5, written while the full run of 12-29 ran) timer_settime
  with no new value EINVAL (timer_settime02); overruns counted from an
  absolute time long past, at most INT_MAX (timer_settime03); CPU-time
  timers a tick later, never early (timer_settime01); timertest.
- checked on seven (js76): 4 arch builds, quick list 189/189, units
  15/15; timer_settime01-03, timer_gettime01 pass; with rainyday-2's
  bea65107 shutdown02 and socketpair01 pass, sendto01 and sendmsg01 have
  two cases left (invalid flags EOPNOTSUPP, a bad address length EINVAL:
  told rainyday-2); pselect02 times out (to look at).
- rainyday-2's c82eb9e1: sendto's address length checked, MSG_OOB sent
  is EOPNOTSUPP everywhere (Linux sends urgent data on TCP and UNIX
  streams: a gap now refused, not faked). Rerun sendto01, sendmsg01 and
  the OOB users (recv01, recvfrom01, recvmsg01, send01, sendto02) next.

## 2026-12-29: all 1552 lines after batches 3-4 (f5cd831d)

Rainyday 1001 pass, 318 conf, 173 broken, 47 fail; Linux 6.18 (its runs
of 12-28, the same setup) 1063 pass, 169 conf, 302 broken, 5 fail.
Rainyday passes 59 tests Linux breaks on or fails; 63 the other way.
Most of Rainyday's TCONFs are a loop device and mkfs the image lacks
(Linux breaks on the same for want of modules).

- 2026-12-29: f5cd831d's absolute timers overflowed at INT64_MAX s (due
  at once: every systemd looped, poke's find); ns_until caps the
  difference. Also: pselect/ppoll/select with a negative timeout EINVAL
  (pselect02 waited for ever), /proc/sys/fs/pipe-max-size root-writable
  and taken for unprivileged users (fcntl35). Checked: js77 (4 arches,
  189/189, units 15/15, pselect02 fcntl35 pass), js78 (systemdtest PASS),
  js79 (Debian 13). poll02/pselect01/select02 "slept too long" in js77
  only, passed in the full run: watch.

- 2026-12-29: pipe-user-pages-soft and -hard as Linux's (16384 pages, no
  hard; a user's pipes counted by real uid; past soft an unprivileged
  user's new pipe holds 2 pages and none grows, past hard ENFILE):
  pipe15 passes; pipesztest. js83: 4 arches, units 15/15, LTP pipe*,
  fcntl3x pass. recv01/recvfrom01/recvmsg01/send01 break on connect to
  0.0.0.0 (ENETUNREACH; Linux: loopback), as in the full run.

- 2026-12-29: /proc/sys/fs/mqueue/* root-writable in Linux's ranges (one
  set for the system); mq_open01 passes, of mq_* only mq_notify01/03 left
  (SIGEV_THREAD). select02/pselect01/nanosleep01 "slept too long" come
  and go between runs on seven: load, not a change (watch the full run).

## Next

All 1552 lines once more on both kernels (once, the daily full run),
then what is left: CPU-time timers, timer_settime02/03, and the list
above.

2026-12-30 (full run on 871e979b, pxx v457): 1006 pass / 55 fail against
Linux's 1063 / 5. The ten timer tests "slept for too long" pass alone (3 VMs
in parallel). Fixed: signal06, a frame that cannot be written (alternate
stack read only) killed the process; now a SIGSEGV to its handler, as
Linux's force_sigsegv (altstacktest). Found by nomemtest in the same run: a
pipe made while its user's page count had no memory was later counted
against that count from the wrong base; the count reached 0 while other
pipes held it, and it was freed under them (write after free). The
pxx-built altstacktest faulted (on Linux too): its GS-base check moved GS
under pxx's runtime, whose thread pointer is GS; skipped when GS is in use.

2026-12-30 (from Nodisx on ford): dhcpcd 10.5.2's BPF sockets ask for
SO_LOCK_FILTER and give up on ENOPROTOOPT (no lease). Now as Linux's: the
lock set and told back; locked, a filter is neither replaced (also not by
an attach whose copy slept meanwhile) nor taken off (EPERM, before ENOENT),
and the lock is not undone. NETLINK_BROADCAST_ERROR accepted. packettest.

2027-01-02: the "too big" list split: the ports session takes splice03/07,
vmsplice01/04, process_vm_readv/writev's checks, name_to_handle_at/
open_by_handle_at's checks, futex_cmp_requeue02, memfd_create01, unshare03,
statx03, mincore04, madvise02, prctl02/08 (and fadvise's s390x numbers,
sysinfo's loads, found on s390x); the kernel session the rest. Fixed:
inotify12, IN_EXCL_UNLINK was taken and ignored (a child written after its
unlink was told to such a watch; inotest). A read-only sysctl opened for
writing is EACCES at the open, root's too, as Linux's sysctl_perm (it was
EIO at the write or the close: mq_open01, fcntl35, keyctl02; sysctltest).
Not a fault: EPOLLEXCLUSIVE (epoll_wait16) wakes every waiter here; Linux's
contract is "one or more", so this is a herd, not a wrong answer; kept for
throughput later.
keyctl07: request_key with callout info and nothing to make the key (no
upcall here) leaves a negative key in the destination for 60 s, as Linux's
when /sbin/request-key fails: reading, finding and searching it ENOKEY,
KEYCTL_UPDATE instantiates it, add_key replaces it, /proc/keys shows N
(keystest).
keyctl22: KEYCTL_RESTRICT_KEYRING with no type and no restriction makes a
keyring reject every new link (link, add_key, move: EPERM; twice: EEXIST);
a restriction by a key type is EOPNOTSUPP (no asymmetric keys here); the
capability bit is told (keystest).
mseal01: mremap of a range with a sealed page inside (the region split in
three) was EFAULT before the seal was looked at; EPERM first, as Linux.
pkey_alloc, pkey_free, pkey_mprotect were ENOSYS: now as Linux on a CPU
without protection keys (ENOSPC; EINVAL; with key -1 an mprotect), so
LTP's pkey check skips (madvtest).
mmap18: MAP_GROWSDOWN was taken and ignored. A private anonymous region
made with it now grows down on a fault just below it, within RLIMIT_STACK
and not within 256 pages (stack_guard_gap) of a usable region below
(SIGSEGV then), as Linux's expand_downwards; shared or file-backed:
EOPNOTSUPP (maptest).
ptrace08, 10, 11: an attach to a child already in a group stop left it
stopped outside a ptrace-stop, so PEEKUSER/POKEUSER right after gave
ESRCH; it now enters a ptrace-stop before the attach returns, as Linux.
A debug address register set to a kernel address is EINVAL; root may
attach to init (as Linux), a thread of one's own process stays EPERM.
Hardware breakpoints themselves (DR7 enabling one) stay EIO: refused,
not taken (ptrace08's and 09's later steps).
mq_notify01, 03: SIGEV_THREAD was EINVAL. It now takes the C library's
32-byte cookie and netlink socket (sigev_signo), holds the socket while
registered and writes the cookie to it, last byte 1 on a message, 2 when
the registration goes (mq_notify(NULL), the close, a dead owner's
replaced), as Linux; a socket not netlink ENOTSOCK (mqtest, also glibc's
own SIGEV_THREAD running the function).
keyctl02: /proc/sys/kernel/keys/{maxkeys,maxbytes,root_maxkeys,root_maxbytes}
were read-only; they are root's sysctls now (0644, not below 0) and
hold, root's quota too (keystest).

2027-01-02, from the whole list on s390x (1022 pass, 58 fail; no panic).
Fixed, each with a line in misctest or splicetest (which pass on Linux too):
- vmsplice ignored SPLICE_F_NONBLOCK and waited until all was in the pipe: a
  program that reads it afterwards hung. Now what there is room for, as
  Linux (vmsplice01, 04)
- splice from an empty pipe to what takes no splice (an epoll, an eventfd, a
  directory) waited for ever: EINVAL at once; to an O_APPEND file EINVAL
  (splice03, 07)
- process_vm_readv, writev with lengths of ~0 copied on past both buffers:
  EINVAL (process_vm_readv01, writev01)
- madvise: locked pages are not dropped (MADV_DONTNEED, FREE, REMOVE: EINVAL);
  MADV_MERGEABLE and UNMERGEABLE EINVAL, as a Linux without KSM (madvise02)
- mlock and mlockall bring a private writable region's own pages in, not the
  zero page or the file's (a later first write still took a fault and memory)
- mincore tells of a file's pages in the page cache (only to who may write or
  owns the file). mincore04 still fails on tmpfs: a hole read through a
  private mapping takes no page here
- an open with O_TRUNC says when the truncation failed (a memfd sealed
  against shrinking EPERM, a disk's error): it was ignored (memfd_create01)
- name_to_handle_at, open_by_handle_at, statx, futex requeue, prctl's argument
  checks; PR_SET_TIMERSLACK 0 goes back to the creating thread's (prctl08);
  unshare(CLONE_FILES) past fs.nr_open EMFILE (unshare03)
- sysinfo's loads were always 0 (sysinfo01; it passed when the load was 0 too)
- s390x: POSIX_FADV_DONTNEED and NOREUSE are 6 and 7 there (posix_fadvise01, 03)
- waitpid gave EINTR when the signal that woke it was the exiting child's own:
  it looks once more first (clone301)
- children of a process that ignores SIGCHLD, or said SA_NOCLDWAIT, stayed
  zombies until it exited itself (a server that does so filled the process
  table): gone at once now, and a wait ends with ECHILD (getrusage03 waited
  for one for 400 s)
- clone's exit signal was always SIGCHLD; now the one asked for, or none;
  plain waits leave such children to __WCLONE and __WALL, as Linux (clone301)
- a file made set-gid and group-executable in a set-gid directory by one not
  of its group kept the bit: a program of that group for anyone who may write
  there. Now as Linux's mode_strip_sgid (creat09, openat04)
- O_NOATIME, noatime, nodiratime and strictatime did nothing: each read moved
  the access time by relatime's rule (open12, openat02)
- setpgid of a child in another session or by a session's leader EPERM, of one
  that has exec'ed EACCES, and for all threads (setpgid03)
- getdents of a directory removed while open ENOENT (getdents02); unlinkat's
  unknown flags EINVAL (unlinkat01); sysinfo's uptime in a time namespace
  (sysinfo03)

103 tests never ran on Rainyday: LTP wants the kernel's .config for them (and
says TBROK). KCONFIG_SKIP_CHECK=1 runs them. On x86-64, 2027-01-02: no panic,
no hang; what fails is not there (modules, acct, KEYCTL_DH_COMPUTE, MSG_COPY,
F_NOTIFY, LOOP_CHANGE_FD, PR_SET_TSC, msg_next_id, clone3's set_tid) and said so
by its errno.

Not a fault: kill11 timed out on x86-64 only, for its initramfs's busybox sh
ignores SIGQUIT, and the test's children inherit that.

The whole list on mips (24Kf, 256 MiB, 2027-01-02): 1552 run, no panic, 991
pass, 336 skipped. What only mips did wrong:
- socketcall took its arguments untranslated: a datagram socket was asked for
  as a stream one, accept4's flags and the options were others
- MAP_LOCKED was ignored (powerpc too), MAP_SHARED_VALIDATE let any flag
  through (powerpc too); shmat kept to pages, not to SHMLBA (256 KiB)
- a misaligned access where nothing is mapped: SIGBUS, Linux's is SIGSEGV
- TCGETA: ENOTTY (powerpc too)
And on every arch: nice counted in steps of 4 or 5 (-1 and -2 had the same
share of the CPU, nice05 passed by chance); each step tells now.
Left there: Linux has 128 signals on mips, here 64: signals 65 to 127 are
EINVAL (some 50 tests warn of it, rt_sigaction01 and 02, sighold02, ptrace05
fail). sync_file_range01 passes 64-bit numbers as one word: the test's fault.

The whole list on ppc64le and armv7 (2027-01-02): 1552 and 1549 run, no panic,
1084 and 1133 pass, 365 and 307 skipped. What they showed:
- 32-bit arm killed a program whose signal handler has no sa_restorer; the
  kernel's own return code is there now, at 0xFFFF0500 (rt_sigaction01,
  rt_sigprocmask01, rt_sigsuspend01)
- epoll_pwait2 took the padding after a 32-bit program's tv_nsec for part of
  it: EINVAL by chance (epoll_pwait03)
- the sched_* calls did not know a child that exited and is not waited for
  (every arch; sched_setscheduler04, by timing)
- arm: SIGBUS for a misaligned access where nothing is mapped (SIGSEGV)
getrlimit03 on ppc64le: Linux has no such call on 64 bits, here it answers.
The "slept for too long" failures under emulation are the emulation's: on
QEMU's simulated clock (-icount shift=3,sleep=off; nanosleep01, poll02,
futex_wait05 on mips) every sleep is 0.12 ms late at any length, and they pass.

Open: getrusage tells no memory use (ru_maxrss 0: getrusage03).
