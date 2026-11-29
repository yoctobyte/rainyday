# Second security audit, 2026-11-29 (ticket 0015)

A fresh read, done by four independent reviewers who did not see the
first audit or the tickets: syscalls and memory; filesystems, IPC and
namespaces; the network stack; the device gate and drivers. Each finding
marked critical or high was checked again in the code before it was fixed.

## Fixed

| Id | Severity | What | Commit | Test |
|----|----------|------|--------|------|
| net C1 | critical | TCP double free: a RST already queued on the loopback, handled at once, freed the connection under tcp_close (any local user) | 0e1d564 | tcpclosetest (panics the old kernel) |
| mm C2 | critical | /proc/pid/mem, ptrace or process_vm_* bound a setuid program's new image before its ids changed (exec sleeps in between) | d359f60 | none deterministic |
| gate C3 | critical | mprotect made a read-only file's DRM mapping or dma-buf writable: writes to any readable file's page cache | dd0cdf6 | dribuftest |
| fs H1 | high | cgroup.procs moved any process into a delegated cgroup (and cgroup.kill killed it); CLONE_INTO_CGROUP the same | e66b4de | cgrouptest |
| mm H1 | high | MSR_CSTAR never set: SYSCALL from 32-bit code entered ring 0 at 0 on AMD (double fault under TCG); signal handlers kept the 32-bit CS | 4d153c5 | syscall32test (KVM and TCG) |
| net H2 | high | AF_PACKET in another network namespace sent on the host's NIC | 302b15e | nstest |
| gate H2 | high | VFIO SET_IRQS INTx with count 0 used an unset descriptor number | 17e417f | vfiotest intx |
| gate H3 | high | /dev/fb0 writes past a too-small cached VRAM mapping | fd7cd0c | drmtest, wctest (no reproducer) |

## Mediums fixed

- fs readlinkat size: ad09fac
- fs getdents padding: ad09fac (misctest)
- fs VT ioctls: 8342d0b (vttest)
- net TUNSETIFF: 67acb5d (nstest)
- net uevents: 67acb5d
- net SYN cookies: 6e63b71
- net recvfrom address: ad09fac
- net /proc/net: 67acb5d (nstest)
- mm device cache bits: af09fc2 (wctest)
- gate I/O and ROM BARs: 69e7364
- gate domain ids: fc78c3b
- gate MSI-X masking: ad09fac
- gate UNMAP_DMA: ad09fac (vfiotest)

- fs openat2 through a plain symlink: the next commit (misctest); still open: the check and the open are two walks (a race)
- net orphan connections: 5df937b (256 at most, 120 s)
- net AF_UNIX unix_may_send and peek credentials: aa42574 (scmtest); stream credentials are still connect time's (low)
- gate hot-plugged device alone: a942fe5
- gate console_mem: 7953eb9 (dribuftest)
- fs openat2's two walks and the rename during a sleeping walk: the flags enforced in the open's own walk (this commit's successor)

## Open

High:
- gate H4 (design): a DRM driver can read, write and pin any memory of
  its clients (DRIHOST_ACCESS, USERPTR), and take any fence or dma-buf in
  their table (TAKEFD), not only what the call names.

Medium: none.

Low: all fixed (get_robust_list and kcmp 6b711fa; accept4's tcb and
netlink attribute lengths 5c51db8; SO_BROADCAST 496a14e; pidfd_send_signal
to a group 50af637; a stream bind's conflicts and SO_REUSEADDR d3dd212;
stream SCM_CREDENTIALS cd47c1d; the VFCT walk, screen_attach's ioremap,
vfio_bind of the chipset's functions: the commits after). The BAR console
mapping's reuse awaits ford's radeon (QEMU's tests use a memfd console).

Found sound: uaccess and the syscall entry, seccomp and BPF, ptrace
attach, mmap rules, the ELF loader, credentials, ext2 and FUSE parsing,
mounts and namespaces' capability checks, the /proc and /sys write
checks, System V IPC, IPv4/ARP/ICMP/UDP/TCP parsing, netlink, SCM_RIGHTS
and the collector, DMA pinning, config-space virtualisation, interrupt
remapping, the AML interpreter's bounds.
