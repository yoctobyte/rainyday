# How Rainyday works

A guided tour of the system as it is (December 2026), for someone who wants
to read the code. Each part names the files to open next. The *why* behind
the shape is in `docs/design.md` and `docs/userland-drivers.md`; this is the
*how*.

Contents:

1. [The big picture](#1-the-big-picture)
2. [One tree, two compilers, units and profiles](#2-one-tree-two-compilers-units-and-profiles)
3. [Boot: from the loader to `/init`](#3-boot-from-the-loader-to-init)
4. [Memory](#4-memory)
5. [Processes, the scheduler and the big lock](#5-processes-the-scheduler-and-the-big-lock)
6. [System calls, traps and signals](#6-system-calls-traps-and-signals)
7. [Files: the VFS and the filesystems](#7-files-the-vfs-and-the-filesystems)
8. [Disks](#8-disks)
9. [Terminals and the console](#9-terminals-and-the-console)
10. [Networking](#10-networking)
11. [Devices, interrupts and ACPI](#11-devices-interrupts-and-acpi)
12. [Drivers outside the kernel](#12-drivers-outside-the-kernel)
13. [The system around the kernel](#13-the-system-around-the-kernel)
14. [How it is tested](#14-how-it-is-tested)
15. [Limits today](#15-limits-today)

---

## 1. The big picture

Rainyday is a small Unix-like kernel in C that speaks the **Linux system call
ABI**, so ordinary Linux programs run on it unchanged: busybox, Alpine
Linux's musl userland and package manager, dropbear's ssh server, and pxx,
which compiles itself on Rainyday byte for byte as it does on Linux.

Three ideas shape it:

- **It is built by pxx.** The kernel, the drivers and the userland are
  compiled and linked by [pxx](https://github.com/yoctobyte/pxx), a
  self-hosting compiler. gcc is kept as the reference: every C file builds
  with both, and both kernels pass the same tests. When Rainyday needs
  something pxx cannot do yet, pxx is changed; Rainyday carries no
  workarounds.
- **Monolithic for programs, a microkernel for drivers.** Processes,
  memory, files, sockets and TCP/IP are in the kernel, where a system call
  is one call. Drivers that are not needed to boot (USB, extra network
  cards, GPUs) run as ordinary processes, behind the IOMMU where there is
  one. Section 12.
- **One tree for very different machines.** An x86-64 PC today; a
  microcontroller (the ESP32-S3, no MMU) is the other end the code is kept
  portable for. Subsystems are whole files switched on or off per machine.

About 88,000 lines in `kernel/` and 9,000 in `drivers/`, plus about
10,000 in `drivers/gpu` that seat Linux's and FreeBSD's code in a process.

```
   programs (busybox, Alpine, dropbear, pxx)      driver processes (usbhid,
   ─────────────── Linux system calls ───────────  rumpnic, rumpusb, drmhost)
   ┌───────────────────────────────────────────────────┐   │ VFIO, uinput,
   │ processes  memory  VFS + ext4/tmpfs/proc   tty    │◄──┘ tun/tap, NBD,
   │                                                   │     dri-host, usbfs
   │ sockets  TCP/IPv4  netlink  pipes  futex  epoll   │
   │ boot disk + NIC drivers   ACPI   IOMMU   gate     │
   └───────────────────────────────────────────────────┘
                     x86-64 hardware (or QEMU)
```

## 2. One tree, two compilers, units and profiles

Start with `kernel/Makefile` and `kernel/config/`.

- `TOOLCHAIN=pxx` (the default) or `TOOLCHAIN=gcc`. With pxx, every `.c`
  and `.S` file is compiled by `pxx --emit-obj --freestanding`, and pxx
  links the kernel itself (`--link --image-base --load-offset`, no linker
  script; `boot.S` is first so the Multiboot header leads the image). With
  gcc, the usual `-mcmodel=kernel -mno-red-zone` flags and
  `arch/x86_64/gnu.ld`. Output goes to `kernel/build/<toolchain>`.
- **Units.** An optional subsystem is one or more whole files, picked by
  `$(call unit,NAME,files)` in the Makefile. A **profile**
  (`config/pc.mk`, `config/microvm.mk`) says which units are on; the build
  turns it into `build/.../include/config.h`. A unit's header declares its
  functions when the unit is on and gives `static inline` stubs when it
  is off, so callers never need `#ifdef` (`dev/fb.h` is a short example).
  `make check-units` refuses a `#if CONFIG_` inside a `.c` file.
- **The arch boundary.** Portable code includes `asm/<name>.h`, which each
  arch provides in `arch/<arch>/include/asm/`. Only `arch/x86_64/` exists
  so far; the portable files are also compiled with Espressif's gcc for
  the ESP32-S3 to keep them 32-bit clean (ticket 0004).
- The kernel has its own `include/stdint.h`, the same on every arch, so
  `%llu` is always right for 64-bit values in `kprintf`.

## 3. Boot: from the loader to `/init`

Files: `arch/x86_64/boot.S`, `main.c`, `arch/x86_64/multiboot.c`, `arch/x86_64/setup.c`.

**Entry.** One image answers three loaders: Multiboot 1, Multiboot 2 (GRUB;
it can also ask for a 32 bpp framebuffer) and PVH (QEMU's `-kernel`,
Firecracker), found by the magic number in `%eax`. `start32` builds the
first page tables with 2 MiB pages: a direct map of physical 0-4 GiB at
`0xFFFF800000000000`, an identity map for the switch, and the kernel image
at `0xFFFFFFFF80000000`. It turns on PAE, long mode and paging, jumps to the
higher half and calls `kmain(info, magic)`. The image is relocatable: a
Multiboot2 loader may put it anywhere from 1 MiB (ticket 0074).

The boot CPU's stack is 64 KiB in `.bss`, deliberately placed *below* the
page tables. `kmain` paints it first; when `/init` starts the kernel prints
how much was used ("boot stack: 12 of 64 KiB used") and panics plainly if
the lowest 4 KiB were ever reached. (An overflow into the page tables under
VirtualBox's larger ACPI tables is why.)

**`kmain`, in order** (`main.c`):

1. the serial console and the ttys;
2. `boot_read`: the loader's memory map, command line, modules (the
   initramfs), framebuffer and ACPI root pointer, copied out of the
   loader's memory before anything is allocated;
3. the CPU: GDT, TSS, IDT, NX, the `syscall` MSRs; the screen console;
4. the **big kernel lock** is taken (section 5);
5. the frame allocator, then the kernel's own page tables (the identity
   map dropped);
6. the command line: `root=`, `init=`, `ro`, `vfio-pci.ids=`,
   `ip=ADDRESS::GATEWAY:NETMASK::DEVICE:off` (without it no interface has an address),
   `intel_iommu=`, `acpi=noaml`, `pci=off`, `panic=`, `reboot=` and a few more; words with a dot
   (`rainyday.run=`) are left for userland, as Linux does;
7. the initramfs (a `newc` cpio) is unpacked into the root filesystem and
   its pages freed; `/dev`, `/proc`, `/tmp` are set up;
8. the clock (TSC, calibrated against the hypervisor, the PIT or CPUID),
   the random pool;
9. interrupts: ACPI's tables (MADT, FADT, DMAR), the local and I/O APICs,
   the timer, the keyboard, the FPU, then the **other CPUs** (a real-mode
   trampoline at 0x7000; each AP takes the big lock and enters the
   scheduler);
10. VT-d interrupt remapping, then the ACPI namespace (AML);
11. disks (virtio, AHCI, NVMe), the IOMMU and the device gate, loop and
    nbd, partitions; the root filesystem if `root=` was given;
12. the network, sysfs;
13. `/init` (or `/sbin/init` and friends from a disk root) is exec'd as
    pid 1, and the boot CPU becomes a scheduler loop like the others.

## 4. Memory

Files: `arch/x86_64/include/asm/layout.h`, `mm/`, `arch/x86_64/vm.c`.

**Layout.**

| region | where |
|---|---|
| user space | `0` to `0x0000800000000000` (stack top `0x7FFFFFFFF000`, 8 MiB) |
| direct map of physical memory (4 GiB from boot, grown over all RAM) | `0xFFFF800000000000` (`P2V`/`V2P`) |
| vmalloc area | `0xFFFFC00000000000`, 512 GiB |
| device mappings (`ioremap` above 4 GiB) | `0xFFFFC08000000000`, 512 GiB |
| the kernel image | `0xFFFFFFFF80100000` |

**Physical frames** (`mm/pmm.c`): a free list threaded through the free
frames themselves, a reference count per frame (copy-on-write and the
page cache share frames), a pin count (pages a device may DMA into stay
put across fork and copy-on-write: ticket 0056), and a bitmap of which
frames are RAM, so a framebuffer mapped into a process is never "freed".
Contiguous runs (DMA rings, 2 MiB huge pages) come from a linear scan.
RAM past 4 GiB is used too; it is handed out after the memory below, so
what drivers take at boot stays reachable by devices limited to 32 bits.

**Kernel allocators.** `kmalloc` (`mm/kmalloc.c`): power-of-two classes
from 32 to 2048 bytes carved from whole frames; anything bigger goes to
`kpages_alloc` (`mm/vmalloc.c`), page by page in the vmalloc area, each
block followed by an unmapped guard page so an overrun faults at once.

**Page tables** are private to the MMU unit and the arch (`mm/vm.h`,
`vm.c`): every process has its own PML4 whose upper half is the kernel's.
User pages are 4 KiB. A change to a mapping other CPUs may have cached is
followed by a TLB shootdown IPI, sent only to CPUs running that address
space.

**A process's memory** (`mm/vma.c`, `mm/uvm.c`) is a list of regions
(`struct vma`: range, protection, shared or private, backing file and
offset), also kept in an AVL tree by start address (ticket 0045). Nothing is mapped until touched: the page fault handler
(`uvm_fault`) maps

- a zero page for anonymous memory,
- the page cache's own frame for a file (read-only if the mapping is
  private, so a write makes a private copy),
- a device's page uncached or write-combining (`VMA_IO`, framebuffers,
  VRAM; PAT set as Linux sets it),
- or a copy for a write to a copy-on-write page (none if it is the last
  reference).

`fork` shares every frame and write-protects private writable pages on
both sides. Anonymous `MAP_SHARED` memory and SysV shared memory are
backed by an anonymous RAM file, so they are just shared file mappings.
Programs (PIE included) and the dynamic linker are placed with ASLR.

Memory management is two units with one interface (the `uvm_*` calls,
ticket 0005): `mm/uvm.c` with paging (the PC profiles), `mm/nommu.c`
without (the ESP32-S3: flat memory, no fork, `vfork` and `CLONE_VM`
share memory, every address a bus address). The no-MMU build checks user
pointers against the process's own regions, but the S3 port sets up no
hardware memory protection: a process can store into kernel memory
directly. Isolation there is not a promise.

## 5. Processes, the scheduler and the big lock

Files: `proc.h`, `proc.c`, `arch/x86_64/smp.c`, `ns.c`.

**A process** is a `struct proc` in a fixed table whose size the profile
sets (4096 on the PC, 8 on the ESP32-S3); a pid hash and a run queue keep
common paths off the table (ticket 0043). A thread is a
`struct proc` that shares its parts: the address space (`struct mm`), the
descriptor table (`struct fdtable`, grown as needed) and the signal actions
(`struct sighand`) are separate, reference-counted objects, so `clone`'s
flags just decide which are shared and which copied, as on Linux. pid is
the thread id, tgid the process id. Each has a 16 KiB kernel stack.

**PID namespaces** are a translation layer: inside the kernel every pid is
global; at the system call boundary it is translated to and from the
caller's namespace (`pid_vnr`, `ns.c`). When a namespace's init dies, the
rest of it is killed. Mount, UTS, IPC, user, network and cgroup
namespaces exist too (`ns.c`); user namespaces are made by the privileged
only and map ids one to one. cgroup v2 (`cgroup.c`) is what systemd needs
to track and stop its units: the hierarchy, the pids controller, a limit on CPU time (`cpu.max`), the memory
controller (`memcg.c`: each page counted in its cgroup, a limit enforced by
giving back that cgroup's cache and then killing in it alone), and device
rules as the small eBPF programs container runtimes load (`bpfdev.c`).

**Containers**: podman and Docker run, with their layers on overlayfs
(`fs/overlay.c`) and their networks on veth pairs, bridges and NAT
(`tools/netnscheck-guest.sh`, `tools/dockercheck-guest.sh`).

**The scheduler** (`scheduler()` in `proc.c`) is one loop per CPU over a
queue of runnable threads: real-time (`SCHED_FIFO`/`SCHED_RR`) ones first
by priority, then round robin, with `nice` skipping turns or lengthening
slices and CPU affinity honoured. Kernel threads (`kthread_create`) are
`struct proc`s with no user mode, scheduled the same way. Time slices are counted in ticks of the 100 Hz
timer; ticks follow the TSC, so a CPU that halted catches up instead of
losing time. An idle CPU halts and is woken by an IPI when work appears.

**One big kernel lock.** The kernel runs with interrupts off and is not
preemptible. A CPU takes the lock when it enters the kernel (a system call,
an interrupt from user mode) and drops it on the way back out or when it
goes idle. So several CPUs run user code in parallel, and one at a time
runs kernel code. That is simple and correct; it is also the main thing
standing between Rainyday and scaling (section 15). IPIs for TLB shootdown
are handled without the lock.

**Sleeping** is xv6-style: a process sleeps on a channel (any address) and
`wakeup(chan)` makes every sleeper on it runnable. A signal wakes a sleeper
too; the system call then returns `EINTR` (or restarts).

**exec** (`do_exec`) reads `#!` scripts and ELF (static or dynamic, with
the interpreter loaded at the top of the mmap area), builds the new
address space beside the old one and only commits when it succeeded, kills
the other threads, closes close-on-exec descriptors and resets handled
signals. **exit** hands orphans to a subreaper or the namespace's init;
pid 1 exiting powers the machine off.

## 6. System calls, traps and signals

Files: `arch/x86_64/entry.S`, `syscall.c`, `arch/x86_64/cpu.c`,
`signal.c`.

**Entry.** `syscall` lands in a per-CPU stub that switches to the kernel
stack and builds a full trap frame, the same shape an interrupt builds.
`syscall_dispatch` takes the big lock, lets a tracer (ptrace) and seccomp
see the call first, and `dispatch()` is one large `switch` over about 300
Linux system call numbers. An unknown one returns `ENOSYS` and is printed
once. The way back is always `iretq`, through `user_return`, which is
where pending signals are delivered and a reschedule happens.

**User pointers** go through `copy_from_user`, `copy_to_user` and
`strncpy_from_user` (`uaccess.h`, ticket 0024): a system call copies its
arguments in once and its results out once, a page that is not there yet
is faulted in by the same handler programs use, and a bad pointer is
`EFAULT`, never a kill. SMEP and SMAP keep the kernel from running or
reading user pages by accident.

**Traps** (`trap()` in `cpu.c`): device interrupts go to `irq_handle` or
`msi_handle`; a user page fault to `uvm_fault`; any other fault in user
mode becomes the signal Linux would send (SIGSEGV, SIGFPE, SIGILL,
SIGTRAP, SIGBUS) with its siginfo.

**Signals** are 64-bit pending and blocked masks per thread, one siginfo
per standard signal; real-time signals queue, each with its own value. Before returning to user mode the kernel builds Linux's
`rt_sigframe` (with the FPU state) on the user or alternate stack;
`rt_sigreturn` restores it. `SA_RESTART` restarts the calls that block on
I/O. ptrace covers what gdb and strace use: stops on signals, system calls
and events, single steps, register access.

**The rest of the Linux toolbox**, each in its own file: futexes (with PI
and `futex_waitv`), eventfd, timerfd, signalfd and epoll (`fs/event.c`),
pidfd, POSIX message queues, SysV IPC, inotify, POSIX and OFD locks and
`flock`, capabilities and file capabilities (`cred.c`), seccomp with
classic BPF filters and user notification (`seccomp.c`, sharing `bpf.c`
with packet sockets), Landlock (`landlock.c`) and keyrings (`keys.c`).

**NT processes** (`rulsw.c`, the unit `CONFIG_RULSW`; tickets 0083,
0084, research). A Windows PE program is recognised at exec; its NT
system calls are not served by the kernel but forwarded as messages over
`/dev/rulsw` to NOT (nilOT: OT, "old technology", is our name for the NT interface), a userland server in `not/`
that holds handles, the registry and its own window manager, with
display backends as helper processes (`not-x11`, `not-ppm`). ReactOS's
console programs run this way.

## 7. Files: the VFS and the filesystems

Files: `fs.h`, `fs/ramfs.c` (the VFS core lives here), `fs/file.c`,
`fs/mount.c`, `fs/ext2.c`, `fs/procfs.c`, `fs/sysfs.c`.

**Inodes.** One `struct inode` serves every filesystem. A regular file's
data is an array of physical frames: for a RAM filesystem that *is* the
file, for a disk filesystem it is the page cache. A directory is a list of
`(name, inode)` entries and a parent pointer. A disk filesystem adds an
`ops` table; a generated file (`/proc`) a function that produces its text
on read; a generated directory a lookup function.

**Path lookup** (`walk()` in `fs/ramfs.c`) checks search permission at
each step (POSIX ACLs included, `fs/acl.c`), steps across mounts in both
directions, stops `..` at the process's root (chroot, pivot_root) and
follows up to 8 symbolic links.

**Mounts** (`fs/mount.c`) are a list of `struct mount` (where, what, flags,
namespace). A mount namespace is a copy of its parent's list. Bind mounts,
`MS_MOVE`, remount, `pivot_root` and Linux's newer mount API (`fsopen`,
`fsmount`, `open_tree`, `move_mount`, `mount_setattr`, `statmount`,
`listmount`) are there, and propagation as Linux's shared subtrees
(shared, slave, private, unbindable; ticket 0078).

**Filesystems:**

- **rootfs, ramfs, tmpfs, devtmpfs, devpts, mqueue**: RAM filesystems,
  each mount its own instance. The initramfs is unpacked into rootfs.
- **ext2, ext3, ext4**, read and write (`fs/ext2.c`): extents (new files
  get them), 64-bit group descriptors, flex_bg, metadata checksums. The
  journal is not replayed or written: writes go in place, as ext2's do,
  and a filesystem whose journal needs recovery mounts read-only. Several
  ext filesystems can be mounted at once. Alpine runs from one, and
  `rainyday-install` puts a system on one.
- **fuse** (`fs/fuse.c`, `/dev/fuse`): a filesystem served by a process,
  with Linux's FUSE protocol (7.31; servers down to 7.12), so libfuse 2
  and 3 programs run unchanged: Alpine's `fuse2fs` (ext2/3/4) and
  `ntfs-3g` are tested (`tools/fuse-alpine.sh`, `tools/disktest.sh
  FUSE=1`). A request waits until the server answers; only SIGKILL, or
  the server's exit (`ENOTCONN`), ends the wait. Reads are cached while a
  file is open; writes go through to the server. `umount` sends DESTROY
  and waits, so the server has written its filesystem out when it
  returns. A filesystem parsing an untrusted image this way can at worst
  crash its own process (ticket 0057).
  The cost, 16 MiB with `dd bs=64k` on one CPU under KVM, the same ext4
  image through `fuse2fs` and through the kernel's ext4 on a loop device:
  write 22 against 135 MB/s; read after a fresh mount 71 against 840 MB/s;
  read again 53 MB/s (the cache goes at close) against 2.6 GB/s. Most of
  it is fuse2fs's own: on Linux (bare metal) the same binary does 64-75
  MB/s writing and 49 MB/s reading cold. Its writes here go through the
  root ext2's file writes (26 MB/s), which bound them.
- **proc** and **sys**: generated, with Linux's layout where programs look
  (`/proc/<pid>/...`, `/proc/self`, `/proc/interrupts`, `/proc/mounts`;
  `/sys/class/net`, `/sys/bus/pci/devices/...`, `driver_override`).
- **cgroup2** (`/sys/fs/cgroup`, section 5) and **autofs** (`fs/autofs.c`,
  systemd's automount units).

## 8. Disks

Files: `dev/blk.c`, `dev/bcache.c`, `dev/blkdev.c`, the drivers.

A disk is a `struct blkdev` with a read/write callback; partitions (MBR,
including logical ones, and GPT) are block devices with an offset into
their disk (`vda1`, `sda2`, `nvme0n1p1`, `loop0p1`). The **block cache**
(`dev/bcache.c`, an eighth of RAM) is write-back: dirty blocks stay until
`sync`, unmount, power off or eviction, and are written in runs of up to
64 KiB; reads ahead sequentially. `/dev/sdX` and friends read and write
through it, so `dd` and the filesystem see the same data. `sync` and
`fsync` also flush each disk written to since its last flush (its
`flush` callback: FLUSH CACHE EXT on SATA, Flush on NVMe when the drive
has a volatile write cache, `VIRTIO_BLK_T_FLUSH`), so what a disk said
it wrote is on its medium.

Drivers in the kernel, because the root filesystem needs them: virtio-blk,
AHCI (SATA) and NVMe, each one request at a time per disk, sleeping on the
device's interrupt (polling before the first process runs). AHCI leaves
a large write or a read ahead in flight while the caller goes on (a
failed write is reported by the next flush). Each takes a disk hot-added
and lets it go at an eject, even while mounted. Loop devices
(`losetup`, including `LOOP_CONFIGURE`) and **network block devices**
(`/dev/nbdN` served over an AF_UNIX socket) complete the set; NBD is how a
driver process (USB storage) offers a disk to the kernel.

## 9. Terminals and the console

Files: `tty.c`, `fs/pipe.c`, `arch/x86_64/serial.c`, `screen.c`, `kbd.c`,
`dev/fb.c`, `dev/input.c`, `dev/uinput.c`, `kprintf.c`.

One line discipline serves the console and the pseudo-terminals: canonical
editing, echo, the usual input and output translations, `^C`/`^\`/`^Z` to
the foreground process group, SIGTTIN for background reads, window sizes
with SIGWINCH. `/dev/ptmx` hands out up to 32 pty pairs, their slaves in
devpts (ssh sessions, `script`). Pipes are 16 KiB rings.

**The console** writes to the serial line (COM1, 115200) and to the
screen at once. The screen is the loader's framebuffer (16/24/32 bpp, a
small built-in font, scaled for large screens) or the EGA text screen, with
UTF-8 and VT100 escape handling. The PS/2 keyboard and mouse feed the
console and evdev. `/dev/fb0` gives the framebuffer to programs (mmap,
Linux's fbdev ioctls), and the console stops drawing while one owns it.
Once a display driver process serves the card, the console and `/dev/fb0`
move onto that driver's console buffer (section 12).

There are twelve consoles (`/dev/tty1` to `/dev/tty12`, `chvt`, Alt+Fn);
the screen and each serial port are endpoints that show one of them, and
a display server holds its console with Linux's `KDSETMODE` and
`VT_SETMODE` (`docs/live.md`).
`/dev/input/eventN` (evdev) and `/dev/uinput` are Linux's; a USB driver
process creates its keyboards and mice through uinput (section 12).

Kernel messages go to the console and to a 64 KiB ring that `dmesg`
reads.

## 10. Networking

Files: `net/net.h`, `net/net.c`, `net/tcp.c`, `net/socket.c`,
`net/unix.c`, `net/netlink.c`, `net/packet.c`, `net/tun.c`, the drivers.

**Interfaces.** A `struct netdev` (up to 32) has a name, MAC, addresses (`net/addr4.c`),
carrier and counters, and two driver hooks: send a frame, and optionally
change the MAC. Received frames are handled in the interrupt. Loopback is
a queue in `net.c`. In-kernel drivers: virtio-net, and Intel's e1000
family (`net/e1000.c`: 8254x, 82574L, the 82579/I217-I219 built into
chipsets, and the igb parts 82576, I210, I211, I350).

**The stack**: Ethernet, ARP, IPv4 and IPv6 (`net/ipv6.c`), ICMP, UDP, and
TCP (`net/tcp.c`, RFC 793 with a retransmission timer from the measured
round trip, fast retransmit, zero-window probes, window scaling and Reno's
congestion control; no SACK). Routing goes by tables and rules
(`net/fib.c`). Network namespaces each have their own interfaces, joined by
veth pairs and bridges. nftables (`net/nft.c`, the unit `CONFIG_NFTABLES`)
is a packet filter for both, with a small connection tracker, and NAT for
IPv4; iptables' nft variant works on it.

**Sockets:** AF_INET (stream, datagram, raw, and ping sockets), AF_UNIX
(stream, datagram, seqpacket; descriptor passing with `SCM_RIGHTS`;
abstract names), AF_PACKET (raw frames with BPF filters, which DHCP
clients use), and AF_NETLINK route sockets: enough rtnetlink (links,
addresses, routes) for busybox and iproute2's `ip` to configure
interfaces, alongside the old `ifconfig`/`route` ioctls.

**`/dev/net/tun`**: TUN and TAP interfaces a process creates and feeds,
with `TUNSETCARRIER` for link state and a settable MAC. That is the way
back into the kernel for a network driver process (section 12).

**DHCP and the rest are userland**: busybox's `udhcpc` through `ifup`, as
on Alpine. The kernel's only fixed defaults are QEMU user-network
addresses on `eth0`, which DHCP replaces.

## 11. Devices, interrupts and ACPI

Files: `dev/pci.c`, `arch/x86_64/irq.c`, `apic.c`, `acpi/`,
`arch/x86_64/vtd.c`.

**PCI.** Every function is found once at boot into a table. A driver asks
for its device by ID or class, claims it, maps its BARs with `ioremap`
(uncached) and asks `pci_irq` for an interrupt: MSI if the device has it
(one vector of its own, no routing needed), else the legacy line as ACPI's
`_PRT` routes it, else the line register.

**Interrupts.** The I/O APIC carries the ISA lines (timer, keyboard,
serial, ACPI's SCI) and PCI lines, which are level-triggered and shared:
every handler on a line runs and asks its own device. MSI vectors are
64-127. `/proc/interrupts` counts them per CPU.

**ACPI.** The tables (MADT for the CPUs and APICs, FADT, DMAR) are read
directly. The AML interpreter (`acpi/aml.c`, written from the ACPI 6.5
specification, also built as a host tool for testing) runs the firmware's
code for what the kernel needs from it: device `_STA`/`_INI`, PCI interrupt
routing, the embedded controller, GPE events, the power button (it becomes
KEY_POWER on an input device, for userland to act on: on the live image
busybox `acpid` runs `/etc/acpi/PWRF/00000080`, a `poweroff`), and the
`\_S5` sleep state for power off, batteries and the AC adapter
(`/sys/class/power_supply`), and hotplug notifications.

**Sleep.** Suspend to RAM (S3, `/sys/power/state mem`) and hibernation
(S4, `disk`: a compressed image written to the disk `resume=` names,
read back by the next boot), with several CPUs and with VT-d. Each kernel
driver has suspend and resume hooks; a driver process says through the
gate that it handles sleep and is asked to quiet its device first, and
a suspend is called off, never forced, when a driver does not
(`kernel/power.c`, `kernel/hibimage.c`, `arch/x86_64/suspend.c`; ticket
0067), on i686 as on x86-64. On the other ports hibernation, and
suspend to RAM on ARM (but ARMv6) and RISC-V where the firmware has it, woken
by the clock's alarm, the power button (`arch/common/gpio_keys.c`) or
a serial port marked `wakeup-source` (`arch/common/hibernate.c` and each one's own
`hibernate.c`; ticket 0167).

**Hotplug.** PCI functions added and removed through ACPI (QEMU's PIIX4
and q35's root ports) and PCIe native hotplug (`dev/hotplug.c`); a
hot-added bridge gets bus numbers and windows. The chipset's watchdog
(Intel's iTCO, AMD's SP5100 TCO) is petted by the kernel, so a hung
kernel restarts the machine.

**Power off and restart** (`kernel_shutdown`, `kernel_restart` in
`main.c`; ticket 0063). The block cache written and the filesystems
marked clean; every disk's write cache flushed (its name and "flushed"
in the log); the other CPUs halted by NMI (one waiting for the big lock
has interrupts off); each NVMe controller given its shutdown
notification; bus mastering off on every PCI function, then VT-d's
translation off (in that order: a driver's device must not DMA with the
IOMMU off). Power off then follows ACPI 6.5 7.4.2: `_PTS(5)`, the GPEs
off, the wake status cleared, SLP_TYP written with PM1 control's other
bits kept, then SLP_EN. Restart tries the FADT's reset register (I/O,
memory or PCI configuration space), the keyboard controller, port CF9
(a cold reset) and a triple fault, each 50 ms after the last, saying
which in the log; `reboot=acpi|kbd|pci|triple` puts one first, as on
Linux. `panic=N` restarts N seconds after a panic (negative: at once).
The QEMU exit port is written only under a hypervisor.

**The IOMMU** (Intel VT-d, ARM's SMMUv3, the RISC-V IOMMU): devices the kernel drives keep pass-through;
devices handed to the gate start with DMA blocked until their owner maps
memory for them, but for the firmware's reserved ranges the DMAR names for
them (RMRRs, such as Intel graphics' stolen memory), mapped one to one.
With interrupt remapping on (when every unit supports it) a device can
only raise the interrupts it was given; on ARM the GICv3's ITS sees to
that, and with an older controller, or a RISC-V IMSIC, nothing does.

## 12. Drivers outside the kernel

This is the part of Rainyday that is unusual. `docs/userland-drivers.md`
explains why; here is how the pieces fit.

**The device gate** (`kernel/dev/vfio.c`) is Linux's VFIO interface:
`/dev/vfio/vfio` (the container) and `/dev/vfio/N` (a group, one device).
A process gets the device's BARs (read/write or mmap), its config space
(the kernel keeps the BARs, ROM and MSI registers to itself and shows the
process virtual BARs), its interrupts as eventfds (INTx, MSI, MSI-X), and
DMA mappings of its own memory, which the IOMMU enforces. A device reaches
the gate at boot (`vfio-pci.ids=` by ID or class) or later through sysfs
(`driver_override`, then `drivers_probe`), exactly as on Linux, and only
if no kernel driver holds it. When the owner exits, the gate stops the
device (bus mastering off, interrupts off, a function reset). For display
devices it also offers what Linux's vfio-pci does: a write-combining
alias of a prefetchable BAR (VRAM), the legacy VGA ports (region 8), and
Intel's OpRegion, read-only (region 9).

So a Rainyday driver process is also a Linux VFIO program, and can be
developed on Linux first.

**The way back** uses interfaces Linux already has: uinput for input,
tun/tap for networks, NBD for disks. Two are Rainyday's own, each a
device a server process registers with and the kernel forwards requests
from: `/dev/dri-host` behind `/dev/dri/cardN` (`dev/dri.c`, the unit
`CONFIG_DRI`) and `/dev/usb-host` behind Linux's usbfs, `/dev/bus/usb`
(`dev/usbfs.c`, `CONFIG_USBFS`). Clients' data is copied by the kernel;
the server reaches a client's memory only during that client's call.

**The driver library** (`drivers/lib/`): `vfiodev.c` (open a device,
map BARs, pick an interrupt, DMA memory: with an IOMMU mapped by VFIO,
without one huge pages whose physical address comes from
`/proc/self/pagemap`), `confine.c` (drop to a driver user, no new
privileges, a seccomp allow-list), and `nbdkeeper.c`, a small helper that
stays root after the driver drops it and, asked over a socket, attaches an
NBD device or creates a TAP and passes its descriptor back.

**usbhid** (`drivers/usbhid`, Rainyday's own): xHCI, EHCI (with split
transactions through hubs), OHCI and UHCI host controllers, hubs, and
three classes: HID (keyboards, mice, tablets, as uinput devices), mass
storage (bulk-only SCSI, as NBD disks) and CDC-ECM network adapters (as
TAP interfaces with the adapter's MAC and link state). It can be killed
and restarted while the system runs.

**rumpnic** (`drivers/rumpnic`) runs **NetBSD's own network drivers**,
unmodified, in a process. This is possible because of NetBSD's **rump
kernels**: Antti Kantee's "anykernel" work in the NetBSD Project, which
lets parts of the NetBSD kernel (drivers, the network stack, file systems)
run on top of a small host interface, `rumpuser`. NetBSD did the hard part
long ago; Rainyday only had to supply the host side:

```
  NetBSD's wm / igc / re / rge / pcn / vioif      (NetBSD)
  NetBSD's network stack, bridge0 ── virtif ─┐     (unmodified NetBSD)
  NetBSD's rump kernel (librump*)            │     (unmodified NetBSD)
  ───────────── rumpuser hypercalls ─────────┼──────────────────────────
  rumpnic.c, lib/rumphost.c: PCI config,    │     (Rainyday: about 630 lines)
  BARs, interrupts, DMA memory, over vfiodev │
  NetBSD's librumpuser: threads, locks, clock│     (NetBSD)
  ───────────── Linux system calls ──────────┼──────────────────────────
  Rainyday: /dev/vfio/N (the card)    /dev/net/tun (a TAP, renamed eth1)
```

Inside the rump kernel the card's interface and a virtual one are bridged;
the virtual one is a TAP in Rainyday, which gets DHCP like any other card.
Rainyday wrote `rumpnic.c`, the shared host side `drivers/lib/rumphost.c`
and the small component Makefiles NetBSD lacks for re, rge and igc;
everything else is NetBSD's (vioif needs three small build edits:
`docs/rump-nic.md`). NetBSD's notices travel with the binary
(`drivers/rumpnic/NOTICE.netbsd`, `NOTICE`).

**rumpusb** (`drivers/rumpusb`, ticket 0080) is the same idea for USB:
NetBSD's xHCI, EHCI, OHCI and UHCI drivers, its USB stack and hubs in a
rump kernel, with `rdusb.c`, a small NetBSD-side driver of ours that takes
every device nothing else does. Programs reach the devices two ways: a
libusb-1.0 backend talking to rumpusb over a socket (`drivers/libusb`),
or Linux's own libusb, unchanged, through the kernel's usbfs. Isochronous
high-bandwidth transfers work: an SDR receiver streams at its exact rate
with nothing lost. rumpusb is not yet started by the live image; usbhid
is the USB driver there.

**drmhost** (`drivers/gpu`, ticket 0064; `docs/gpu.md`) runs **Linux's DRM
drivers**, unchanged, in a process: FreeBSD's drm-kmod (Linux 6.14's DRM
core, i915, amdgpu, radeon, TTM) and Linux 6.14's own bochs, virtio-gpu
and nouveau, on FreeBSD's LinuxKPI headers over a user-space backend of
ours (`drivers/gpu/kern`: threads, locks, timers, VM, busdma over the
gate; `drivers/gpu/drm/rcu.c`, our own RCU). It serves `/dev/dri/card0`
and `renderD128` through `/dev/dri-host`, with a pool of worker threads,
so Xorg, Weston, Mesa, Vulkan and VA-API run unchanged. One binary per
family (`drmhost-radeon` with bochs, `-amdgpu`, `-i915`, `-nouveau`,
`-virtio`). `rainyday-gpud` matches each display controller no kernel
driver holds against the binaries' PCI tables, gates it and starts the
driver; if none serves the card in time, it gives the card back and the
console returns to the firmware's framebuffer (`docs/live.md`). For Intel
graphics gpud also hands the driver read-only copies of the host bridge's
and the PCH's configuration space, which i915 reads.

**Confinement.** In the live image init starts each driver as root; once
it holds its device it becomes its own user (`drv-usb`, `drv-net`), with
no new privileges and a seccomp list of about 30 system calls. drmhost
only changes to its user (`drv-gpu`): no seccomp filter yet. Init
restarts a driver that dies. Without an IOMMU only trusted users may own a
DMA-capable device, and the kernel says so.

## 13. The system around the kernel

- **Userland** is not Rainyday's: Alpine Linux's minirootfs and packages
  (musl, busybox, apk), or a pxx-built busybox for the tests.
- **The live image** (`tools/mklive.sh`, `docs/live.md`): a hybrid ISO
  (BIOS and UEFI GRUB), Alpine plus the drivers, with init starting usbhid,
  rumpnic and rainyday-gpud and bringing up every network interface by
  DHCP. It can install itself (`rainyday-install`: GPT, ext4 root, GRUB
  for both firmwares).
- **On top**, unchanged: Alpine's Xorg, Weston and Mesa (llvmpipe; on
  i915 Vulkan through hasvk and VA-API through Intel's iHD), and Arch's
  systemd to `multi-user.target` with a GNOME session in QEMU (ticket
  0070).
- **Network boot** (`tools/mknetboot.sh`, `docs/netboot.md`): the same
  system over PXE and HTTP, per-machine settings by MAC, and a test job
  named on the command line whose report is posted back to a server, for
  test machines that run unattended.

## 14. How it is tested

Real programs, not code review. `tools/regress.sh` builds the kernel with
gcc and with pxx and boots both in QEMU (KVM) for well over a hundred
checks: the unit tests, busybox shell scripts as init, Alpine from an
ext4 disk, ssh sessions, pxx compiling itself, networking on every card
model, the device gate with and without VT-d, the USB drivers on each
host controller, NetBSD's drivers through rumpnic, ACPI power off and the
power button, suspend to RAM and hibernation, PCI and disk hotplug, NT
processes through RULSW and NOT, microvm and Firecracker, netboot under
BIOS and UEFI. The display drivers have their own checks in the
pre-commit set (`drmtest.sh`, `westontest.sh`, `gpudtest.sh`: bochs and
virtio-gpu in QEMU). A run takes a bit over an hour on the development
machine; each change gets a quick check of the parts it touches first.

What isolation rests on gets more than tests (docs/assurance.md): small
functions checked by CBMC against their contracts for every input
(`tools/prove.sh`), the device gate as a model with every state explored
(`docs/assurance/gate-model.py`), the core's invariants checked as it runs
(`invariants=N`), and random system calls under those invariants on both
compilers' kernels, compared with Linux (`tools/fuzz.sh`).

## 15. Limits today

Honest notes for whoever reads further:

- **One big kernel lock**, and the kernel is not preemptible: correct, but
  kernel work does not run in parallel.
- **ACPI tables above 4 GiB are skipped** (the boot direct map is 4 GiB).
- **TCP without timestamps, RACK or urgent data**; NAT for IPv4 only, in
  nftables' `ip` tables (a NAT rule in an `ip6` or `inet` table is refused).
  Socket options that are not here (TCP_FASTOPEN, UDP segmentation, zero
  copy) are refused, not taken in silence.
- **ext3/ext4 journals are not used**: a crash can leave an ext4
  filesystem needing `fsck`, as ext2 would. It is marked "not clean"
  while mounted and stays so until `e2fsck` has looked, so the boot's
  check runs: the root starts read-only, `e2fsck -p` runs (Debian's
  systemd-fsck-root; the installed system's `rc.rainyday`), then
  `remount,rw`. What was `fsync`'d survives a power cut
  (`tools/powercuttest.sh`).
- **Disk drivers do one request at a time** (AHCI: plus one write or
  read ahead left in flight).
- **Fixed tables**: processes as the profile says (4096 on the PC) and 32
  network interfaces.
- **Swap in compressed RAM only** (zram; no disk or file yet): when memory
  runs out, clean page cache is given back, then private pages go to swap,
  then the OOM killer picks a process (`mm/oom.c`), of the whole machine or of
  the cgroup whose limit was reached.
- **A system call runs with interrupts off** (under the big lock): a long
  one delays them; the loops that can run long do the timer's work, yield
  and stop at a signal themselves.
- **`vfork` is a full fork** with an MMU (correct, slower); the exit
  signal of `clone` is always SIGCHLD.
- **cgroup v2 has five controllers** (cpu with `cpu.max` and `cpu.weight`, cpuset, io with `io.max`, memory, pids; no hugetlb, rdma or misc);
  **user namespaces** map ids only one to one and are made by the
  privileged only.
- **No io_uring; eBPF for cgroups' device and packet rules only.**
- **Driver round trips cost**: a forwarded DRM ioctl is about 21 µs on an
  Intel NUC (Linux: 1-2 µs), which is most of the gap in vkmark (about 82%
  of Alpine's on the same machine; ticket 0087).
- **The ESP32-S3 port is young** (ticket 0014): it boots with the no-MMU
  unit and no memory protection between processes and the kernel; x86-64
  is where Rainyday is used.
