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

## Open

High:
- gate H4 (design): a DRM driver can read, write and pin any memory of
  its clients (DRIHOST_ACCESS, USERPTR), and take any fence or dma-buf in
  their table (TAKEFD), not only what the call names.

Medium:
- fs: readlinkat copies ip->size bytes when ip->link holds fewer
  (hostile ext2 or FUSE): heap disclosure.
- fs: getdents' record padding is uninitialised kmalloc memory.
- fs: openat2 RESOLVE_NO_XDEV/NO_MAGICLINKS not checked on a final
  symlink's target; prefix check and open are two walks.
- fs: RESOLVE_IN_ROOT/BENEATH and a rename during a sleeping walk.
- fs: VT and keyboard ioctls need only an open console fd.
- net: TUNSETIFF from another namespace makes first-namespace devices.
- net: uevents sent from another namespace reach all, as uid 0.
- net: SYN cookies are checked without a recent overflow.
- net: recvfrom copies an unfilled source address after SHUT_RD.
- net: /proc/net/{tcp,udp,unix} show every namespace.
- net: orphan connections have no limit (remote, zero window).
- net: AF_UNIX: no unix_may_send; SCM_CREDENTIALS on peek and on streams.
- mm: mprotect and mremap drop a device region's cache bits (PCD/PWT).
- gate: I/O BARs and the ROM BAR trusted as the device reports them.
- gate: IOMMU domain ids wrap at 16 bits and are not reused.
- gate: irqs_off masks 32 MSI-X entries whatever the table's size.
- gate: a hot-plugged device counts as alone in its group.
- gate: VFIO_IOMMU_UNMAP_DMA's size is unbounded (a long walk).
- gate: console_mem takes sealed memfds and read-only userptr pages.

Low: get_robust_list and kcmp checks; pidfd_send_signal to a group;
a stream bind conflicts only with listeners; broadcast without
SO_BROADCAST; accept4 leaks a tcb when sock_new fails; RTM_NEWADDR reads
past a zero-length attribute (CAP_NET_ADMIN); vfio_bind takes chipset
functions (admin); screen_attach's ioremap use; rom_vfct's offsets.

Found sound: uaccess and the syscall entry, seccomp and BPF, ptrace
attach, mmap rules, the ELF loader, credentials, ext2 and FUSE parsing,
mounts and namespaces' capability checks, the /proc and /sys write
checks, System V IPC, IPv4/ARP/ICMP/UDP/TCP parsing, netlink, SCM_RIGHTS
and the collector, DMA pinning, config-space virtualisation, interrupt
remapping, the AML interpreter's bounds.
