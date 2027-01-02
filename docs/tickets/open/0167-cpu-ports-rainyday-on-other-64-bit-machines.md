---
id: 0167
type: umbrella
area: build
prio: 70
parent: 
blocked-by:
owner:
created: 2026-12-22
summary: the kernel on CPUs other than x86-64 and Xtensa: aarch64 (QEMU virt, then boards), riscv64, loongarch64, ppc64le
---

# 0167 CPU ports: Rainyday on other 64-bit machines, aarch64 first

The portable code already sees an arch only through `asm/*.h` and
`arch/<arch>/` (docs/design.md; x86_64 and xtensa). This umbrella groups the
ports to 64-bit machines with an MMU. aarch64 first, under QEMU's `virt`
machine; then what is x86's in shared files (ptrace, seccomp's arch value,
the vDSO's names), SMP, PCI, boards; riscv64 after that on the same base
(the device tree reader is shared).

Work is done by the session "rainyday ports" in ~/rainyday-ports.

Done when: its children are.

## All sane architectures: the order (owner, 2026-12-23: 32-bit is a go; "ports for all 'sane' architectures", MIPS named)

Three things make a port dear in the shared code: 32 bits, big-endian, and a TLB filled by software. Each is paid for once.

1. **mips64el** (64 bits, little-endian): nearest to loongarch64: TLB refill in software, direct-mapped windows. QEMU
   `loongson3-virt` (PCIe, virtio) first, `malta` after it. Written as `arch/mips`, one directory for 32 and 64 bits and
   both byte orders (register width, load/store names and frame offsets by macro), as the owner wants old routers too.
2. **ARMv7 with LPAE**: pays for 32 bits (the design below).
3. **mipsel** (routers: MT7621 and its like; QEMU `malta`), **riscv32** (QEMU `virt`; the ESP32-C3 has no MMU, a case
   of its own): 32 bits again, over the 64-bit ports' own files.
4. **mips big-endian** (Atheros routers; QEMU `malta`): pays for big-endian (device registers, disk formats, network).
   Then s390x or ppc64.
5. **ARMv6** (Pi Zero W), **i686** last.

A router needs more than the CPU: its SoC's interrupt controller, Ethernet and flash, and a kernel small enough for
32 to 128 MiB of RAM. Those wait for a named box.
riscv64 is done (0167's log); the ESP32-S3 port is Xtensa.

Later or never, unless asked: sparc64 (big-endian, register windows), 32-bit PowerPC. Not planned: alpha, hppa, sh4, m68k.
Defaults taken with the go: ARMv7 before ARMv6; RAM past about 768 MiB unused on 32 bits; QEMU only until there is hardware.

**Modern first (owner, 2026-12-23, later the same day):** look forward before back. So of the list above: ARMv7 and
riscv32 before the MIPS ones (arch/mips stays as begun), and real hardware for the four 64-bit ports whenever there is any.
m68k (Amiga, old Macs) is an idea only: doable perhaps, but the owner sees mostly upkeep in it.
MIPS needs a test router of its own (docs/hardware-wishlist.md); the older Atheros ones are 32 bits, big-endian.

**The order now (owner, 2026-12-23, last word; over both lists above):** the common older machines first: ARMv7, ARMv6,
i686; then MIPS, big-endian, as it tries our byte order; then riscv32, s390x. Hardware: docs/hardware-wishlist.md.

**pxx beside this** (its docs, 2026-12-23): it makes code for x86-64, i386, aarch64, arm32, riscv32, xtensa and wasm32;
not for riscv64, loongarch64, ppc64 or MIPS. So this kernel has more machines than pxx, and they meet in the 32-bit
ones. To use from it: arm32 and i386 rebuild pxx itself byte for byte, so its static programs are a second compiler's tests for
ARMv7 and i686 here; its sweep for hard-coded widths states relations (`2 * sizeof(void *)`), not a number for
each target: the same for this kernel's layout checks. Its kernel builds elsewhere still want system instructions in inline assembly
(the aarch64 finding in the log).

## 32-bit machines: a design on paper (2026-12-23; the owner's go came the same day)

**Short:** ARMv7 with LPAE first (QEMU `virt`, Cortex-A7/A15), one CPU, then more; ARMv6 (the Pi Zero W)
after it, as a second page-table format and a board of its own; i686 last. The shared code is nearer than expected: the
ESP32 port (xtensa) is 32 bits already, without an MMU.

**Measured.** The 90 shared C files of the aarch64 profile through `clang --target=armv7a -fsyntax-only`, with aarch64's
headers: no errors, 11 warnings, all of them shifts past 32 bits (mm/uvm.c 9, mm/vmalloc.c 1, mm/invariants.c 1). That
says types convert, not that layouts are right, and nothing was linked or run.

**What the shared code assumes**
1. *Page tables.* mm/vm.h: `PTE_NX` is `1UL << 63`, `PTE_ADDR` a 64-bit mask: to be ULL (all 11 warnings).
   arch/common/vm.c: tables of 512 entries, 39 or 48 bits. LPAE has just such entries of 64 bits and tables of 512, its
   first level 4 entries long: it can be fitted to that file. ARM's short descriptors (4096 and 256 entries of 32 bits)
   and i686 without PAE cannot: a vm.c of their own.
2. *All RAM mapped.* P2V is used about 145 times outside arch/. With programs below 3 GiB and the kernel in the top one,
   some 768 MiB of RAM fit beside vmalloc and devices; RAM past that would stay unused (no "highmem": it would touch each
   of those places). Enough for a Pi Zero (512 MiB). VMALLOC_SIZE and IOMAP_SIZE are 512 GiB now, to be about 128 MiB
   each; ASLR gets few bits.
   *Built otherwise (2026-12-23):* an even split, 2 GiB for a program and 2 for the kernel: 1.5 GiB of RAM used, vmalloc
   and devices 256 and 192 MiB. A program's address is then never negative as a long either.
3. *Structures programs see.* USER_ILP32 (uabi.h, syscall.c, signal.c) has words, iovecs, sigaction, the time64 calls
   and 64-bit arguments in register pairs. ARM's EABI puts pairs in even registers as Xtensa does; i386 does not, and
   aligns 64-bit fields to 4 (a struct of u32 + u64: 12 bytes, not 16), so i386 is a third layout. Refused so far with ENOSYS, needed
   by any real userland: sendmsg, recvmsg, recvmmsg, stat64's family, statfs64, mq_* and semtimedop's timeouts. Not
   looked at for 32 bits at all (0 uses of USER_ILP32): elf.c (Elf64 only), ptrace.c, procvm.c, vdso.c, ipc.c, ptimer.c,
   netlink.c, nft.c, fuse.c, keys.c, landlock.c, bpf.c, dri.c, rulsw.c, ntsync.c. Many of those have fixed-width
   layouts and may need nothing; each has to be read. rulsw (NT) stays 64-bit only.
4. *64-bit values read without the lock* (`ticks`, clocks, counters): one load on 64 bits, two on 32, so a reader can
   get half of an update. fs/event.c says so and rests on xtensa having one CPU. Hence one CPU first; before SMP every
   such reader is to be found.
5. *64-bit division* calls helpers (`__aeabi_uldivmod`, `__udivdi3`): a small file of our own.
6. *Tests:* user/*.c and the tools assume 64-bit longs in places (each 64-bit port found some).

**ARMv7 against ARMv6**

| | ARMv7 with LPAE (Cortex-A7, A15) | ARMv6 (ARM1176, Pi Zero W) |
|---|---|---|
| Page tables | 64-bit entries, arch/common/vm.c adapted | short descriptors: a new vm.c, 16 KiB first level |
| Kernel kept from running program pages | PXN | no PXN: only by leaving them unmapped, or by domains |
| Barriers, atomics | dmb/dsb/isb, ldrex | CP15 writes; ldrexd and the thread register are there (v6K) |
| Interrupts, timer | GICv2 and the generic timer: aarch64's drivers, other register access | BCM2835's own controller and timer: new |
| Disk, network | virtio, PCI: there | SD host controller: new; no Ethernet: USB (dwc2, new) or Wi-Fi (SDIO and a blob) |
| Start | Image and device tree, like aarch64's | Pi firmware's kernel.img, ATAGs or a tree |
| QEMU | `virt` (it refuses arm1176 and cortex-a8) | `raspi0` only: PL011, SD, dwc2 |
| Userland | Debian armhf, Alpine armv7 | Alpine armhf, Raspbian; Debian's armhf is ARMv7 |

*Cost in lines, estimated from riscv64's 2,900 and aarch64's 4,500 in arch/:* ARMv7 about 3,000 in arch/ and 600 to 1,000
shared (point 3 most of it, which every 32-bit port then has). ARMv6 on top: about 600 for tables and CPU, then 1,500 to
2,500 of drivers (interrupts, timer, SD, dwc2) to be useful on the board; to a shell on the serial port only, far fewer.
ARMv6 first would cost all of that at once, with the poorest test machine. ARMv7 parts older than LPAE (Cortex-A8, A9) come with
ARMv6's tables.

**Steps:** (1) PTE_* as ULL, elf.c by a class macro, division helpers: harmless to the others, testable on them. (2)
arch/arm for `virt`, one CPU, initramfs to a shell. (3) the refused calls and the files of point 3; quick list. (4) Alpine
armv7 from disk. (5) SMP after point 4's search. (6) ARMv6 tables, `raspi0`, then the real Zero W on its serial port.

**Questions for the owner, with the default taken until answered:** start at all? (default: no; parked) - ARMv7 before the
Pi Zero? (yes) - RAM past about 768 MiB unused on 32 bits? (yes) - i686 wanted at all? (last, or never)

## Log

- 2026-12-22: opened.
- 2026-12-22: 0168 done. Next: ASIDs (each process switch drops the TLB: a pipe round trip 432 us under TCG), PCI (ECAM, MSI), rulsw, a pxx build, real hardware (nothing has run outside QEMU: caches are not modelled there).
- 2026-12-22: units.sh ARCH=aarch64, the quick list: every test it keeps passes but sleeptest (timing; fails the same on x86 under TCG on a loaded host)..
- 2026-12-22: hardware (the owner, via poke): no spare 64-bit ARM board, so aarch64 stays on QEMU virt. They have a Pi Zero W (ARMv6, 32-bit, BCM2835), useful for a later 32-bit port: not to be started until the owner says so; until then only avoid new word-size and page-table assumptions in shared code where that costs nothing.
- 2026-12-22: ASIDs: a process switch no longer drops the TLB (255 numbers, one per address space, taken over with a TLBI by ASID); boot.S's identity map, whose entries are global, is now really gone (TLBI VMALLE1). NOT provable under QEMU: it empties its TLB whenever TTBR0's ASID changes, so asidtest passes even with the take-over's flush removed, and no speed is gained there. For real hardware: run asidtest first.
- 2026-12-22: tools/arm64all.sh: arm64test and the quick list in N VMs side by side; 127 of 127 on cortex-a57 (GICv2, 1 CPU) and on max (EL2, GICv3, 2 CPUs, PAN), about 2 minutes on host seven (ProLiant, there until about after Christmas).
- 2026-12-22: aarch64: PCI. The host bridge from the device tree (ECAM), bus numbers, BARs, bridge windows and interrupt lines set up by the kernel, as no firmware does it; MSI and MSI-X through a GICv2m frame; lines otherwise (a GICv3's ITS is not driven yet). AHCI, NVMe, e1000, virtio-pci and PCIe hotplug slots built in. ahci.c: a port no firmware started posts its signature only once port_start ran. arm64test has two PCI machines, disks compared with the host's images. Hotplug itself, a card added or removed while running, is not tested on ARM yet.
- 2026-12-22: mincoretest is borderline on one emulated ARM CPU: on seven it failed 4 of 5 with PCI's parent ce23955 and 2 of 5 with PCI (others' calls at 0-8% of their rate, 5% wanted; the call takes 0.7 s, 0.5 s allowed). Not from PCI; whether the call gives the CPU up too rarely there is not looked into.
- 2026-12-22: aarch64: a GICv3's ITS driven (arch/aarch64/its.c): MSI and MSI-X as LPIs, 64 of them, all to the boot CPU, each mapped for its own device only. arm64test: a machine with it, message interrupts counted in /proc/interrupts, and a virtio disk hot-added and pulled out twice (GICv2m and ITS). Untested: an ITS that does not snoop caches, a loader that left LPIs on, real hardware.
- 2026-12-22: mincoretest, cause found: yield() does not let another CPU have the big lock when its caller is the only one to run on its CPU; every arch, own ticket.
- 2026-12-22: The owner, 12-22: the goal is all common CPU architectures; carry on with them. Order: riscv64 next (64-bit, MMU, device tree: shares aarch64's base).
- 2026-12-23: tools/archalpine.sh ARCH: a stock Alpine 3.25 from an ext4 disk (root=), its own init, OpenRC, DHCP, getty and login on the console, files checked on the host after power-off: ok on aarch64 (virtio, NVMe with 2 CPUs, AHCI), riscv64 (virtio, AHCI), loongarch64 and ppc64le (virtio). Found and fixed: /dev/ttyAMA0 and /dev/hvc0 (another node for ttyS0, ARCH_TTY_NAME); RNDADDENTROPY and its kin (every arch: seedrng could not credit a saved seed); ahci.c gave a read or write up after 5 s and lost it (seen once by chance, then by a throttled disk; a disk that spins up takes longer): 30 s now. QEMU 10.2.1 itself crashes when a port is stopped with a write in flight.
- 2026-12-23: left as they are, not a port's: Alpine's sysctl.conf sets 14 names /proc/sys does not have (tcp_syncookies, rp_filter, accept_redirects, accept_source_route, use_tempaddr, kernel.panic, ...), and mdev's service wants /proc/sys/kernel/hotplug.
- 2026-12-23: aarch64: starts from UEFI. The Image is a PE program too (boot.S's headers, arch/common/efi_stub.c, meant to serve riscv64 later): the command line from LoadOptions, the initramfs by LoadFile2, a device tree written anew (memory by the firmware's map, its own regions reserved, its time), a copy of the kernel at 2 MiB, entered as by any loader. RAM below the image is used now. archtest: two UEFI machines (EL1 with a GICv2; EL2 with a GICv3), QEMU's -kernel through Debian's firmware. Not there: a machine with ACPI and no device tree (servers, most clouds; QEMU without acpi=off): the stub says so and gives up; GRUB and an ESP not tried; Secure Boot; initrd= from the ESP; the clock is not set back (its chip is the firmware's); a graphics console.
- 2026-12-23: aarch64: UEFI firmware with ACPI and no device tree (servers, most clouds). The stub writes a device tree out of the static tables (arch/aarch64/efi_acpi.c: MADT, GTDT, FADT, SPCR, MCFG), the DSDT's code is not run; PCI stays as the firmware set it up (linux,pci-probe-only: pci.c keep_bus). archtest uefi-acpi-its (Neoverse N1, 4 CPUs) and uefi-acpi-v2m, hotplug included; archalpine.sh UEFI=1: Alpine from NVMe. Missing without the DSDT: virtio over MMIO, PCI interrupt lines (MSI only), I/O port BARs, PCI segments but the first; also the IORT (an ITS's device numbers taken as bus:device.function) and redistributors in more than one region. edk2 2025.11 itself hangs with QEMU's -cpu max at EL1.
- 2026-12-23: aarch64: as an installed machine: archalpine.sh GRUB=1, a GPT disk with GRUB on its EFI system partition, kernel and root on the ext4 one, nothing from QEMU but the firmware: ok on virtio and NVMe, 2 CPUs. Found so: an I/O port BAR the firmware gave out, with no way to the ports known, was used (virtio-net dead): such BARs are cleared now. riscv64: QEMU's exit status was now and then 0, not 33, though all was right (archtest pci-lines): two ways of turning off raced.
- 2026-12-23: riscv64 starts from UEFI too (the same stub, efi_stub.c; the hart's number by RISC-V's own EFI protocol), with a device tree; RAM below the image is used there as well. archtest riscv64 uefi-smp2 (Debian's and Ubuntu's qemu-efi-riscv64; left out where that is not there). ACPI without a tree: not on RISC-V.
- 2026-12-23: aarch64: the DSDT and SSDTs run on ACPI machines (arch/aarch64/acpi_aml.c, the interpreter of acpi/ unchanged but for a stack of its own on aarch64): virtio in memory (LNRO0005), PCI's interrupt lines (_PRT), the I/O port window. archtest uefi-acpi-mmio and uefi-acpi-lines. All boot machines of the four ports ok after it (11, 5, 4, 4). Left: PCI segments but the first, the IORT, redistributors in several regions (none of them in QEMU's virt with few CPUs), events (GED).
- 2026-12-23: aarch64: ACPI events (the Generic Event Device): the power button, so that a host's request to shut down works (archalpine.sh BUTTON=1: QEMU's system_powerdown, Alpine's acpid powers off). Not yet: hotplug by events, buttons on GPIO lines.
- 2026-12-23: mincoretest again (see 12-22, "cause found: yield()"): that cause was read out of the code, not measured, and does not hold: 10 of 10 pass on aarch64 now (others at 15-51% of their rate, 5% wanted), and the kernel session finds nothing on x86. What made it borderline then is not known.
- 2026-12-23: the kernel session reviewed the shared files; semctl through ipc(2) with a null pointer: EINVAL; powerpc's own calls each under its own number's #ifdef. That RAM below the image is given out: probed on all 16 machines of aarch64 and riscv64, no page of the image, tree, initramfs or firmware among the allocator's.
- 2026-12-23: ppc64le: message interrupts (RTAS's ibm,change-msi; MSI and MSI-X; one per device, to the first CPU) and a DMA window over all of RAM by big pages where there is more than the default one's 1 GiB. archtest pci-3g (was pci-lines; e1000 there still by its line). The drivers' buffers lie in low memory, so the 1 GiB hurt none of them so far; proven with a temporary build with AHCI's buffer at 1.5 GiB: no disk with ddw=off, fine with the new window. Quick list 130 of 130 on 2 CPUs. Only QEMU's hypervisor seen, not PowerVM.
- 2026-12-23: initrdadopttest.sh takes ARCH=: aarch64, riscv64 (and x86-64 as before) pass: the initramfs's pages kept in place next to RAM below the image being given out.
- 2026-12-23: riscv64: the Advanced Interrupt Architecture (arch/riscv64/aia.c): an APLIC alone (direct mode) or with IMSICs: message interrupts, all to the boot CPU. archtest aplic-lines, imsic (hotplug too), imsic-mmio; all 8 machines ok; Alpine from NVMe with IMSICs ok. QEMU's APLIC alone gives a level twice (266 where the PLIC has 134; read as: still up when claimed, so latched again): an empty handler call, left so. Not yet: ACPI on riscv64, ASIDs.
- 2026-12-23: a pxx kernel for aarch64: not yet. ~/pxx-frozen/latest's pascal26 has the target, but compiles none of the kernel's 113 C files for it: its inline assembler there lacks mrs/msr, the barriers and memory operands (nearly every file has them by the headers); --emit-obj has no R_AARCH64_CALL26 across sections (--function-sections); some units "need run-time initialisation". riscv64, loongarch64 and ppc64le are not among its targets. A matter for pxx's side first.
- 2026-12-23: riscv64's list 131 of 131 (mapsbigtest, sleeptest alone, on a loaded host). x86-64's 32 touched tests after the shared changes: gcc 32/32 on 1 and 4 CPUs, pxx 32/32 and 31/32 (smptest's time, load 40).
- 2026-12-23: a design for 32-bit ports written above (paper only, asked for by poke); four questions for the owner in it, defaults named.
- 2026-12-23: arch/mips begun: layout, page table format, start, TLB refill, entry and exit, all assembled, none run; no C
  files and no profile yet, so nothing builds a kernel. QEMU's `loongson3-virt` and `malta` both enter with the command
  line as 32-bit pointers in a1 (the initramfs in it: rd_start, rd_size). clang has no -msym32. The big part left is the
  ABI: MIPS numbers system calls, errors, signals, ioctls and socket constants its own way. Debian 12 has glibc and
  busybox for mips64el and mipsel (in /scratch/rainyday/{mips64el,mipsel}); Alpine has neither today.
- 2026-12-23: 32 bits, step 1 begun: mm/vm.h's PTE_ flags are 64-bit constants on every arch. The 11 shift warnings of
  clang --target=armv7a are gone; the aarch64 and x86-64 (gcc) images are byte for byte what they were. Still to read
  for this step: masks like `~0xFFFUL` and PAGE_SIZE on physical addresses (on 32 bits they cut off what is above 4 GiB),
  elf.c's Elf64 types, the 64-bit division helpers.
- 2026-12-23: step 1 on: elf.c reads 32-bit programs' headers where USER_ILP32 is set (widened into the 64-bit ones; not
  run yet, no such port); PAGE_ROUND_* are 64 bits wide everywhere. aarch64's image the same bytes; x86-64's (gcc) one
  compare with its sides swapped before a jne. archtest cortex-a57 ok, 6 of 6 touched x86-64 tests ok. Left of step 1:
  about 100 other masks to read through, the division helpers.
- 2026-12-23: step 1: the masks and shifts read through in the shared code (mm, dev, fs, net, top level). Wrong on 32 bits
  and mended: SIGBIT (signals past 32: the ESP32 build had that too), select's bits past 32, a PCI address against 4 GiB,
  elf.c's and ext2's "no limit", the CPU masks. The rest are on program addresses, which fit. RLIM_INFINITY is ~0UL everywhere
  alike, left. aarch64's image the same bytes; x86-64's differs in six signal functions (gcc's choice of instructions):
  11 touched tests ok on 1 and 4 CPUs, 9 with the pxx kernel. The ESP32 build itself was not made or run. Left: the
  division helpers, then arch/arm.
- 2026-12-23: **ARMv7 with LPAE runs (steps 2 and 3).** kernel/arch/arm (profile `armv7`, clang and lld only; one CPU):
  boot.S (a zImage's header, SVC or HYP mode, the image anywhere in RAM), LPAE tables through arch/common/vm.c, PXN but no
  PAN, the GIC driver shared with aarch64 (now arch/common/gic.c), generic timer, signals, VFP/NEON state, ptrace (no
  single step: the CPU has none, EIO as Linux). tools/archtest.sh armv7: 5 machines (Cortex-A15, A7 from HYP mode, 3 GiB
  of RAM of which half is used, PCI with GICv2m, PCI with GICv3 and lines). The quick list with glibc in Thumb/ARM code
  and 32-bit time (tools/ilp32-tests.h: the tests' raw calls made with 32-bit registers): all but vdsotest.
  *What 32-bit programs were refused or given wrong, mended in the shared code* (uabi.h: UWORD, msghdr, cmsghdr, iovecs,
  siginfo, input_event): sendmsg and recvmsg, statfs, stat64, F_GETLK64, recvmmsg/mq/semtimedop timeouts, System V IPC's
  structures, sigevent, mq_attr, robust lists (refused, so robust mutexes never worked), waitid's and sigqueue's siginfo,
  process_vm_*, move_pages, BLKPG, BLKGETSIZE64, evdev; what lies after tv_nsec in a 64-bit timespec is padding.
  *Wrong only where the kernel itself is 32-bit:* _llseek's result through a `long` (its upper half was not written);
  "no limit" (~0UL) read as 4 GiB; kmalloc's size_t cutting a product too large to a small block (a sparse file's page
  table: a write past it; kmalloc takes 64 bits on every arch now); madvise past 4 GiB discarding instead of EINVAL;
  a variadic %lu given 64 bits in sysfs.
  Left: the vDSO, SMP (point 4), Alpine from disk (step 4), the kuser helpers page for older programs, a faster 64-bit
  division, adjtimex and the oldest stat calls; no hardware seen.
- 2026-12-23: **ARMv7: Alpine from disk, more than one CPU, the vDSO (steps 4 and 5).** tools/archalpine.sh armv7: a stock
  Alpine armv7 (OpenRC, syslog, DHCP, getty and login, power off, the disk clean after) on 1 and 4 CPUs. The other CPUs
  start by PSCI with aarch64's code (now arch/common/smp_psci.c). *Point 4, the 64-bit values read without the lock:* all
  kernel code but a few lines runs under it; LDRD and STRD of an aligned value are whole with LPAE, and what is volatile
  compiles to them, so `ticks` was right already. One was not: acct_enter charges user time before it takes the lock
  (volatile now). boot.S: TTBR0 translates everything until the MMU is on, so RAM at 0x80000000 needs no special case.
  The vDSO (arch/arm/vdso.c, in C: clock_gettime, clock_gettime64, gettimeofday; its own 64 by 32 division, the kernel's
  nanosecond exactly); vdso.c builds a 32-bit ELF too.
  The kernel divides 64 bits by 32 the same way now (div64.h), not bit by bit.
  Left: the kuser helpers page (with ARMv6, whose programs use it), adjtimex and the oldest stat calls; no hardware seen.
- 2026-12-23: **a screen, a keyboard, and devices served by a process on the 64-bit ports** (SCREEN, FB, DRI, USBFS on for
  aarch64, riscv64, loongarch64, ppc64le). arch/common/bootfb.c finds the framebuffer: UEFI's (GOP, asked by our stub), a
  `simple-framebuffer` node (no machine here has one: not run), QEMU's `ramfb`. The console's drawing and key tables moved
  out of arch/x86_64 (dev/screen.c, dev/keys.c; PS/2 stays there). New: dev/virtio_input.c, virtual machines' keyboards,
  mice and tablets, on x86-64 as well. tools/archscreen.sh types into a shell on the screen and looks at the picture:
  aarch64 (ramfb, UEFI), riscv64, loongarch64. POWER has no screen in QEMU without a display driver of ours. units.sh runs
  dritest, dribuftest, devhosttest and fbtest on the ports; POWER's programs encode ioctls in their own way, so drihost.h
  does too there, and a device's server is told the client's own number.
  *Full unit lists, 2 CPUs:* loongarch64 and ppc64le pass; riscv64 found a panic: a CPU without vectors, a process the
  kernel starts itself (the hotplug helper), a frame of uncleared memory that said it had vector state. Mended.
- 2026-12-23: **ARMv6 runs: a Raspberry Pi 1 or Zero (kernel/arch/armv6, profile `armv6`), on QEMU's `raspi0`** with the
  device tree Alpine ships for the board. Its own: boot.S, vm.c (short descriptors: 32-bit entries, 1 MiB sections and
  4 KiB pages, ASIDs, no huge pages), bcm2835.c (interrupt controller, 1 MHz system timer, the watchdog that restarts
  and turns it off, random numbers), a 32-bit division; the rest is arch/arm's, whose assembler files take what differs
  from asm/insn.h. *Isolation:* the CPU has no PAN or PXN, but domains: programs' pages are in domain 1, which the
  kernel's DACR does not allow outside uaccess.S; so more is stopped here than on ARMv7. smaptest shows it (made
  portable: it now runs on every port).
  *For ARMv7 too:* the page of helpers at 0xFFFF0000 (kuser.S: cmpxchg, cmpxchg64, barrier, thread pointer), which
  programs built for ARMv5 and v6 call; AT_PLATFORM is `v7l`, `v6l` as Linux's (musl picks its atomics by it: with
  `armv6l` it took ARMv7's and died). A screen, /dev/dri and USBFS on both.
  *Tests:* units.sh armv6 with Debian armel's glibc (ARMv5 code, so through the helpers); Alpine armhf's busybox; both
  serial ports, restart, power off. Left out: nxtest (QEMU 10.2.1 ignores the no-execute bit before ARMv7; our entries
  have it), thptest, inet6test (no network there), vdsotest (no counter a program could read).
  *Left:* no drivers for the board's SD card, USB (and so network), or the firmware's framebuffer (mailbox). Real
  hardware not seen, and two things QEMU does not show: a page table walk past the data cache (vm.c cleans each entry)
  and the VFP11's bounces (denormals and the like trap to the kernel, which here gives SIGILL: needs support code).
- 2026-12-24: **i686 runs: a 32-bit PC (kernel/arch/i686, profile `i686`, gcc -m32)**, its CPU with PAE and FXSAVE: a
  Pentium II or newer; an older one is told so on the screen and serial port and stops. Its own: boot.S (Multiboot 1, 2 and PVH),
  entry.S (int 0x80; Linux's selectors), cpu.c, vm.c (PAE through arch/common/vm.c), thread.c (TLS segments), signal.c,
  ptrace_regs.c, 64-bit division and atomics. The PC's devices, interrupts, clock, ACPI with its interpreter and the
  other CPUs' start are arch/x86_64's files, compiled for 32 bits. 2 GiB for a program; RAM past 1.5 GiB is not used
  (said at boot).
  *Tests:* the unit list with 2 CPUs, 139 of 139 (new: i386test: the calls only i386 has, and the worst a program can
  leave in its segment registers and flags); tools/archtest.sh i686: Pentium II, two Pentium IIIs, 4 CPUs with 3 GiB,
  q35 with message interrupts and a disk put in and pulled out; tools/archalpine.sh i686: installed Alpine x86, off by
  command and by the power button; from GRUB with its screen.
  *Found on the way, on other arches too:* epoll_wait and epoll_ctl copied 12 bytes an event where the 64-bit ports
  (aarch64, riscv64, loongarch64, ppc64le) have 16: half of a pointer given as data was lost, and a second event came
  out wrong (evtest looks at that now). SIOCGIFCONF, the interface requests and the route request had 64-bit programs'
  sizes for 32-bit ones (ARM's too: ifconfig crashed, and 8 bytes past the structure were written).
  *Left:* **no KPTI: a CPU open to Meltdown (Intel's, 1995 to 2018) lets a program read the kernel's memory**, as on
  x86-64 with it off; the vDSO; suspend and hibernation; KVM and the IOMMU; pxx's build; a Pentium M that has PAE but
  does not say so (Linux's `forcepae`); adjtimex and the oldest stat calls; real hardware.
- 2026-12-24: **MIPS runs, big-endian: 32-bit MIPS32r2 (kernel/arch/mips, profile `mips`, clang and lld only)**, on
  QEMU's `malta`, CPUs 24Kc and 74Kf/24Kf (without and with an FPU): the first port whose bytes are the other way round.
  Its own: boot.S (the TLB, filled by software: 4 KiB pages and 2 MiB blocks as pairs), entry.S, cpu.c, malta.c (the GT-64120
  bridge, i8259s, power off), timer.c (Count and Compare), signal.c, insn.c (unaligned accesses and rdhwr emulated), uaccess.S.
  *Its ABI is not the others':* call numbers from 4000, errors, signals (128), open and mmap flags, ioctls, socket
  constants, termios, stat, sigaction and siginfo: translated once at a call's entry and exit (abi.c), and by hooks
  where they lie in memory (ownabi.h, asm/layout.h's ARCH_ names; empty on the other ports).
  *Byte order (endian.h):* what a device, a disk or a firmware table holds is little-endian, converted where it is
  read: virtio, MBR and GPT, file capabilities, xattrs, FUSE, netlink, nftables. 64-bit masks are two longs to a
  32-bit program, the high one second (`ubits`). **ext2.c** has disk types of its own (`ld32`, `dsk32`):
  `make check-units` builds it with them as structures, so a field used raw does not compile. ext2 (1 KiB blocks), ext4 with
  metadata_csum and ext4 with uninit_bg, written here and checked on the host by e2fsck: clean, contents right.
  *Tests:* units.sh mips with Debian's glibc (24Kf); archtest.sh mips with OpenWrt's userland, unmodified.
  *Found by it:* a program spun for seconds in a fault that was already mended: an address with no page table put a "not valid" entry
  in the TLB, which stayed beside the 2 MiB page mapped then (now no such entry is made); rt_sigreturn's registers were
  written over when the process had a seccomp filter.
  *Left, and known:* **no page of a program is no-execute** (the 24K has no such bit; done since for CPUs that have it); the TLB is emptied at each
  process switch (no ASIDs); caches: QEMU has none, and a real 24K's data cache can hold a page twice (8 KiB ways) and
  is not kept in step with devices' memory, so **no real board yet**; one CPU; 256 MiB of RAM at most; no FPU emulation (a
  program with FPU instructions on a CPU without one gets SIGILL; OpenWrt's are soft-float); no vDSO, no single step;
  e1000, AHCI, NVMe and USB are still little-endian only and not in the profile; pxx has no such target.
  *After the shared changes:* units and machines of i686, armv7, ppc64le, riscv64, loongarch64 all pass, armv6's units too; x86-64's
  41 touched tests with gcc and with pxx. aarch64: all but one: aslrtest said once that the heap was at the same address in three
  runs, though the stack and the mmap area moved. **Not explained:** 13 random bits make that no chance (1 in 67 million), and
  48 more runs passed, 8 of them after the same tests in the same order. aslrtest prints the addresses now if it comes again.
- 2026-12-24: Spectre v1 on the ports: every user copy goes through uaccess.c's masks (0163), which the compiler had been dropping, and ARM gets CSDB after them. PEEKUSER's index masked where a port has the request (i686, ARM, POWER, MIPS). Not done on the ports: Spectre v2, Meltdown (KPTI).
- 2026-12-24: **riscv32 runs: a 32-bit RISC-V with an MMU (kernel/arch/riscv32, profile `riscv32`, clang and lld only)**, on
  QEMU's `virt`. No board is known with one: this port is for the architecture's sake. It is riscv64's code for the greater part, whose
  entry, user copies, FPU, signals, ptrace and page tables are now written for either width (asm/trap.h: `reg_t`, `REG_L`). Its own: boot.S,
  ram.c, 64-bit atomics (behind one lock: the CPU has none), layout.h, vdso.S. *Page tables:* Sv32's two levels of 32-bit entries;
  arch/common/vm.c takes the entry's type and the table's size from the port (`pte_t`, `PT_BITS`, `PT_PD_SHIFT`).
  *Its ABI* is the newest there is: time64 calls only, statx for every stat, waitid for wait4. The numbers the kernel uses inside for
  the calls it lacks begin at `ARCH_NR_INNER`; a program that asks for one gets ENOSYS.
  *No distribution has it:* tools/arch-fetch.sh riscv32 takes glibc from Bootlin's toolchain and Linux's headers from Debian, and builds
  busybox (static for the unit tests, dynamic for archtest.sh's root).
  *Found on the way, on every arch:* waitid on a ptrace event stop gave the signal alone; Linux has the event above it.
  *Left, and known:* no huge pages for programs; the vDSO has no clock (a system call each time); 1.5 GiB of RAM at most (said at boot);
  no EFI stub; no pxx build; a whole distribution not tried. A CPU with both Smstateen and an IMSIC (QEMU's `-cpu max`) panics at boot:
  the first write to `siselect` is an illegal instruction. Machine mode has to allow it; for riscv64 it does, for riscv32 it did not with
  QEMU 10.2.1 and its OpenSBI 1.8 (which of the two is at fault was not looked into). archtest.sh leaves the extension off.
- 2026-12-24: **s390x begun; the design.** 64 bits, big-endian, QEMU's `s390-ccw-virtio`, z13 or newer. *Address spaces:* page tables have no
  "user" bit, so programs get a space of their own: the kernel runs in the home space (CR13), a program in the primary one (CR1),
  user copies by MVCOS. A kernel address is then nothing to a program at all, and a stray user pointer nothing to the kernel.
  *Boot:* an ELF file entered at 0x10000, where QEMU puts the command line and the initrd's place in the parameter area (0x10400).
  *Of its own, no device tree:* the console by SCLP, memory's size from it, virtio over channel I/O (virtio-ccw), no PCI; prefix
  pages (lowcore) for traps; SIGP for other CPUs; the TOD clock and its comparator. arch/common/smp.c and timer.c serve; vm.c and dtb.c do not.
- 2026-12-24: **s390x runs** (emulated only: QEMU 10.2.1's TCG; no IBM machine and no KVM tried): Alpine's shell, the unit tests, a disk and
  the network over channel devices, up to four CPUs. Built by clang and lld only.
  *Found by it, in the shared kernel:* (1) a write to a zero page takes the zero pages away and wants a huge page; where none could be mapped the
  access had to fault again, and an instruction that reads the page before it writes it (MVC, how memset is done there) went round for ever:
  now the page is mapped at once (mm/uvm.c; any port, when huge pages have run out). (2) 64-bit big-endian: semctl's SETVAL and signalfd's
  ssi_int are the first half of the word. *Its own mistake on the way:* QEMU's emulated CPUs have no large pages (EDAT) at all, and take such
  an entry for a table's: programs' data became page tables. Facility bit 8 is looked at now, and without it RAM is mapped by 4 KiB
  pages (up to 4 GiB of it).
  *Not there:* large pages have never run (nothing here has them), so that code is unproven (run since: below); PCI, a screen, disks other than virtio's (DASD),
  crash dumps, 31-bit programs, vector-packed and transaction state, the stops' CPU registers beyond Linux's usual sets, pxx's build;
  Spectre v1's masks are the shared ones, v2 is not looked at.
  Checked: the 137 unit tests with one CPU and with two (thptest left out: no large pages), archtest's three machines, a stock Alpine from an
  ext4 disk with OpenRC (tools/archalpine.sh s390x), one and three CPUs. The touched tests again on the nine other ports and x86-64 (gcc, pxx).
- 2026-12-24: i686 has KPTI now (pti=on; off by default, 0163's log). The kernel's large heap blocks (mm/vmalloc.c) could be run as code, on every arch: no more (ktest=heapnx).
  **Seen, not done: the kernel's own code is mapped writable** on i686 and x86-64 (2 MiB pages over the whole image) and s390x; ARM has it read-only.
- 2026-12-24: **i686: the kernel's code is read-only** (vm.c's protect_image): the image in 4 KiB pages, code and constants not writable, all but the code not for running; the same pages of the direct map as read-only, and there only the page CPUs start in runs. `info mem` and `info tlb` in QEMU's monitor say so; without a no-execute bit (Pentium III) the read-only half holds. Left as it was: x86-64 (the kernel session told) and s390x. (Both done since: 0194, 0163.)
- 2026-12-24: **the calls only older 32-bit programs make**: adjtimex and clock_adjtime with 32-bit time (timex.c), stat, lstat and fstat with the first struct stat (ARMv7, ARMv6, i686, MIPS), utime. And on every arch, x86-64 too: utimes and futimesat returned 0 and did nothing; they set the times now. user/oldcalltest.c (passes on Linux too), on the nine ports and x86-64.
- 2026-12-24: **i686 has a vDSO.** ARMv7's code, in C, is shared now (arch/common/vdso32.c; what is the CPU's own in asm/vdso32.h). clock_gettime (32 and 64-bit time), gettimeofday, time, clock_getres; and __kernel_vsyscall and the two signal returns, which are not optional: once there is a vDSO, i386 glibc makes its system calls through AT_SYSINFO without a look whether it was given, and gives no restorer for its handlers. A CPU without SSE2 has no lfence: vvar.mode says so. Whole list with pti=on (2 CPUs) and pti=off (1 CPU), vdsotest on an emulated Pentium III.
- 2026-12-24: **s390x: large pages have run**, and nothing had to be changed. QEMU's MMU knows them (EDAT-1 and -2), only its list of what an emulated CPU has does not name them: QEMU 10.2.1 built with S390_FEAT_EDAT and S390_FEAT_EDAT_2 added to qemu_MAX[] (target/s390x/gen-features.c; `configure --target-list=s390x-softmmu`), then `-cpu max` has them. With both, with EDAT-1 only, and with 5 GB of RAM (its direct map by 2 GiB pages, or by the MiB): thptest, the image's W^X; and with both the unit list (138, 2 CPUs) and archtest. A write fault costs 6 us a 4 KiB page there instead of 33 (emulated). An unchanged QEMU still has none, so tools/units.sh goes on leaving thptest out.
- 2026-12-24: **MIPS: no-execute pages, a vDSO, and AHCI, NVMe and e1000 on a big-endian CPU.**
  *No-execute:* on a CPU with XI (Config3.RXI; QEMU's P5600), with its exception of its own (PageGrain.IEC); the 24K and 74K
  have no such bit and ignore it. The TLB's refill costs no instruction more: the entry is rotated instead of shifted.
  A handler's return was code on the stack; it is in the vDSO now (with `vdso=0` still on the stack, which must then be
  executable). nxtest, on the P5600 only.
  *vDSO:* arch/common/vdso32.c, as ARMv7 and i686. MIPS's Count has 32 bits, gone round in less than a minute: the vvar page's ticks say
  which time round. Its code may hold no call the compiler makes (absolute, or through a table): asm/vdso32.h. clock_gettime 1.1 us, the
  system call 17.6 (emulated). *Found:* clock_gettime64 wrote its words in little-endian order.
  *Drivers:* the descriptors, queues and Identify data of ahci.c, nvme.c and e1000.c through endian.h (nothing changes on the
  others). archtest's new machine 24kf-pci has all three, its disks compared with the host's images. *Found by it:* the
  interrupt of a device past Malta's four slots was looked for on the wrong line (malta_dtb.S): a storm nobody answered. USB's drivers are not done.
  *Test programs on the P5600:* it has no MIPS16, which OpenWrt's busybox is made of (and QEMU 10.2.1 aborts at such a jump):
  units.sh starts them from tools/unitinit.c there; no archtest on it.
- 2026-12-24: pxx (237f989dad) assembles aarch64's six .S files: the same bytes and relocations as clang's. No image linked or booted by it yet.
- 2026-12-24: **MIPS on more than one CPU** (kernel/arch/mips/smp.c; QEMU's Malta with P5600s, `-smp 2` and 4): the coherence manager
  finds and starts them, its interrupt controller (GIC) carries the board's interrupts to the first CPU and messages between them. Which
  CPU it is on the kernel reads from Context's upper bits, which every MIPS32 has: the same image runs on a 24K. TLBs of the others by
  message (arch/common/tlb.c, as loongarch64 and ppc64le). Count is each CPU's own: a new CPU asks the first for its counter 100 times
  and sets its own by the quickest answer, if it is off by more than that took.
  *Only what QEMU has:* processors of one core. A second core of a real chip must set up its caches and join the coherent domain first: it
  is named at boot and left alone. MIPS16 again: no archtest on these CPUs, units only.
  *In arch/common/tlb.c, for LoongArch too:* where a 2 MiB page takes the place of small ones, the TLB may still hold "not valid" pairs of
  them, on any CPU; all of the 2 MiB is dropped now, not its first page alone.
  *Found by the long run, not by the short ones:* the GIC has a timer of its own, let through after a reset; its count is round after 43 s,
  and from then on both CPUs did nothing but take its interrupt. Each CPU now turns all its own sources off first.
- 2026-12-24: **LoongArch by UEFI, with ACPI and no device tree**, as its real machines are. The Image is Linux's format for LoongArch now
  (a PE program too; it was the ELF file, which QEMU still takes as well): UEFI starts it, and QEMU's `-kernel` from 10.0 on. The stub
  (arch/common/efi_stub.c, with aarch64 and riscv64) makes the device tree out of the MADT (cores, message and line controllers), FADT
  (off and reset: hardware-reduced ACPI's registers), SPCR and MCFG; the DSDT tells the rest later: PCI's lines, the ports, S5, the
  power button. aarch64's code for both is shared now: arch/common/efi_tree.h, arch/common/acpi_aml.c.
  The kernel runs where it is linked (2 MiB), and Debian's firmware uses that memory itself until it lets go: the copy is moved there
  after ExitBootServices, if the memory map says all of it is given back; else the stub says so and returns.
  Tested with Debian's qemu-efi-loongarch64 only (tools/arch-fetch.sh fetches it; archtest machine `uefi-acpi`). *Not done:* machines
  with the older PM1 registers (3A5000 boards with a 7A bridge) are not turned off by ACPI, more than one EIOINTC (two packages) is
  not looked at, single step still missing.
  Debian's firmware gives an empty hotplug slot no memory: arch/common/pci.c gives each such port 2 MiB of the root's range, as the DSDT's
  _CRS tells it, past or before all that is given out (aarch64 with ACPI too).
- 2026-12-24: two bugs of arch/common with CONFIG_BIGLOCK=n, found by reading for 0192: a CPU asked to leave a dying program's tables left
  whatever tables it was on by then (smp.c, as x86-64's 7e6159bf); and the TLBs flushed by message (loongarch64, ppc64le, mips) relied
  on the big lock being taken before a new process's kernel stack is used, which the scheduler no longer does (tlb.c: tlb_switching).
  Kernels with n, 4 CPUs, six tests on each of the six ports with several CPUs and this code: pass (smptest's timing on two of them alone).
  conntest's limit (100 of 200 connections within 5 ms) is missed on emulated CPUs when the host is busy, with one CPU as with two.
- 2026-12-24: **riscv64 by UEFI with ACPI alone** (arch/riscv64/efi_acpi.c, on efi_tree.h and acpi_aml.c as aarch64 and loongarch64): the
  harts, a PLIC, an APLIC or an APLIC with IMSICs from the MADT, extensions and the clock from the RHCT, the console from the SPCR.
  archtest: uefi-acpi-mmio, uefi-acpi-aplic, uefi-acpi-imsic, beside the eight before and riscv32's six. *Not there:* several interrupt
  controllers (one per socket), the IOMMU (RIMT), harts that differ. The files in vulnerabilities/ stay away on riscv, loongarch64 and
  MIPS on purpose: no maker's list to go by, and Linux's "Not affected" for any CPU there says more than is known.
- 2026-12-24: **MIPS without an FPU runs hard-float programs** (the 24Kc and its like, most routers'): arch/mips/fpemu.c does each
  floating-point instruction, up to 64 in a row in one trap, with the instruction in a taken branch's delay slot done in the kernel too (no
  code written into the program's memory). It also takes what a real FPU leaves to the system ("unimplemented": denormals), and its
  loads and stores at odd addresses. `nofpu` on the command line: on a CPU that has one. The arithmetic is arch/common/softfp.c (whole
  numbers only; an ARM1176's VFP11 could use it for its denormals).
  Checked: softfp.c against an x86-64 CPU's SSE, 20 million random cases, results and flags the same; user/mipsfptest: 74 digests of every
  instruction in the four roundings, the same on QEMU's 24Kf (its FPU), a 24Kc and nofpu, but for which quiet NaN comes out of two
  (the operand's here, a new one in QEMU: both allowed). *Not seen run:* the "unimplemented" exception (QEMU's FPU never raises it).
  *Not done:* DSP instructions behind a floating-point branch, FCSR.FS's rounding to the smallest normal number, 32 registers of 64 bits.
- 2026-12-24: **aarch64's kernel built and linked by pxx** (master a939a71553 on; `make PROFILE=aarch64 PXX=...`), with the stack
  protector: archtest's five machines booted without UEFI pass (one to four CPUs, pti, EL2, PCI by MSI and by ITS), as do
  simdkeeptest, sigtest, threads, smptest, futexstress, vmatest. The whole unit list ran with the pxx before it (1e062f6305): 151 of 155,
  the rest its FP bug (below), two time limits on a busy host (conntest, mapsbigtest: 8 s for 23010 lines, right ones; the code is not
  optimised, the Image 7.9 MB for clang's 1.2) and one part out of time (asidtest, addr4test: pass alone).
  Found: 1e062f6305 cleared the upper halves of a program's v0..v3 at each 16-byte structure returned in the kernel (fixed in pxx the same
  day): user/simdkeeptest looks at all 32 registers over system calls, and arch/aarch64/fp-check.sh refuses to link C code that
  loads one. *Not yet:* UEFI: the stub runs before any relocation, and pxx's string literals and calls to other files go by absolute
  addresses (asked for there). The kernel's pinned pxx is older than all this: aarch64 is not in the usual runs with pxx.
- 2026-12-24: **the pxx-built aarch64 kernel boots by UEFI too** (pxx master e911a838e4: calls to other files are a plain bl, data addresses
  adrp + add). archtest: all twelve machines (six by UEFI: device tree, ACPI with ITS, v2m, lines, virtio in memory). Units, 156 on one
  CPU: 154 pass (eight of them in a second run: nfttest takes 442 s there, 140 s with clang's kernel, and its part ran out of time); conntest
  and mapsbigtest miss their time limits. Left: pxx's optimiser for aarch64 (about 2 to 3 times clang's time here), the pinned pxx.
- 2026-12-24: kernel stacks: the largest frame by far was net/nft.c's new_rule, 5.8 KiB with clang and 8.2 with pxx (aarch64) of a
  stack of 16: its 64 parsed expressions are kmalloc'd now. The next: 2.9 KiB (sysfs' input_uevent), 2.2 (cgroup's rw), 2.1 (mount's
  mount_describe_info). pxx's large frames are about clang's.
- 2026-12-24: **MIPS: the data cache's aliases.** Where a way of it is larger than a page (many 24K: 8 KiB; up to 32), a page's lines lie in
  another place for addresses that differ in the bits between (its colour), and two mappings each saw their own copy. Now a frame is only
  mapped at addresses of its own colour, so that KSEG0, kmalloc's large blocks and every program use the same lines and nothing need be
  flushed (mm.h, colour_mask; 0 and compiled away on the other arches): free frames in a list a colour (frame_alloc_at), a file's
  cached pages by their offset, mappings of files placed by their offset (uvm_place_like). A private page that cannot be so is a copy; a
  shared mapping with MAP_FIXED or MREMAP_FIXED that cannot is EINVAL, as Linux's. The zero page is written back once and may be anywhere.
  Not on MIPS's own cores that say they sort it out (Config7.AR). QEMU has no caches: `cachecolours=2`, `4` or `8` has the rule kept
  there, and vm_map says where it is not (user/colourtest looks for that). The vDSO's file has its code before the other time
  namespaces' page now (as mapped). shmat's SHM_RND rounds down to all the colours; a DRI userptr must begin at a multiple of them.
  Units with 8 and 2 colours: all 156 pass (ipctest and dribuftest once they allowed for that), vm_map never complained; it does for a
  kernel whose ramfs forgets the colour. The memory tests on x86-64 and aarch64 too. *Not on a real CPU yet. Left there:* DMA: the drivers count on a cache that sees what devices do, as
  Malta's under QEMU; most MIPS boards' does not.
- 2026-12-24: riscv32's vDSO stays without a clock: neither its glibc nor its busybox looks for one.
- 2026-12-24: **kernel stacks on the way out of the network**, every arch: a segment, its IP packet and its frame lay on the stack at once,
  four buffers of 1.5 KiB with the segment's data. Found by pxx's -O3 kernel (aarch64), which ran over in netnstest; the default pxx one
  was 1.7 KiB from it. They are kmalloc'd now (net.c's eth_send, ip_send and ping's answer; tcp.c). The deepest use seen in 11 to 15
  network, mount and cgroup tests, of 16 KiB (MIPS: 24), before and after: clang aarch64 12160, 4800; x86-64 11080, 4344; armv7 11328,
  4856; i686 10272, 4200; riscv32 11256, 4808; MIPS 13768, 5336; pxx aarch64 15184, 8176; its -O3 over, 10240. Measured with a stack
  filled at the fork and looked at when it is freed (not in the tree). TCP's speed (x86-64,
  virtio-net on QEMU's user network, two CPUs, three runs each, measured by the kernel's side): sending 18 to 19 MiB/s before, 19 to 22
  after; receiving 51 to 56 before, 118 to 129 after (why so much was not looked into). A pxx build of x86-64: eight network tests pass.
- 2026-12-24: pxx a0fbc6a04f, aarch64: the Image 4.0 MB (7.8 before; clang 1.2), nfttest about twice clang's time (three times before).
  Twelve machines; units 157 of 159 (conntest misses its 5 ms, mapsbigtest read 23,010 lines but took too long). -O3: 8% larger, no faster to speak of.
- 2026-12-24: **ARMv6: the SD card and a screen** (QEMU's raspi0 with the Zero's and the Zero W's device tree; no board yet). dev/sdhci.c, a
  standard SD host controller (`CONFIG_SDHCI`, asm/sdhci.h's arch_sdhci says where): mmcblk0, partitions, version 1 and 2 cards; the CPU moves
  the data, 4 bits at 25 MHz; errors tried three times. On a Raspberry Pi the Arasan controller is used, with the card's pins turned to it: the
  Wi-Fi, which the tree gives that one, will need the other. The screen: the firmware's mailbox is asked for a buffer of the display's
  size (arch_boot_fb), then the usual console and /dev/fb0. archtest.sh armv6 (new): the card read and written, compared from both sides.
  ext4 on a partition: 9 MB files, e2fsck. The path that sleeps for an interrupt never runs on QEMU by itself (its card answers
  at once): run once by force, 115,000 interrupts. *Not there:* 50 MHz, DMA, a card pulled out or put in; USB (dwc2), so no network.
- 2026-12-24: **a heap that could not grow**, every arch: brk took the heap for one region, but mprotect or madvise on part of it splits it, and
  every later brk then ran into the heap's own second half. A static glibc program does this by itself when its first malloc block comes
  out at 2 MiB or more (MADV_HUGEPAGE, for the heap's random start: about one start in fifteen); malloc then fell back on mmap, so it was seen only as a rare failure of
  rangetest. brk now goes by the break; /proc's maps name every part [heap]. rangetest splits the heap both ways.
- 2026-12-24: pxx 8a5c0edc30, aarch64, default level: the Image 3.4 MB (4.0 at a0fbc6a04f; clang 1.2), nfttest 140 s (142; clang 77; one run each, side by side). Units: 160 of
  162, conntest (its 5 ms) and rangetest (the heap, above: clang's kernel too, passes now). Six UEFI machines did not start: the PE header
  said 4 KiB more than the file had, whenever the .data ended on an odd page, as the .bss is aligned to 8 KiB and the file was padded
  to 4 (chance until now; the compiler is not at fault). Both 8 KiB now; twelve machines of twelve.
- 2026-12-25: **ARMv6: USB** (QEMU's raspi0; no board yet), as on the PC by a process: keyboards, mice, disks, CDC-ECM network adapters.
  *The gate* for a chip's own devices, dev/vfio_platform.c (`CONFIG_VFIO_PLATFORM`, asm/vfio_platform.h names the devices): the controller's
  registers, its interrupt and 2 MiB of uncached DMA memory; reset at boot, at each open and at the last close; the firmware asked to power it.
  *The driver*, drivers/lib/dwc2.c: DMA, eight channels, high, full and low speed, bulk-IN streams; usbhid takes it as any other controller
  (`-u USER` too: its seccomp list has the 32-bit calls now, and aarch64's). Tests: user/vfioplattest.c (what the gate refuses), archtest.sh
  armv6's second machine (behind a hub, confined: a disk compared from both sides, a ping), a 3 MB download, keys, the driver stopped and
  killed and started again. x86-64: usbtest (xHCI confined; IOMMU and hub; OHCI with pxx's usbhid), usbstoragetest, usbnettest, vfiotest; rumpnic
  (e1000 with an IOMMU, confined; e1000e) and rumpusb, built anew on the changed lib/vfiodev.c.
  *Not tested:* split transactions (a slow device behind a high speed hub: QEMU's controller has none), so on a board try a keyboard
  without a hub first. *QEMU's own:* it aborts (`usb_ep_get: dev != NULL`) when the driver starts again after a network adapter was in use, as it seems to go on
  asking for a cancelled channel; about 120 KB/s from the adapter, 1.3 MB/s from a disk, the time spent on the controller's channels.
  *Not there:* isochronous (sound, cameras), the adapters that are not CDC-ECM (a Pi 1 B's own).
- 2026-12-26: **aarch64 hibernates** (`resume=`, a swap partition or a swap file too), as x86-64. The image's format, its writer and
  its reader are now kernel/hibimage.c, shared; x86-64's suspend.c keeps what is the CPU's. An arch gives the memory its boot.mmap
  leaves out (here the kernel, the device tree, UEFI's leavings), the frames its last step needs (asked for before the image is marked
  used: with no memory for them the image now stays), and that step. aarch64's (hibernate.c, hibstub.S): the other CPUs park where they wait
  for the big lock and turn themselves off by PSCI, and the boot CPU sees that they are (AFFINITY_INFO); the GIC's lines, the ITS's
  tables, devices and events, the timers, the clock, the time of day and the serial ports are set up again. An image comes back only
  into the same kernel at the same place, with the tree at the same place.
  s4test.sh has ARCH=aarch64, TWICE=1 (a second time, from the machine that came back), APPEND, QEMU_EXTRA, and runs a program on every CPU after.
  *Left:* drivers without a resume
  refuse it, as on x86-64 (the network cards'); no suspend to RAM (PSCI SYSTEM_SUSPEND); the other arches. A GIC whose
  LPIs cannot be turned off refuses it (the architecture allows such). No hardware seen.
- 2026-12-26: **riscv64 hibernates** too. What aarch64's had for any arch is now arch/common/hibernate.c (the other CPUs parked and
  started, the order of things off and on); an arch gives asm/hib.h, its hibstub.S and a small hibernate.c. riscv64's: CPUs off and on by SBI
  HSM, the machine by SRST; the last pages copied with paging off; the PLIC, the APLIC and the IMSIC set up again. The firmware may boot
  on another hart than the image's CPU 0, which has the interrupts: that one is then started and takes over (QEMU always boots
  hart 0: tried with a kernel that hands its boot to another at random, 5 of 6 images back on another hart, all well).
  s4test.sh ARCH=riscv64 ok: 1 and 4 CPUs, PLIC, APLIC, IMSIC, TWICE, DAMAGE, FULL, SWAP=1 and 2, CPU=max with 3 GB; archtest riscv64 ok
  (its UEFI machine not run: no firmware there); aarch64 again TWICE, FULL, SWAP=3.
  *Left:* as aarch64's; riscv32 (its RAM is not all in the direct map); no hardware seen.
- 2026-12-26: **virtio-mmio devices over a hibernation** (aarch64, riscv64): disk, network card and input device are stopped and set up again as
  on PCI (vio_set_pm; power.c asks both lists), so they no longer refuse it. On every arch a virtio input device on PCI was on no list: nobody stopped it
  before a sleep nor set it up after; now both. s4test.sh DEVS=pci|mmio (a network card that answers and keys that come, before and after) ok on
  aarch64, riscv64 and x86-64; x86-64 also GATE, IOMMU, SWAP=3 and 4, FULL and s3test.
  *Left:* a key held down when the machine sleeps stays down for programs until it is pressed again.
- 2026-12-26: riscv64's other CPUs came back from a hibernation without their timer's interrupt (cpu_init sets what a CPU takes, after the
  timer was on): nothing took a busy program off such a CPU. Fixed (arch/common/hibernate.c: the timer last); s4test.sh now has two busy programs
  share each CPU, which stalled before. aarch64 and x86-64 never had it.
- 2026-12-26: **loongarch64 hibernates.** Nothing there turns a core off, so the others wait in a loop of the kernel's own code (hib_wait) for
  the message by which a core leaves its firmware too. The kernel is always at one place and runs by the CPU's window: the last pages are
  copied from its own code, which is the same in the image, without tables or a page outside. The EIOINTC and the PCH-PIC are set up again.
  s4test.sh ARCH=loongarch64 ok: 1, 3 and 4 CPUs, TWICE (also 3 GB), DAMAGE, FULL, SWAP=1, DEVS=pci, and by UEFI with ACPI; archtest ok.
- 2026-12-26: a transitional virtio device is driven by its modern structures where I/O ports are only a window in memory (x86 as before). By UEFI on
  loongarch64 such a disk was not found, without a word: QEMU's ACPI tables put the ports 0x4000 beside where they are. archtest again on
  armv7, ppc64le, riscv32. *Left:* that window itself is still taken as the tables have it.
- 2026-12-26: **i686 sleeps**: suspend to RAM (ACPI S3) and hibernation, by x86-64's suspend.c, now for both; each has a hibmap.c (the registers
  with its page tables, the tables of the last step) and an s3ctx.S. A CPU's task segment, made again after a wake, gets back the stack
  its process's traps arrive on. RAM past a 32-bit kernel's reach is no part of an image. s4test.sh ARCH=i686 ok: 1 and 3 CPUs, TWICE
  with 4, FULL, DAMAGE, SWAP=1, DEVS=pci, 4 GB, pti=on; s3test.sh ARCH=i686 ok: 1 and 3 CPUs, virtio-net and e1000; archtest i686.
  x86-64 again: TWICE, FULL, TLS32, IOMMU, SWAP=1, s3test with 3. All in QEMU (KVM): no hardware seen.
- 2026-12-27: **ppc64le hibernates**: arch/common/hibernate.c with a small part of its own (hibernate.c, hibstub.S). RTAS turns the
  other CPUs off (stop-self) and on; the last step copies with translation off, from the kernel's own code. An MSI's source number is
  the firmware's to give and may be another after: asked for again once PCI's configuration is back (a throwaway kernel that asked
  in the other order got other numbers for all four devices: network, keys and disks went on). s4test.sh ARCH=ppc64le ok: 1 CPU,
  TWICE with 4, FULL with 3, DAMAGE, SWAP=1, DEVS=pci, POWER10, 4 GB; archtest ppc64le. QEMU (TCG) only.
- 2026-12-27: **riscv32 hibernates**: riscv64's hibernate.c and hibstub.S, now for both widths. s4test.sh ARCH=riscv32 ok: 1 CPU,
  TWICE with 4, FULL with 3, DAMAGE, SWAP=1, DEVS=mmio and pci, 2 GB with CPU=max; archtest riscv32. It showed the image's own bug
  (0067). QEMU only.
- 2026-12-27: **ARMv7 hibernates** (arch/arm/hibernate.c, hibstub.S): as aarch64, but the stub's page is at an address of a program's
  (TTBR0 has only the lower half, RAM may be in the upper). s4test.sh ARCH=armv7 ok: 1 CPU, TWICE with 4, FULL with 3, DAMAGE, SWAP=1,
  DEVS=mmio and pci, 3 GB, GICv3, a Cortex-A7 entered in hypervisor mode; six more runs with 2 CPUs; archtest armv7. QEMU only.
- 2026-12-27: **MIPS hibernates** (arch/mips/hibernate.c, hibstub.S), the first big-endian one. The stub needs no tables: it runs in KSEG0.
  Count starts again at 0 in the next boot, and counted on to 64 bits here that was up to 43 s ahead: CPU 0 sets it to where it stood.
  s4test.sh ARCH=mips ok: 1 CPU, TWICE, FULL, DAMAGE, SWAP=1, DEVS=pci on a 74Kf, cachecolours=8; archtest mips. With 2 and 4 CPUs (P5600: no
  MIPS16, so not OpenWrt's busybox) by a program of its own as /init, two sleeps each: every CPU back. (That program is not in the tree.)
  *Found by it:* a new CPU matching its Count was given up after a second in all, on a busy host with the questions half done: now after a
  second without one. And after a hibernation the wall clock was not read again where the firmware has it (ppc64le too, since it hibernates):
  the date stayed behind by as long as the machine was off (arch/common/rtc.c). s4test.sh now waits 5 s between and compares the date. QEMU only.
- 2026-12-27: **s390x hibernates** (arch/s390x/hibernate.c, hibstub.S): a CPU stops itself by SIGP and is given its prefix area again when it is
  started; the stub runs without translation, as page 0, CPU 0's own, is among what it copies. The channel devices' drivers are asked to
  sleep now too (vio_set_pm in virtio_ccw.c). The TOD clock goes on while the machine is off, so after a hibernation clock_ns is always set to go on
  from where it stood (arch/common/timer.c): the wall clock would have counted that time twice.
  s4test.sh ARCH=s390x ok: 1 CPU, TWICE with 4, FULL with 3, DAMAGE, SWAP=1, DEVS=ccw, 3 GB, CPU=max with 5 GB; archtest s390x; TWICE again on
  the seven other arches here. QEMU only.
  *Found by it:* a virtio keyboard on s390x had no keys at all: the configuration can only be written from its start, and the bytes before were
  written as they read, which for virtio-input is 0 between the question's two halves (virtio_ccw.c, vio_cfg8_set).
- 2026-12-27: **ARMv6 hibernates** (arch/armv6/hibernate.c, hibstub.S): with that every port does. The stub runs in the direct map, where nothing may
  be run, by the kernel's domain made a manager's for the moment. The image goes to a partition of the SD card (`resume=/dev/mmcblk0p2`); dev/sdhci.c
  sets the controller and the card up again after (sdhci_resume). A Raspberry Pi stays off until its power is taken away and given again, and has
  no clock that goes on: the date stands still while it is off. A USB driver process that does not say it can sleep has the call refused, as elsewhere.
  s4test.sh ARCH=armv6 ok: plain and FULL and SWAP=1 twice each, TWICE, DAMAGE; archtest armv6. QEMU only: no board has run it.
  *QEMU 10.2.1's raspi0* sometimes sleeps through its own timers and the power off after SD writes: 4 of 45 boots stood still, and the two of them asked
  something by the monitor then went on by themselves. s4test.sh asks once a second there.
- 2026-12-28: **suspend to RAM on aarch64, ARMv7, riscv64 and riscv32** (`echo mem > /sys/power/state`), where the firmware can: PSCI's SYSTEM_SUSPEND,
  SBI's SUSP. arch/common/hibernate.c's arch_suspend: all is kept and set up again as for hibernation, but the memory stays; the firmware starts
  CPU 0 at secondary_start. What wakes it is the clock chip's alarm (`rtcwake`, `/sys/class/rtc/rtc0/wakealarm`; PL031 and goldfish, whose alarm was
  accepted before but never set), the one interrupt left on; without an alarm, only what the firmware has itself (a button): the kernel says so.
  A device tree's `wakeup-source` interrupts are not looked at yet. An alarm on a port without one is now refused (EINVAL).
  tools/suspendtest.sh, on QEMU: OpenSBI has a test of its call (five seconds, then until an interrupt). QEMU's PSCI has no SYSTEM_SUSPEND: a stand-in
  under the kernel (smccc-shim.S -DSLEEP, psci-shim32.S) does it, and overwrites the registers, the interrupt controller and the serial port's setup.
  So the way back is tested, but no real firmware's: which interrupts such a one lets wake it, a board has to show. ok: aarch64 with 1 to 8 CPUs, GICv2,
  v3 and ITS, virtio-mmio; ARMv7 A15, A7 with 4 CPUs, GICv3; riscv64 PLIC, APLIC, IMSIC, 1 to 8 CPUs; riscv32 PLIC, IMSIC.
- 2026-12-28: **ARMv6 made ready for a real Raspberry Pi 1 or Zero** (still only QEMU has run it). What a board does and QEMU does not:
  *the floating point unit* (VFP11) leaves an operand that is subnormal or a NaN, and a result that may be subnormal, to software: the program would
  have got a SIGILL, or the kernel's own save of the registers have faulted (a panic). Now arch/armv6/vfp11.c finishes such instructions, before
  anything looks at the registers; the enabled ones raise SIGFPE. tools/vfptest.sh: its arithmetic next to a CPU's that does all of it, 9 million
  random instructions alike, registers and flags; `ktest=vfp11`: on the kernel's own registers. How the unit hands them over (FPEXC.EX, FPINST)
  no QEMU shows. No short vectors (FPSCR.LEN).
  *The SD controller's clock* may be off, as the firmware reads the card by the other controller: asked for by the mailbox. *The small serial port*
  receives only with its error interrupt on too. *The mailbox's memory* shared a cache line. No FIQ is left on; the PL011 is off while set up.
  **How it starts there:** tools/mkpi.sh puts the files together, for an SD card or rpiboot. Booted in QEMU as the firmware would (the kernel at
  0x8000, tree and initramfs high, 448 MiB, console on the small port). `CONFIG_EARLY_SERIAL=y`: a letter on both ports for each first step.
  *Not known until a board runs it:* timing of the SD card and USB (split transactions), the caches as the firmware leaves them.
- 2026-12-28: **real programs on the 32-bit ports** (tools/archtools.sh, its commands in archtools.cmds): nft, ip, iptables, keyctl, FUSE, overlayfs,
  strace, tcpdump, bwrap, python, fio and others from Alpine, their answers next to those of another port or of a Linux PC. i686 and ARMv7 answer as
  x86-64 does (but for sizes that are a word's), so the 32-bit reading of netlink, nft, keys and FUSE holds for what these programs send; landlock and
  bpf() are not in it. Found and mended, both on every port: semctl's IPC_INFO and SEM_INFO had their fields one place off (ipcs -l said 0
  semaphore sets; ipctest); and only on 32 bits, kmalloc.poison's note of who freed a block was read 8 bytes long from a 4-byte pointer.
  *Not there on any CPU, seen on the way* (Linux has them): routes with several next hops, `ip neigh add`, VLAN links by `ip link`, nft's maps and
  sets with timeouts, io_uring, the most memory a program had (getrusage's ru_maxrss: 0). On Linux itself most network commands did not run (no rights
  in its namespace), so there the comparison is with x86-64 only.
- 2026-12-28: **the same machine with a real Linux** (tools/archtools.sh linux ARCH: Alpine's kernel package on the same disk and commands), so that a
  port's answers have Linux's own beside them; it starts so on x86-64, i686, aarch64, ARMv7, riscv64 and s390x (ppc64le and loongarch64 do not get
  far enough yet; MIPS, ARMv6 and riscv32 have no such kernel). archtools on aarch64, riscv64, s390x (big-endian), ppc64le and loongarch64 answers as
  x86-64. Found by it, and mended:
  *a tracer at seccomp's stop* (strace --seccomp-bpf, sandboxes with a tracer) could not change or take away the call on riscv64, riscv32, MIPS,
  LoongArch, ppc64le and s390x: only the syscall-entry stop looked at the number's register. On ARM the stop also showed -ENOSYS where
  Linux has the first argument, on MIPS and s390x where it has the call's number. seccomptest: the kernels before fail it on eight ports (not i686;
  ARMv6 not run), Linux passes it on the six above.
  *s390x:* register 2 is the call's number at both stops and what is written there is the call (`strace -e inject`); NT_S390_SYSTEM_CALL changes
  nothing. ptracetest had been written to our mistake and failed on Linux; now both pass it.
  `strace -c` crashes on riscv64: on Linux too, strace's own.
- 2026-12-28: **the unit tests on real Linux** (Alpine's kernels: x86-64, i686, aarch64 and riscv64 nearly all, ARMv7 115 and s390x 70 before the time
  was up): what fails there on a port and not on x86-64 is an option its kernel lacks, timing under load, or our own layout of memory in the test, but for one: /proc/PID/maps
  gave addresses 12 digits wide where Linux gives 8 at least (every port of 32 bits, and low addresses anywhere). Now as Linux, names in their
  column too; mapsbigtest and smapstest had asked for our form.
- 2026-12-28: real Linux on all eight ports Alpine has a kernel for (now ppc64le and loongarch64 too, the latter by its UEFI firmware), and the unit
  tests on each: 164 on ARMv7, ppc64le and loongarch64, 144 of 163 on s390x before the time was up. Nothing of the kernel's to mend: what differs from
  x86-64's Linux is the page size there (16 and 64 KiB; ours 4), short waits on a slow machine, options left out. bpf() from 32-bit programs is read
  as Linux reads it (bpfskbtest's maps, programs and refusals; its two larger filters the 32-bit JITs there do not take: errno 524). *Seen, left as it is:*
  personality() on ARM begins at PER_LINUX_32BIT on Linux, 0 here. ppc64le: a call a tracer takes away at seccomp's stop gives 0 on Linux 7.3
  whatever the tracer sets; ENOSYS here, as at the entry stop.
- 2026-12-28: **a machine suspended to RAM woken by more than its clock:** the power button (aarch64, ARMv7) and a serial port the device tree calls a
  `wakeup-source` (these and RISC-V). New: arch/common/gpio_keys.c, the tree's "gpio-keys" on a PL061, an input device: so on a machine with a
  device tree the power button is there awake too (Alpine's acpid turns it off by it: `BUTTON=1 archalpine.sh`). A power button always wakes, other keys
  if marked, as Linux; the press that woke it is not told to programs (Linux tells it; acpid would then turn the machine off). suspendtest.sh WAKE=button and
  WAKE=serial: GICv2 and v3, PLIC, APLIC, IMSIC, 1 to 4 CPUs; without the mark a key typed does not wake it. QEMU only.
  *Not there:* other GPIO chips (a Raspberry Pi's), bounce filtered, the button of an ACPI machine as what wakes it, sysfs's power/wakeup files, the network.
- 2026-12-28: **the Linux Test Project** (LTP 20260930, testcases/kernel/syscalls, runtest/syscalls: 1552 tests) on i686 (KVM) and aarch64 (emulated), against
  x86-64 with the same sources; only what a port fails and x86-64 passes was looked at. i686 38 such tests, aarch64 33 in the first 900 and 2 more after.
  Found and mended:
  the first loop status calls had x86-64's structure on every CPU (on aarch64, RISC-V, s390x, 32 bits: written past the program's); the first getdents gave a
  32-bit program 64-bit records; inode numbers past 32 bits given to 32-bit programs (a libc's EOVERFLOW: /proc/PID/fd); msgrcv and msgsnd with a negative size,
  sched_getaffinity with a mask of one word; Linux's oldest calls on i386 and ARM (arch/common/old32.c: 16-bit ids, sigprocmask, which glibc's getcontext on
  i386 uses, sigaction, sigpending, sigsuspend, and i386's nice, stime, signal, select, getrlimit); 512 processes and threads (now 4096 on the 64-bit ports,
  1024 on i686 and ARMv7). On every CPU: reboot(2) halted the machine for any command it did not know (LTP's reboot02 ended the run), and for "restart, with a
  word"; select, pselect6, ppoll did not tell the time left; a zombie lost its Landlock domain, so that its own domain could not signal it.
  Left, and not a fault of the port: timing under emulation (nanosleep, epoll_wait, futex_wait "slept too long"; all pass on i686 by themselves),
  fork14 and fcntl14_64 run out of time in emulation, tests for 64 bits or for calls the CPU's Linux has not (MAP_32BIT, futimesat),
  setgroups03_16 (32 groups at most here, 65536 on Linux: x86-64 too). QEMU only. Not run: the other ports, LTP's other lists.
- 2026-12-28: riscv64, riscv32: the kernel's image W^X, as x86-64's (0194): it was all writable and could all be run. `ktest=imagewx`.
- 2026-12-28: **what x86-64 has and a port has not.** The same everywhere, so not in the table: PCI (but armv6, s390x), AHCI, NVMe, e1000, virtio, screen and
  framebuffer, DRI and USB by a process, core dumps, ptrace, seccomp, vDSO (but armv6), swap, memory cgroups, nftables, keys, FUSE, overlayfs, hibernation.
  On no CPU: KASLR, perf_event_open, kernel modules.

  | | aarch64 | i686 | armv7 | riscv64 | ppc64le | s390x | loongarch64 | mips | armv6 | riscv32 |
  |---|---|---|---|---|---|---|---|---|---|---|
  | running virtual machines (KVM) | yes (5) | no | no | no | no | no | no | no | no | no |
  | IOMMU, devices handed to a process safely (VFIO) | yes | no | no | yes (3) | no | - | no | no | by the platform | no |
  | suspend to RAM | yes | yes | yes | yes | no | - | no | no | no | yes |
  | kernel's code not writable, data not run | yes | yes | yes | yes | yes | yes | no (1) | no (1) | yes | yes |
  | single step for debuggers | yes | yes | no (2) | no (2) | yes | yes | no | no (2) | no (2) | no (2) |
  | power button | yes | yes | yes | ACPI | no | - | ACPI | no | no | no |
  | PCI hotplug by ACPI, batteries, the lid | yes | yes | - | (4) | - | - | (4) | - | - | - |
  | /sys/firmware: ACPI tables, SMBIOS (dmidecode) | yes | yes | - | yes | - | - | yes | - | - | - |
  | processes and threads at most (x86-64: 4096) | 4096 | 1024 | 1024 | 4096 | 4096 | 4096 | 4096 | 512 | 512 | 512 |

  (1) the kernel lies in a window of the CPU's that has no such rights, Linux's too. (2) the CPU has none; Linux's gdb puts breakpoints there.
  (3) found by the device tree only; with an IMSIC its owner must be trusted, as nothing checks who sent a message.
  (4) the same code, but QEMU has no such slots there to try it on.
  (5) a machine entered at EL2 with a GICv3; not a Raspberry Pi, whose controller is a GICv2.
- 2026-12-28: **the firmware's tables on aarch64, riscv64, loongarch64** (started by UEFI): /sys/firmware/acpi/tables and /sys/firmware/dmi, as on x86-64;
  SMBIOS also where the machine has a device tree. arch/common/firmware.c; efi_stub.c passes SMBIOS 3's entry point on in the tree ("rainyday,smbios").
  archtest's UEFI machines check each ACPI table's length and sum, and SMBIOS's maker. *Not there:* SMBIOS 2's entry point, tables after another kernel's
  start (no kexec), and dmidecode and acpidump themselves have not been run. RISC-V's machines under UEFI ran with the W^X image too.
- 2026-12-28: **the device gate and its IOMMU on aarch64**: ARM's SMMUv3 (arch/aarch64/smmu.c) behind dev/iommu.h, found by the device tree or ACPI's IORT.
  Stage 1 tables of 4 KiB pages, a two-level stream table; the kernel's devices pass through, one kept for the gate reaches nothing until it is owned, then
  only what its owner mapped. A message interrupt is translated too: each domain has the controller's page at 0x8000000 (Linux's place), which the owner can
  neither map nor unmap. With a GICv3's ITS any owner may have a device, as each message is checked for its sender; with GICv2 messages only one with
  CAP_SYS_RAWIO. A device the IOMMU does not cover is refused by the gate. Legacy interrupt lines work for the gate on aarch64. `iommu=off`.
  tools/vfiotest.sh ARCH=aarch64: DMA to a page mapped for reading and to one not mapped refused, message and line interrupts, by device tree and by UEFI
  with ACPI, with GICv3 and v2, and without an IOMMU; hibernation, suspend and hotplug (archtest's pci-its-smmu) with the SMMU on. QEMU only.
  *Not there:* the IORT's reserved ranges (RMR), a unit that does not snoop the caches is written for but not tried, SMMUv1 and v2, linear stream tables,
  64 KiB pages, the drivers' own library (drivers/) on aarch64, the reserved window in VFIO_IOMMU_GET_INFO, a forged interrupt tried on the ITS.
- 2026-12-28: **an NVMe disk on an interrupt line could stop for ever** (any CPU; seen on riscv64's pci-lines machine, 5 runs of 60): the interrupt of a
  command that was done before its submitter slept came during the next one and masked the line, which was unmasked only at a submission. Now before each sleep.
- 2026-12-28: **the device gate and its IOMMU on riscv64**: the RISC-V IOMMU as a device of the platform's (arch/riscv64/iommu.c; first-stage tables, Sv48 or
  Sv39). What it shares with the SMMU (domains, their tables, the tree's iommu-map, the page for message interrupts) is arch/common/iommu.c now.
  With a PLIC or an APLIC alone a device has only its line, and any owner may have it; with an IMSIC a device can raise any message interrupt: CAP_SYS_RAWIO.
  tools/vfiotest.sh ARCH=riscv64: IOMMU=1, IOMMU=imsic, with ARGS=intx, and none; archtest's imsic-iommu; hibernation and suspend with it on. QEMU only.
  *Not there:* an IOMMU that is a PCI function, ACPI's RIMT, a guest interrupt file for each gated device (which would confine its messages), riscv32.
- 2026-12-28: **the drivers' library on aarch64 and riscv64** (paused here): drivers/lib/confine.c gives its system call filter on every port's CPU (it had x86-64,
  aarch64 and ARM; on another a driver was not confined by calls, and said so); usbhid, vfiodev_test and confine_test build with tools/arch-cc.sh (OUT=build-ARCH).
  QEMU: vfiotest.sh LIB=1 ok on aarch64 (IOMMU=1, v2m) and riscv64 (IOMMU=imsic); usbtest.sh ARCH=aarch64 IOMMU=1 and ARCH=riscv64 IOMMU=imsic pass.
  *Open:* vfiotest.sh ARCH=riscv64 IOMMU=1 LIB=1 ARGS=intx fails in vfiodev_test ("the first driver could not take the device", "interrupt 0"): not looked into;
  that machine has no message interrupts, which the test asks for, so perhaps the test's; usbhid there is not tried either.
  *Not run:* usbtest.sh and vfiotest.sh LIB=1 on x86-64 after these changes; the filter on riscv32, loongarch64, ppc64le, s390x, MIPS and i686 (not even built).
  *Next:* those, then land; then hotplug by ACPI's Generic Event Device on aarch64; KVM last.
- 2026-12-29: the riscv64 case above: **the gate offered MSI-X on a machine that has no message interrupts**, the library took it and never tried the line. The gate now
  tells such a machine's MSI and MSI-X as none (dev/vfio.c messages_work); vfiodev_test unmasks the line after each interrupt. vfiotest.sh ARCH=riscv64 LIB=1 ok on
  all three interrupt controllers' machines, usbhid too (IOMMU=1); x86-64's vfiotest and usbtest (IOMMU=ir, as uid 150) ok.
  New unit test user/confinetest.c (the drivers' system call filter): ok on the eight ports beside aarch64 and riscv64, where confine_test ran. QEMU only.
  *Next:* hotplug by ACPI's Generic Event Device on aarch64; KVM last.
- 2026-12-29: **PCI hotplug by ACPI on aarch64** (the Generic Event Device's Notify, then _EJ0), for riscv64 and loongarch64 built in too: x86-64's slot code is
  acpi/hotplug.c now, batteries, the adapter and the lid acpi/power.c, on every port with the AML unit. A root bridge named by a string (ARM's tables) is
  known; a card put in gets its interrupt line written (arch/common/pci.c pci_line_set), so that one without message interrupts works.
  archtest's uefi-acpi-pcihp and uefi-acpi-pcihp-lines (a disk put in, read, pulled out, twice); x86-64's hotplugtest (pc, q35, native), diskhotplugtest and
  acpitest POWER=1 as before. QEMU only. *Not tried:* batteries and the lid on a port (QEMU's -acpitable is x86's); a bridge put in on aarch64.
  *Next:* KVM on aarch64.
- 2026-12-29: **/dev/kvm on aarch64** (ticket 0166's interface, Linux's for arm64), where the machine is entered at EL2 and has a GICv3. The kernel stays at EL1:
  boot.S leaves a small switcher at EL2 (hyp.S), whose own tables map nothing but itself and the vCPUs' pages; the kernel's tick is the physical timer there,
  as the virtual one is the guest's. kvm.c: 16 vCPUs of 64 bits, 40 bits of address, memory from the VMM's as it is touched, PSCI, both timers, the ID
  registers cut to what a guest may use (no SVE, SME, pointer authentication, PMU, breakpoints), the register list, irqfd, ioeventfd. vgic.c and vits.c:
  a GICv3 with message interrupts. The device gate's rules do not change.
  user/kvmarmtest.c (in units.sh's list; skipped without /dev/kvm: MACHINE=virt,virtualization=on,gic-version=3) and tools/archkvm.sh: Alpine's QEMU 11 with
  accel=kvm boots Alpine's Linux 7.3 and Rainyday, two CPUs each, a PCI disk read by message interrupts, the timer, power off. s4test.sh KVM=1: a guest before
  hibernation and one after. All of it emulated (QEMU's TCG): **no real CPU has run it**, so caches, errata and speed are not known.
  *Not there:* GICv2 (since: 2027-01-01, below), 32-bit guests, saving a running guest (no access to the controller's registers: QEMU refuses to migrate), huge pages in
  the second stage, dirty page logging (every page is said dirty, as on x86-64), SVE for guests, guest debugging, KVM on the other ports.
- 2026-12-30: before the release: the ten ports built from main (871b6755) and the unit tests touched since KVM run on each (QEMU): all pass but timertest where
  time_t has 32 bits (i686, ARMv7, ARMv6, MIPS), which was the test's INT64_MAX cut to -1: mended. aarch64 by pxx v457: 13 tests ok, kvmarmtest with them.
  A signal frame that cannot be written becomes a SIGSEGV for the program's handler on every port, as on x86-64 since 871b6755; sigtest checks it on all.
- 2026-12-30: **riscv32: huge pages, of 4 MiB** (an entry of Sv32's top table): mm.h's HUGE_SIZE is the arch's now (ARCH_HUGE_SHIFT, 21 unless layout.h says
  otherwise), for the frame allocator's blocks, MAP_HUGETLB, meminfo and hpage_pmd_size too. thptest reads the size and runs on riscv32; there 256 MiB written
  costs 12 us a page instead of 56, munmap 0.1 instead of 4 (emulated). 18 memory and process tests ok there with 2 CPUs, thptest on x86-64, i686, riscv64, aarch64.
- 2026-12-30: **riscv64: the IOMMU as a PCI function** ("riscv,pci-iommu" in the device tree, on PCI's first bus): registers in BAR 0, message registers its MSI-X
  table. After a suspend its BAR and MSI-X are put back before the other functions' (iommu_resume comes first). QEMU's riscv-iommu-pci: vfiotest.sh IOMMU=pci
  (messages and the line), archtest's imsic-iommu-pci, s4test and suspendtest (QEMU_EXTRA="-device riscv-iommu-pci,addr=1e.0"). QEMU only.
  *Not there:* behind a bridge (said, not used, its devices let through); with ACPI alone (since: 2027-01-01, below).
- 2027-01-01: **KVM on a machine with a GICv2** (as the Raspberry Pi 4's and 5's GIC-400 is): its guests have a GICv2 (KVM_DEV_TYPE_ARM_VGIC_V2, 8 CPUs at
  most), a GICv3 machine's a GICv3 as before. The distributor is emulated (vgic.c), messages kept by sender; the CPU interface is the hardware's (GICV), mapped
  into the guest; the list registers are memory (GICH), written and read by the kernel around the entry, hyp.S leaves the GICv3's alone. The distributor's and
  CPU interface's state can be set and read (QEMU does at each reset). Found by the device tree or ACPI's MADT. QEMU only: kvmarmtest on both versions, built
  by clang and by pxx, and by UEFI with ACPI; archkvm.sh MACHINE=virt,virtualization=on,gic-version=2 (Alpine's QEMU: Linux and Rainyday, 2 CPUs; Linux with 4).
  *Not there:* a GICv2 for guests of a GICv3 machine; no real board has run it.
- 2027-01-01: **riscv64: the IOMMU by ACPI** (the RIMT, both kinds: in memory and a PCI function): efi_acpi.c writes it and the iommu-map into the tree. It is
  opened after ACPI's namespace now (iommu_open, before the first driver): looked for earlier, an IOMMU on PCI had PCI's functions listed before their
  interrupt lines were known, and the network card had none. QEMU 10.2.1: archtest's uefi-acpi-iommu and uefi-acpi-iommu-pci; vfiotest.sh ARCH=riscv64 UEFI=1
  IOMMU=imsic, and IOMMU=pci with GATEAT=1f: QEMU's RIMT names only the functions after the IOMMU, one before it is refused by the gate. vfiotest.sh fails
  now when there is an IOMMU and no device behind it: it said PASS. *Not there:* more than a first interrupt line (not tried: QEMU names none), segments but 0.
- 2027-01-02: riscv32's panic with Smstateen and an IMSIC (2026-12-24, above) is QEMU's: in 10.2.1 `write_mstateen0h` (target/riscv/csr.c) does not
  take the bits SVSLCT, AIA and IMSIC, which `write_mstateen0` takes on 64 bits, so the firmware's permission is dropped without a word. Found by
  reading its source; nothing to do here, archtest.sh goes on leaving the extension off.
- 2027-01-02: **memory short, on every CPU** (found by a new soak test on i686; x86-64 had them too). (1) System calls failed at random (pipe2's ENFILE, fork's ENOMEM)
  with swap nearly empty: only a program's page fault reclaims, and faults could take the last frame. The kernel keeps 1/32 of the RAM (16 MiB at most) that
  programs' pages do not get (pmm.c, frame_alloc_user). (2) execve failed with E2BIG: uvm_access (exec, ptrace, /proc/PID/mem, core dumps) gave up where a fault
  makes room. (3) Huge pages never went to swap, so a machine full of them killed a program: split now, once small pages are not enough. reservetest.
  user/soaktest.c, started by tools/soak.sh: files on ext4, more memory than RAM, processes, TCP and threads at once, every byte checked, e2fsck after.
  Two minutes pass on x86-64 and i686 with 1 and 4 CPUs (KVM). *Not yet:* longer, and the other ports.
- 2027-01-02: io.max's wait and the time left of an interrupted sleep could wrap to centuries (found by reading; neither seen happening).
  loongarch64 stood still once in a full run, in iotest before its first line, one CPU, on a busy host: very probably io.max's wait. With the CPU held up
  for 12 ms between the two clock reads (put in by hand) the kernel of that run stands still at the same place, and the one with the fix goes on. The fixed one
  did 328 iotests without a stop (the old one 36, so that alone says little).
  Timing tests on a busy host: QEMU's `-icount shift=3,sleep=off` (one CPU, no KVM) ties the guest's clock to its instructions. cpuweighttest, conntest, cpumaxtest,
  cputimetest, psitest, futextest, sleeptest and iotest pass that way on eight ports (not tried on armv6); mips's conntest after its limit followed the CPU's speed.
- 2027-01-02: **found by the full lists of the eight other ports** (1cb7c569). (1) Big-endian (mips, s390x): "ip rule not from ..." was taken as "from ...", the
  rule's flags read and written as one byte. (2) Every partition scanned and every network interface made left its uevent's path behind when it went, one small
  block each, on every CPU; and sysfs's fixed texts had one table of 320 that only filled up (two for each new disk): both are the file's own now and go with it.
  keeptest: loop devices, partitions, BLKPG, TUN, 100 rounds each, nothing left. (3) futextest waited for ever for a thread it had not woken when the first came late.
  Free memory after each test of the whole list (units.sh MEM=1, i686): what goes is taken once and used again (the block cache, an eighth of the RAM; tables).
- 2027-01-02: **found by an hour of soaktest on ppc64le and by the full lists of armv6 and s390x.** (1) ppc64le: fork and exec gave ENOMEM with 7-9 MB free. A process's top table
  (64 KiB in a row) came only out of a whole 2 MiB block, and that allocator keeps to the reserve that programs' pages may not have. Now 64 KiB by itself when there is no
  block. reservetest has a crowd of 48 processes, half of them exec: it fails at once on the old kernel. (2) Every architecture: with no interface up at all but lo (or lo
  down too), the network's timers stood still: TCP_USER_TIMEOUT, keepalive and resending never happened, closed connections kept their memory (armv6's machine
  has no network card). sockopttest makes that state itself now. (3) /proc/meminfo's Shmem was always 0, sysinfo's sharedram too: the pages RAM files hold (tmpfs, memfd, shared
  memory), also part of Cached, not of MemAvailable; shmemtest (the same test on Linux agrees on Shmem and Cached). (4) coretest on s390x: the CPU tells a fault's page, not its address.
- 2027-01-02: **aslrtest's "heap at the same address in three runs" on aarch64 (2026-12-23) explained: the test's own.** It read the heap's end, which glibc there rounds up to
  2 MiB (for huge pages) before main: 16 places are left of 8192. 1500 runs gave it twice, at 0x1e00000 and 0xe00000. It reads the heap's start from maps now.
