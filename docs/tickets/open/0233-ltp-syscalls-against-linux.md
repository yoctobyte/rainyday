---
id: 0233
type: task
area: compat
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
- fcntl F_SETLKW deadlock detection, EDEADLK (fcntl17)
- leases: F_SETLEASE/F_GETLEASE, lease-break-time (fcntl23, 27, 33)
- O_ASYNC/F_SETSIG for pipes (fcntl31): SIGIO is sent for sockets only
- request_key's negative keys (keyctl07)
- inotify12 (an event told twice)
- NS_GET_USERNS from a child user namespace (ioctl_ns06): 0070, no real
  user namespaces (owner's decision)
- /proc/sys/net/ipv4/conf/lo/tag (clone09)
- tests TCONF here that pass on Linux: mostly a loop device and mkfs
  (access04, chmod06, chown04, creat06...): look at once the rest is done

## Next

Chunks 06-15 (lines 601-1552) on both kernels, then the next batch.
