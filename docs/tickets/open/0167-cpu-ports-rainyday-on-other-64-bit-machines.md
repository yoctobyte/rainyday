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
