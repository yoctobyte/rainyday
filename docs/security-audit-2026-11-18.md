# Security audit, 2026-11-18

The first serious security review of Rainyday, at commit ce614a9 (gcc
build). The threat model is the one in `docs/design.md`: unattended
network devices. So remote attackers come first, then local users who
want root, then sandboxed processes (seccomp, driver users, containers)
that want out. Hostile disk images and hostile devices count, but less.

**Method.** Five reviewers read the code in parallel, each with one area:
system calls and credentials; memory; filesystems; network; device gate
and drivers. Every finding below marked *confirmed* was checked in the
code by a second reader. Three were also reproduced on the gcc-built
kernel in QEMU, marked **reproduced**. The proof programs are small static
C files: unprivileged where it matters (`setuid(1000)` first).

**Tickets.** The fixes are tracked under the umbrella ticket 0015
(`tools/tickets.py tree 15`); driver isolation under 0016. The proofs
are in `tests/security/`.

**Short answer.** Today any local user can become root, in several
independent ways, and any user can panic the kernel. One spoofed packet
from the network can hang the whole machine. Most of the bugs come from
three missing disciplines (below), so fixing those fixes whole classes,
not one bug at a time.

## The three root causes

1. **No copy-in/copy-out discipline.** User pointers are checked against
   the process's regions (`uvm_range_ok`) and then used directly, for the
   whole call. Consequences:
   - strings and structs are read twice from user memory (the check and the
     use), so another thread changes them in between (C8, the `si_code`
     and recvmsg re-reads in Medium);
   - a kernel write into a read-only or vanished user page cannot fail with
     EFAULT; the process is killed mid-call (`arch/x86_64/cpu.c:211`),
     leaving locks, references and allocations behind;
   - SMAP can never be turned on.

   Fix: `copy_from_user`, `copy_to_user` and `strncpy_from_user` with an
   exception table, so a fault returns EFAULT. Every syscall copies its
   arguments into the kernel once.

2. **Object lifetimes across sleeps.** A syscall that sleeps drops the big
   lock. Pointers it holds without a reference (the `struct file` from
   `fd_get`, a socket, an inode, a `struct vma`) can be freed meanwhile by
   another thread (C2, H4, H7, the unix sendto case). Fix: `fd_get` takes a
   reference for the length of the call; anything else held across a sleep
   holds a reference or is looked up again afterwards.

3. **Range arithmetic done ad hoc.** Each memory syscall checks `addr`,
   `len` and `USER_TOP` its own way, and several forget the wrap-around
   (C4, C5, mincore, munmap, madvise). Fix: one helper,
   `user_range(addr, len, &end)`, used by all of them; page-table walkers
   stop at `USER_TOP` and at huge-page entries.

## Critical

| # | Finding | Where | Who | State |
|---|---|---|---|---|
| C1 | `mprotect` adds `PROT_WRITE` (or `PROT_EXEC`) to a `MAP_SHARED` mapping of a file opened read-only. Writes go to the page cache and back to disk: any user writes `/etc/passwd`, setuid binaries, files on read-only or noexec mounts, sealed memfds, `SHM_RDONLY` segments | `mm/vma.c:342` `uvm_protect`; checks only at `syscall.c:1073` | any local user → root | **reproduced**: uid 1000 rewrote a root-owned 0644 file |
| C2 | `fd_get` takes no reference. Thread A sleeps in `read`/`recv`/`accept`/`connect`/`tun_read`, thread B `close()`s the fd: the file, pipe or socket is freed under A. Also: `unix` datagram `sendto` blocked on a full peer keeps the peer pointer across the peer's close | `syscall.c:90`, `fs/file.c:222`, `net/socket.c:57`, `net/unix.c:469` | any local user → kernel heap use-after-free | confirmed |
| C3 | Frame reference counts are 16 bits and never saturate: map one page 65,536 times, the count wraps, one `munmap` frees a frame still mapped writable ~65,000 times | `mm/pmm.c:19`, `:74` | any local user → physical page reuse → root | confirmed |
| C4 | `brk` can grow the heap past `USER_TOP` into the kernel half (static binary, stack unmapped). Then `brk` back, `madvise`, `mprotect`, `mincore` operate on kernel page tables; the walkers treat 2 MiB direct-map entries as tables and free attacker-chosen frames | `syscall.c:1026`; `arch/x86_64/vm.c` walk/vm_next | any local user → root / panic | confirmed (exploitation plausible) |
| C5 | `mremap`'s `old + old_size > v->end` wraps: a huge `old_size` moves the page-table entries of the *following* regions (read-only shared file pages, sealed, device memory) into a writable shared region. `munmap` has the same unchecked `len` | `syscall.c:1257`, `:1298`, `:1183` | any local user → write any readable file | confirmed |
| C6 | **REMOTE.** A SYN with source = destination (the device's own IP, or 127.0.0.1, which is also accepted from the wire) to any listening port makes the connection talk to itself through the loopback queue; `loop_send` drains a queue it refills, interrupts off, big lock held. The whole machine hangs | `net/net.c:363`, `:159` `to_us`, `net/tcp.c:405` | anyone who can send one spoofed packet | **reproduced** (sent from a local raw socket: `sendto` never returned, the VM froze); the path from the wire is by reading |
| C7 | `mremap` grows a device region (`VMA_IO`) in place or moves it with its flags; faults past the device map physical page `off + N`: all of RAM, read-write | `syscall.c:1270`, `:1292`; `mm/uvm.c:22` | a user with `/dev/fb0` (0660: the video group, the X server) or a vfio group (not seccomp-confined) → root | confirmed |
| C8 | User strings measured twice: `memfd_create` copies `strlen(name)+1` into `char full[260]`, `xattr_name` copies an unbounded `strlen` into `name[256]`. A second thread moves the NUL between the check and the copy: kernel stack overflow with chosen bytes (no SMEP, no stack protector) | `syscall.c:2376`, `:3598` | any local user → root | confirmed |

| C9 | Found while fixing C8 (ticket 0020): `execve` measured argv and envp in one pass and copied them into a heap buffer of that size in a second, reading the program's memory again; a racing thread makes a string longer in between: kernel heap overflow. The exec path was read twice too (`kstrdup`) | `proc.c` `copy_strv`, `proc_execve` | any local user → root | **reproduced** on ce614a9+: `panic: kfree: corrupt block header` (user/stringtest.c, -smp 2) |

## High

| # | Finding | Where | Who | State |
|---|---|---|---|---|
| H1 | Kernel panics from user mode: (a) RFLAGS.NT set, then `syscall`: FMASK does not clear NT, `iretq` #GPs in ring 0; (b) non-canonical RIP from `rt_sigreturn`, or an ELF's `e_entry`; (c) non-canonical FS base from `arch_prctl(ARCH_SET_FS)` or `clone(CLONE_SETTLS)` (`wrmsr` faults, in the scheduler for clone) | `arch/x86_64/cpu.c:121`; `arch/x86_64/signal.c:132`; `elf.c:263`; `arch/x86_64/thread.c:77` | any local user → the device goes down | (a) **reproduced**: `panic: unhandled trap`; (b), (c) confirmed |
| H2 | **REMOTE.** TCP initial sequence numbers are an LCG plus ticks (seed `0x1234567`); a bad ACK leaves the half-open connection alive, so guesses are free. Spoofed connections from any address, 127.0.0.1 included. Also: RST accepted anywhere in a 1461-byte window, ACK field not checked for data, sequential ephemeral ports | `net/tcp.c:60`, `:159`, `:391-438` | remote | confirmed |
| H3 | **REMOTE.** Packets to 127/8 and from martian sources (our own address, 127/8, broadcast) are accepted from the wire: services bound to localhost are reachable from the LAN | `net/net.c:159`, `:529` | LAN | confirmed |
| H4 | **REMOTE (conditional).** A half-open connection whose listener was closed: its ACK calls `enqueue_accept` with a null listener (kernel fault in the receive path; panic if the CPU was idle) | `net/tcp.c:805`, `:444`, `:292` | remote, while a service restarts | confirmed |
| H5 | ptrace, `process_vm_*` and `pidfd_getfd` compare uids/gids only: no capability-subset or `dumpable` check (`pidfd_getfd` not even egid/sgid). A same-uid process with file capabilities (ping) or a setgid program can be attached or have its fds taken. `/proc/<pid>/mem` checks at read/write time and always allows "self": the mempodipper pattern | `procvm.c:12`, `:25`; `syscall.c:1888` | local → capabilities, setgid files | confirmed |
| H6 | FIFOs and device nodes opened don't hold their inode: `mkfifo; open; unlink; close` writes into a freed inode | `fs/pipe.c:214`, `:169`; `fs/file.c` `file_open_dev` | any local user → heap use-after-free | confirmed |
| H7 | `uvm_fault` keeps its `struct vma *` across `fs_page`, which sleeps on ext2 reads; another thread replaces the region with a shared writable one and the read-only file page is mapped writable | `mm/uvm.c:60` | local → write a file on an ext disk | plausible |
| H8 | Unix socket files: connect/sendto never check write permission on the socket inode; any user talks to root-only (0600) daemon sockets | `net/unix.c:202` | local | confirmed |
| H9 | `TIOCSPGRP` on a pty master takes any process group, no session check; then `^C` sends SIGINT (or SIGHUP on close) to it: any user signals any root daemon group, pid 1 included | `tty.c:803`, used at `:324` | local DoS | confirmed |
| H10 | Device gate: with an IOMMU but no interrupt remapping, any driver user (no `CAP_SYS_RAWIO` asked) can write the MSI-X table (inside the mmap'able BAR) or DMA to `0xFEExxxxx`: NMIs, INITs, any vector on any CPU. BAR addresses are taken from the device unchecked (a BAR on RAM: the owner maps kernel RAM, and `munmap` frees a kernel frame) | `dev/vfio.c:783`, `:679`, `:157`; `arch/x86_64/vtd.c:507` | driver process → kernel | confirmed |
| H11 | Hostile ext2/ext4 image: `inode_size` not a power of two (128-byte reads/writes past the block buffer); `blocks/inodes_per_group` beyond the bitmap (out-of-bounds bit writes); extent `entries`/`max` trusted (memmove past the inode's root); `ext_trunc` recursion with no depth bound; `icache_put` loops forever for ino ≥ 2^31; dirent `name_len` not checked against `rec_len` | `fs/ext2.c:2869`, `:948`, `:1016`, `:1136`, `:582`; `dir_walk` | whoever can make the kernel mount an image (root, or an automounter) | confirmed |
| H12 | `readlink("/proc/self/cwd")` with a cwd longer than 255 bytes: `fs_path` leaves the buffer unterminated, `sys_readlinkat` `strlen`s an uninitialised stack buffer and copies it out | `fs/ramfs.c:659`, `fs/procfs.c:471`, `syscall.c:2607` | any local user: kernel stack (pointers) | confirmed |

## Medium

- **Mid-syscall kill leaks state** (root cause 1): a kernel fault on a user
  buffer (read-only, or unmapped by another thread meanwhile) kills the
  process mid-call: kmalloc'd buffers, inode holds, half-updated objects
  stay. Unbounded leak by looping. `arch/x86_64/cpu.c:211`.
- **procfs:** a process can `chmod` its own `/proc/<pid>` and plant files
  there; they survive its exit and are chowned to the next process with
  that pid (`fs/procfs.c:1036`). `maps`, `cwd`, `exe` and fd links skip
  the ptrace check (ASLR of root daemons visible). `/proc/net/unix` prints
  kernel pointers, `/proc/net/tcp` and fd links the low 24 bits.
- **Symlink lookup** counts depth, not total links: k links per level cost
  k^8 steps under the big lock; a few symlinks in /tmp hang the system
  (`fs/ramfs.c:205`).
- **setgid directories:** a non-member creating a file there with mode
  02755 keeps S_ISGID (`cred.c:159`).
- **SYN flood:** 128 half-open connections of 128 KiB each, held ~181 s;
  no SYN cookies (`net/tcp.c:337`). **UDP port hijack:** ephemeral port
  choice ignores bound UDP sockets, delivery prefers the newest
  (`net/tcp.c:570`).
- **SCM_RIGHTS cycles** are never collected, and the in-flight list is
  unbounded (`net/socket.c:713`). **recvmsg** re-reads the user's iovec
  after sleeping (`net/socket.c:837`).
- **Setuid exec keeps `ADDR_NO_RANDOMIZE`** (`elf.c:257`; Linux clears
  `PER_CLEAR_ON_SETID`).
- **pidfd_send_signal to a group** checks only the pidfd's target, not each
  member (`syscall.c:1849`); `si_code` read twice in `rt_sigqueueinfo` and
  `pidfd_send_signal` (fake `SI_KERNEL`).
- **`F_ADD_SEALS`** succeeds while a writable shared mapping exists
  (`syscall.c:956`).
- **Page 0 can be mapped** (`MAP_FIXED`, or an ELF segment at 0): with no
  SMEP/SMAP, any kernel null dereference becomes attacker data or code.
- **`mincore`** has no `USER_TOP` or wrap check (`syscall.c:1212`);
  **`MAP_FIXED_NOREPLACE`** can loop over 2^35 pages under the big lock
  (`mm/uvm.c:340`).
- **SysV semaphores:** a sleeper's `seq` check wraps after 16,383
  remove/create cycles and writes `zcnt`/`ncnt` into freed memory
  (`ipc.c:636`).
- **Device gate:** the owner can clear the Command register's INTx-disable
  bit and storm a shared line (`dev/vfio.c:651`); devices behind PCIe-to-PCI
  bridges or without ACS are gated as if isolated (`arch/x86_64/vtd.c:256`);
  bridge headers and PM/FLR bits pass through (`dev/vfio.c:612`).
- **VT_SETMODE** stores a bare pid for the release signal: after the owner
  exits and the pid is reused, `VT_ACTIVATE` sends SIGKILL to the new
  process (`tty.c:672`).
- **No IST stacks** for NMI, #DF, #MC: an NMI in the instant after
  `syscall` runs on the user's stack pointer (`arch/x86_64/cpu.c:95`).

## Low

- **ARP:** learned from any packet, any sender, off-subnet included.
- **ICMP:** broadcast echo answered (smurf amplifier); a global IP ID.
- **Ping sockets:** they send any ICMP type without `CAP_NET_RAW`.
- **TCP:** a peer MSS of 0 stalls the connection.
- **Unix socket names:** `put_name` reads 1 byte past for a 108-byte path.
- **Netlink:** `IFLA_IFNAME` is used unterminated.
- **Virtio-net and e1000:** used lengths and ids from the device are not bounded (matters with an untrusted hypervisor).
- **Interfaces:** `TIOCSCTTY` steals another session's controlling tty; pty slaves are 0620 with the opener's group.
- **No protected links:** no `protected_hardlinks` or `protected_symlinks`.
- **`faccessat`:** keeps the effective capabilities, so `access()` in a setuid-root program always succeeds.
- **`utimensat`:** ignores `AT_SYMLINK_NOFOLLOW`.
- **`chdir`:** does not check search permission.
- **procfs fd/ns link inodes:** they come from a pool of 16 that is reused under open `O_PATH` descriptors.
- **`uvm_access`:** with `force` it maps `PROT_NONE` pages user-readable; it calls `P2V` on device memory (panic via `/proc/pid/mem` on a BAR).
- **`kmalloc(n)`:** `n + header` can wrap (no caller found that reaches it).
- **`mq_timedsend`:** leaks its message when killed mid-copy.
- **Loop devices:** `lo_file_name` is printed unterminated.
- **uinput:** a null `u->dev` after a failed re-create (root only).
- **Driver processes:** all `usbhid.N` instances share one uid; the documented mount namespace for driver processes is never made (moot: seccomp blocks `open`); hub descriptor over-read and a `size == 0` HID shift (inside the confined process).

## Checked and found sound

These held up, and are worth keeping as they are:
- the classic BPF checker and interpreter (seccomp and socket filters);
- seccomp ordering and syscall-number aliasing (no x32, no `int 0x80`);
- the signal frame's RFLAGS/CS/SS and FPU sanitising;
- the ptrace register checks;
- the setuid, setgid and capability transition rules, and `prlimit`;
- the `setns`/`unshare`, `mount` and `chroot` capability checks;
- DAC, ACLs, sticky directories, and renaming a directory into itself;
- `..` at chroot and namespace roots, openat2 RESOLVE_BENEATH and IN_ROOT;
- nodev, nosuid and noexec at exec and open (but see C1 for mprotect);
- the TLB shootdown batching of fa9d133;
- frames zeroed on allocation, and COW in fault and fork (apart from C3);
- IPv4, UDP and TCP header bounds; fragments and IP options dropped;
- frame padding and netlink replies zeroed;
- `CAP_NET_RAW`/`CAP_NET_ADMIN`/bind checks;
- the SCM_RIGHTS cmsg walk and limits;
- vfio's config-space clamps, DMA pinning until the IOMMU unmap, and release ordering;
- VT-d IRTEs;
- evdev/uinput/fb index checks;
- the tty edit buffer (no `TIOCSTI`);
- the device node modes;
- `confine.c`'s drop order and filter.

## Not covered

ACPI's AML interpreter (firmware is trusted), `ahci.c`, the xHCI/EHCI
schedule parsing in `drivers/lib`, `fs/event.c`, sysfs beyond its writable
files, and the ESP32-S3/no-MMU code (`mm/nommu*`, `arch/xtensa`). On
ROM-in-place builds, mapped initramfs pages show the bytes after each file.

## Hardening that is missing (not bugs)

- **SMEP:** one CR4 bit, independent of the rest; turn it on now.
- **SMAP:** needs root cause 1 fixed first.
- **`mmap_min_addr`.**
- **Stack protector:** `-fstack-protector-strong` in the gcc build, and in pxx when it has one.
- **Kernel pointers:** hidden from procfs.
- **IST stacks.**
- **Network:** a martian filter, RFC 6528 sequence numbers, RFC 5961 RST/ACK checks, random ephemeral ports.
- **Limits:** on mappings per process and on unix descriptors in flight.

## Suggested order

1. C1, C3, C5, C7 and C8, C4: small, local root today. C6, H3, H1: one
   packet or one instruction takes the device down.
2. Root cause 2 (`fd_get` references; C2, H6, H7), then root cause 1
   (copy helpers with EFAULT), which also allows SMAP.
3. The network: H2, H4, the SYN flood, then the Medium list.
4. The rest by area; each fix comes with a test in `user/` that runs on
   Linux and on both kernels, as every feature does.
