# Rainyday

**The Rainyday Kernel**: a small Linux-compatible kernel to test on, or
more. Called Gibux until 2026-11-17, then Nilix until 2026-11-18 (too
close to "Linux" with two letters swapped). Not to be confused with
RainOS, an unrelated hobby kernel.

A small Unix-like kernel and userland, **built entirely by
[pxx](https://github.com/yoctobyte/pxx)**: kernel, busybox, and pxx itself,
which compiles itself on the running system. One source tree aims at two very
different machines: an x86-64 PC and an ESP32.

Status: **alpha: it boots and runs a lot, and nothing is promised yet.** The kernel is built by pxx alone (C, `.S`
and the link) and, as the reference, by gcc; both builds pass the same
regression of well over a hundred checks under QEMU. On it: pxx compiles
itself byte-identical to the host build; Alpine's dynamic musl userland
runs from an ext4 disk and installs packages over HTTPS; dropbear serves
ssh with ptys and job control; Xorg, Weston and Mesa run on
`/dev/dri/card0`, and Arch's systemd reaches `multi-user.target` with a
GNOME session in QEMU. Several CPUs, ACPI (AML; suspend to RAM,
hibernation, PCI hotplug), VT-d, SATA and NVMe disks, Intel and virtio
network cards in the kernel; USB (keyboards, mice, disks, network
adapters; NetBSD's USB stack for libusb programs), NetBSD's network
drivers and Linux's DRM drivers (bochs, virtio-gpu, radeon, and i915 on
an Intel NUC with HD 6000, Vulkan and VA-API included) as **processes**
behind the device gate. Windows console programs (ReactOS's) run through
an OT personality (OT, "old technology": what we call the NT interface) whose server, NOT, is a process too (research, tickets
0083 and 0084). A live ISO (a hybrid image) boots by BIOS and UEFI, from
disc or over the network, and installs itself. x86-64 is where it is
used; the ESP32-S3 is the other end the portable code is kept ready for (it boots
in Espressif's QEMU and runs BusyBox's shell there: ticket 0014).

**How it works:** `docs/how-rainyday-works.md`, a tour of the kernel for
readers of the code. **Why drivers run as processes, and the credit to
NetBSD's rump kernels that makes it possible:** `docs/userland-drivers.md`.
**GPUs:** `docs/gpu.md`.

## How we got here

`prototype/` is **Gibix**: the experiment that proved the chain works.
Gibix ran pxx-built programs on [Ginux](https://github.com/gmkurtzer/ginux)'s
bootable kernel (tag `bootable-kernel-final`, Apache-2.0), a Linux-ABI kernel
written in Rust that upstream has since frozen. On it, under QEMU/KVM:

- pxx compiled itself, byte-identical to the host build (2m38s);
- pxx compiled and ran hello;
- a pxx-built busybox (19 applets, linked by pxx, no libc) ran.

![pxx on the Ginux kernel](prototype/shots/gibix-demo.png)

Ginux also showed its limits for us: no incoming TCP for programs, no PTYs, no
exec of runtime-written files, and 118k lines of Rust that pxx cannot compile
and nobody maintains. So Rainyday starts over in C, small, with Ginux as a source
of distilled design knowledge rather than code. See `docs/design.md`.

## Layout

| Path | What |
|---|---|
| `docs/how-rainyday-works.md` | How the kernel works, part by part, with the files to read |
| `docs/design.md` | Goals, tiers, architecture, first rungs |
| `docs/userland-drivers.md` | Drivers as processes: the idea, the device gate, NetBSD's rump kernels |
| `docs/gpu.md`, `docs/rump-nic.md`, `docs/rump-usb.md` | Linux's DRM drivers as processes; NetBSD's network and USB drivers through rump |
| `docs/live.md`, `docs/netboot.md` | The live image and installer; network boot and unattended test jobs |
| `prototype/` | The Gibix-on-Ginux scripts, notes and screenshots |
| `kernel/` | the kernel: x86-64, higher half, processes and threads, signals, ttys and ptys, ramfs, tmpfs, devtmpfs, devpts, /proc and ext2/ext3/ext4 (several at once, on virtio disks, their MBR or GPT partitions, loop devices and network block devices (nbd); bind mounts, mount and pid namespaces, the new mount API (fsopen, fsmount, open_tree, move_mount, mount_setattr); root on disk), virtio-net and virtio-blk (legacy and virtio 1.x, MSI-X), AHCI (SATA) and NVMe disks, Intel e1000/e1000e/igb network cards (and the chipset's own 82579/I217-I219: an I218 on an Intel NUC), MSI, TCP/IP, AF_UNIX (with descriptor passing); cgroup v2, user and network namespaces, nftables; S3 and S4; `/dev/dri` and usbfs served by processes; RULSW (NT processes' calls forwarded to NOT) |
| `drivers/` | userland drivers over the device gate (VFIO): `usbhid` (USB keyboards, mice, tablets, disks and CDC-ECM network adapters on xHCI, EHCI, OHCI and UHCI), `rumpnic` (NetBSD's wm, igc, re, rge, pcn and vioif through a rump kernel), `rumpusb` (NetBSD's USB stack, for libusb: `drivers/libusb` and the kernel's usbfs) and `gpu` (drmhost: Linux's DRM drivers on FreeBSD's LinuxKPI); `isofs` (ISO 9660 discs, read) and `fatfs` (FAT12, FAT16 and FAT32, read and written) over FUSE; `drivers/lib`: the USB host, vfiodev, confine, nbdkeeper, rumphost |
| `not/` | NOT (nilOT: OT, "old technology", is our name for the NT interface): the userland NT server behind RULSW, and its display helpers `not-x11` and `not-ppm` |
| `user/` | test programs (`hello.pas`, `nettest.c`) |
| `tests/` | init scripts the test runs boot with |
| `tools/` | `mkcpio.py`, root builders, and the test runners `nettest.sh`, `sshtest.sh`, `selfhost.sh` |

## Testing

In `kernel/`: `make TOOLCHAIN=gcc test test-sh selfhost`. Plain `make` builds
with pxx alone (C, `.S` and the link; pxx d7ea3a5191 or later: the `lock` prefix, `.code16`, notes and `--load-offset`, `PXX=` its
`compiler/pascal26` in its own tree so it finds its headers). The pxx-built
kernel passes the same tests as the gcc-built one, selfhost and ext4
included. `make TOOLCHAIN=gcc CC=clang` builds it with clang (clang 21: the unit
tests and Alpine pass there too). tcc 0.9.27 compiles the C but not the
kernel's inline and `.S` assembly.
From the top:

    tools/nettest.sh kernel/build/gcc/rainyday.elf BUSYBOX-394SH NETTEST   # a busybox with ifconfig
    tools/sshtest.sh kernel/build/gcc/rainyday.elf     # Alpine + dropbear (DROPBEAR=dropbear.tgz)
    gcc -O2 -static -pthread -o threads user/threads.c
    tools/mkroot-busybox.sh thr.cpio BUSYBOX tests/threads.sh bin/threads=threads
    # then boot thr.cpio as the initrd: "threads: ok"
    tools/disktest.sh kernel/build/gcc/rainyday.elf BUSYBOX-394 [4096]   # ext2 on virtio-blk
    DISK=virtio1 tools/disktest.sh kernel/build/gcc/rainyday.elf BUSYBOX-394   # the same on a virtio 1.x disk (no legacy interface)
    FSTYPE=ext4 tools/disktest.sh kernel/build/gcc/rainyday.elf /usr/bin/busybox   # ext4: extents, checksums, an indexed dir
    tools/blktest.sh kernel/build/gcc/rainyday.elf BUSYBOX-394   # three disks: whole-disk ext2, MBR (logical too) and GPT partitions, all mounted; a loop device
    tools/roottest.sh kernel/build/gcc/rainyday.elf BUSYBOX-394SH   # root=/dev/vda and switch_root (or /usr/bin/busybox)
    tools/alpineboot.sh kernel/build/gcc/rainyday.elf    # Alpine from disk: init, getty, login, poweroff
    PXX_TREE=~/pxx tools/kernelhost.sh kernel/build/pxx/rainyday.elf OUT.elf   # the kernel built on Rainyday (Alpine's make, pxx), byte-identical to the host's
    STRESS_MINUTES=60 tools/kernelhost.sh kernel/build/pxx/rainyday.elf   # then rebuild it from clean for an hour, processes churning beside: "STRESS: N builds, 0 bad"
    gcc -O2 -static -o sigtest user/sigtest.c        # timers, sigtimedwait, CPU times, waitid: "sigtest: ok"
    gcc -O2 -static -o memtest user/memtest.c        # mremap, file and shared mappings, memfd: "memtest: ok"
    gcc -O2 -static -o credtest user/credtest.c      # users, permissions, set-uid exec (as root): "credtest: ok"
    gcc -O2 -static -o locktest user/locktest.c      # fcntl, OFD and flock locks: "locktest: ok"
    gcc -O2 -static -o limtest user/limtest.c        # rlimits, nice and the scheduler (as root): "limtest: ok"
    gcc -O2 -static -o evtest user/evtest.c          # eventfd, timerfd, signalfd, epoll, ppoll's mask: "evtest: ok"
    gcc -O2 -static -o rawtest user/rawtest.c        # packet and raw sockets, BPF, lo (root, with eth0): "rawtest: ok"
    gcc -O2 -static -pthread -o timertest user/timertest.c   # POSIX timers, CPU clocks, siginfo (kill, sigqueue, SIGCHLD, faults): "timertest: ok"
    gcc -O2 -static -o inotest user/inotest.c        # inotify: every event, cookies, oneshot, mask flags, FIONREAD: "inotest: ok"
    gcc -O2 -static -o ipctest user/ipctest.c        # System V shm, semaphores (SEM_UNDO), message queues (as root): "ipctest: ok"
    gcc -O2 -static -pthread -o pidtest user/pidtest.c   # pidfds, waitid P_PIDFD, clone3, CLONE_PIDFD, execveat, unshare: "pidtest: ok"
    gcc -O2 -static -o splicetest user/splicetest.c  # splice, tee, vmsplice: "splicetest: ok"
    gcc -O2 -static -pthread -o misctest user/misctest.c  # close_range, openat2 resolve flags, mmsg, kcmp, robust mutexes: "misctest: ok"
    gcc -O2 -static -o systest user/systest.c        # sched_* (FIFO honoured), mlock, membarrier, preadv, copy_file_range, fallocate: "systest: ok"
    gcc -O2 -static -o timextest user/timextest.c    # adjtimex, clock_adjtime, adjtime ("timextest set" moves the clock): "timextest: ok"
    gcc -O2 -static -o pivottest user/pivottest.c    # pivot_root (as root): "pivottest: ok"
    gcc -O2 -static -pthread -o futextest user/futextest.c  # futexes: shared, WAKE_OP, PI, waitv, futex2: "futextest: ok"
    gcc -O2 -static -o madvtest user/madvtest.c       # madvise, process_madvise/mrelease, mseal: "madvtest: ok"
    gcc -O2 -static -o numatest user/numatest.c       # NUMA policy calls, one node; /sys/devices/system/node: "numatest: ok"
    gcc -O2 -static -o randtest user/randtest.c       # getrandom, /dev/urandom, AT_RANDOM, boot_id: "randtest: ok"
    gcc -O2 -static -pthread -o altstacktest user/altstacktest.c   # sigaltstack, the auxv (as root: AT_SECURE): "altstacktest: ok"
    gcc -O2 -static -pthread -o avxtest user/avxtest.c         # XSAVE: YMM through threads, signals, fork, ptrace (no -mavx): "avxtest: ok"
    gcc -O2 -static -o cputimetest user/cputimetest.c     # CPU time: user and system apart, rusage, times, clocks, /proc: "cputimetest: ok"
    gcc -O2 -static -o txtbsytest user/txtbsytest.c       # ETXTBSY: no writing a running program, no running one open for writing: "txtbsytest: ok"
    gcc -O2 -static -o aslrtest user/aslrtest.c           # ASLR: stack, mmap, heap (and PIE code) move; ADDR_NO_RANDOMIZE, the sysctl (as root): "aslrtest: ok"
    gcc -O2 -static -o maptest user/maptest.c             # mmap placement: holes reused, hints, around MAP_FIXED, mremap: "maptest: ok"
    gcc -O2 -static -o falloctest user/falloctest.c       # fallocate modes, punched holes, MADV_REMOVE [DIR] (on a disk: UNITS= for disktest): "falloctest: ok"
    gcc -O2 -static -o xattrtest user/xattrtest.c         # extended attributes: user, trusted, security; l*, f*, *at [DIR] (on a disk: UNITS=): "xattrtest: ok"
    gcc -O2 -static -o fcaptest user/fcaptest.c           # file capabilities at exec; writes and chown drop them [DIR] (as root): "fcaptest: ok"
    gcc -O2 -static -o acltest user/acltest.c             # POSIX ACLs: access, mask, chmod, default ones inherited [DIR] (as root): "acltest: ok"
    gcc -O2 -static -o nstest user/nstest.c               # namespaces: /proc/PID/ns, UTS, IPC and mount ones by unshare and clone, setns (as root): "nstest: ok"
    gcc -O2 -static -o mnttest user/mnttest.c             # mounts: bind (MS_REC, files), per-mount ro/nosuid/nodev/noexec, EXDEV, MNT_DETACH, mountinfo (as root): "mnttest: ok"
    gcc -O2 -static -o looptest user/looptest.c           # loop devices: LOOP_CONFIGURE (offset, size limit, autoclear), LOOP_SET_FD/CLR_FD, read-only (as root): "looptest: ok"
    gcc -O2 -static -o newmnttest user/newmnttest.c       # O_PATH; fsopen/fsconfig/fsmount, open_tree, move_mount, fspick, mount_setattr, nosymfollow (as root): "newmnttest: ok"
    gcc -O2 -static -o pidnstest user/pidnstest.c         # pid namespaces: init is 1, orphans, signals to init, /proc and NSpid, unshare/setns, a dead namespace (as root): "pidnstest: ok"
    gcc -O2 -static -pthread -o smptest user/smptest.c  # several CPUs (QEMU -smp 4): the counts, getcpu, parallel progress, TLB shootdown after munmap/mprotect, lock add: "smptest: ok"
    gcc -O2 -static -o ttytest user/ttytest.c           # ptys, isatty, termios and termios2 (speeds, BOTHER), canonical and raw input, ENOTTY: "ttytest: ok"
    gcc -O2 -static -o mqtest user/mqtest.c          # POSIX message queues, the mqueue filesystem (as root): "mqtest: ok"
    gcc -O2 -static -pthread -o seccomptest user/seccomptest.c   # seccomp: strict, filters (errno, SIGSYS, kills, trace, TSYNC) (as root): "seccomptest: ok"
    gcc -O2 -static -o captest user/captest.c        # capabilities (capget/capset, setuid rules, bounding, ambient) and prctl (as root): "captest: ok"
    gcc -O2 -static -pthread -o ptracetest user/ptracetest.c   # ptrace (stops, regs, breakpoints, events), process_vm_*, /proc/<pid>/mem and task/: "ptracetest: ok"
    MEMTEST=./memtest tools/disktest.sh kernel/build/gcc/rainyday.elf BUSYBOX-394   # and on ext2
    FSTYPE=ext4 UNITS="./inotest ./systest" tools/disktest.sh kernel/build/gcc/rainyday.elf /usr/bin/busybox   # tests that take a directory, on ext4
    CMDS='apk update; apk add htop' WAIT=150 tools/alpineboot.sh kernel/build/gcc/rainyday.elf
    SPACE=600 CMDS='apk add strace gdb; strace -f ls; gdb -batch -ex starti -ex "b exit" -ex c -ex bt --args /bin/busybox true' WAIT=400 tools/alpineboot.sh kernel/build/gcc/rainyday.elf

The devices VirtualBox and VMware give a machine: `DISK=ahci` (a SATA disk,
sda) for `disktest.sh` and `alpineboot.sh`, `MACHINE=q35` for disktest
(q35's own AHCI controller), and `NIC=e1000`, `NIC=e1000e` or `NIC=igb` for
alpineboot, e.g. `NIC=e1000e DISK=ahci QEMU_EXTRA="-machine q35"
CMDS='apk update' tools/alpineboot.sh kernel/build/gcc/rainyday.elf`.

**NVMe.** `DISK=nvme tools/disktest.sh ...` runs the disk test on an NVMe
namespace (`nvme0n1`; QEMU's `-device nvme`).

**VirtualBox.** `tools/vboxtest.sh LIVE.iso [sata|nvme]` (on a machine
with VirtualBox; tested with 7.2) makes a headless VM `rainyday-test-BUS`, boots
the live ISO by UEFI, installs to its AHCI or NVMe disk over the serial
line (`tools/serdrive.py`), and boots the disk by UEFI and by BIOS
(VirtualBox's BIOS cannot boot NVMe). VirtualBox's NVMe controller has no
MSI: it signals by its line (pin A to the line its config space names),
which the driver masks in the handler (INTMS) and unmasks with each
submission; PCI lines the firmware marks level (ELCR) are taken as
level-triggered and active low. A serial port nobody
reads (a VirtualBox socket with no client) no longer stops the boot: the
console waits a bounded time per character.

`FSTYPE=ext4` also works for `roottest.sh` and `alpineboot.sh`: the image is
made with mke2fs's ext4 defaults (extents, 64-bit descriptors, flex_bg,
metadata_csum, a journal that Rainyday leaves alone).

Boot options (before `--`): `root=/dev/vda [ro]` mounts the disk's ext2/ext4 as
`/` with no initramfs (devtmpfs moves onto its /dev; init is /sbin/init,
/etc/init, /bin/init or /bin/sh, or `init=PATH`). An initramfs can instead
mount the disk, `mount --move` /dev and /proc onto it, and `switch_root`.

**Booting from an image.** `tools/mkiso.sh KERNEL INITRD OUT.iso [CMDLINE]`
makes a hybrid ISO (GRUB for BIOS and UEFI; also bootable as a disk) that
loads the kernel with Multiboot2. It runs in QEMU with SeaBIOS
(`-cdrom OUT.iso`) and with OVMF (`-machine q35 -drive
if=pflash,...OVMF_CODE_4M.fd`). The console is then on the screen as well
as the serial line: the framebuffer GRUB sets up (UEFI GOP or VBE), a font
of Rainyday's own, the VT100/Linux console controls, and a PS/2 keyboard (US
layout). QEMU's `-kernel` still boots it with the first Multiboot.

**Direct boot (PVH).** The kernel also carries the PVH entry note, the
direct-boot ABI of cloud-hypervisor, Firecracker and QEMU's microvm, and
runs on machines without a PIT or 8259 (the TSC's rate then comes from
the hypervisor's CPUID leaf, kvmclock or CPUID 0x15), with CPUs listed as
x2APIC entries, several I/O APICs and hardware-reduced ACPI (power off by
the sleep control register). `VMM=cloud-hypervisor tools/alpineboot.sh
KERNEL` boots Alpine in cloud-hypervisor (its static binary in
`~/vmm/cloud-hypervisor`), its disk a virtio 1.x one. `VMM=microvm` boots
it in QEMU's microvm machine, with no PCI: its disk and NIC are
virtio-mmio (version 2) devices, given as Linux does,
`virtio_mmio.device=SIZE@BASE:GSI` on the command line (QEMU wants
`-global virtio-mmio.force-legacy=false`, since it defaults to the legacy
version 1, which Rainyday does not drive). `VMM=firecracker` boots it in
Firecracker (`~/vmm/firecracker`), which names its virtio-mmio disk
itself; it has no PCI bus (found absent: the address port does not keep
what is written; `pci=off` says so too) and no CMOS clock (the time of
day then comes from KVM's wall clock), and it is left by `reboot`.

`trace=NAME` (or `trace=all`) on the kernel command line logs failing
syscalls, with paths, and how programs exit.

## Name

Gibix, the prototype's name, was not kept: `github.com/gibix` is an
unrelated, active user.

## Licence

MIT (`LICENSE`; Apache-2.0 until 2026-11-17), with credit to Ginux as a
reference in `NOTICE`. A few files from other projects keep their own
licences (ESP-IDF's Apache-2.0, some GPL and LGPL ones outside the kernel):
marked in the file, listed in `NOTICE`, the texts in `LICENSES/`.
`PROVENANCE.md` says where the code comes from and the rules that keep it
clean; `CONTRIBUTING.md` asks contributors for a DCO sign-off and a
relicensing grant (so that the licence can change again). Third-party
programs Rainyday runs are not in this repository and keep their own licences.
GPL code is never built into or for the kernel: Linux's DRM drivers
(GPL-2.0) run only as processes of their own (drmhost-*), built on the
machine they run on (`PROVENANCE.md`, ticket 0174).
