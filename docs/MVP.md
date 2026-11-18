# Rainyday MVP

**Goal.** A live image, built from source by pxx alone, that boots in the
common virtual machines (QEMU/KVM, VirtualBox and the microVMs; VMware
after the MVP),
runs an unmodified Alpine userland on all the CPUs it is given, installs
itself to a virtual disk with the user's consent, and can rebuild itself
(kernel and pxx) on itself.

Real PCs are a later target (decided 2026-11-13). Real VMware moved past the
MVP (decided 2026-11-14): its devices are covered as QEMU emulates them, and
the hypervisor itself waits on a download only the owner can make.

## Acceptance criteria

Each is a test that can be run; the table is the tracker.

| # | Criterion | State |
|---|---|---|
| 1 | Kernel and tools built by pxx; gcc and clang only as cross-checks | done |
| 2 | A bootable live image (ISO, BIOS and UEFI) with the kernel, a BusyBox/Alpine userland with its source, and the installer | done in QEMU (docs/live.md): the live ISO boots by BIOS and UEFI, installs to a SATA disk, which then boots by BIOS and UEFI, and again when moved to a virtio disk (root by UUID); the image carries Rainyday's sources and a list of every Alpine package with its version, licence and aports commit |
| 3 | Boots and works in QEMU/KVM with virtio devices, and with the devices VirtualBox and VMware present (AHCI disk; e1000, e1000e or vmxnet3 network), first as emulated by QEMU, then in real VirtualBox (real VMware: after the MVP) | QEMU: virtio (legacy and 1.x, MSI-X), AHCI, e1000, e1000e (Alpine on each); cloud-hypervisor: Alpine on 4 CPUs (PVH direct boot, virtio 1.x with MSI-X); QEMU microvm: Alpine on 4 CPUs with a virtio-mmio disk and network (no PCI, PIT or PIC); Firecracker: Alpine on 4 CPUs (virtio-mmio disk; no PCI, PIT or CMOS clock); QEMU NVMe (MSI-X); VirtualBox 7.2 (on borg): the live ISO installs to an AHCI disk (UEFI) that then boots by UEFI and BIOS, and to an NVMe disk that boots by UEFI (its BIOS cannot boot NVMe), e1000 network in each; vmxnet3 (no public specification: deferred); VMware's devices as QEMU emulates them (VMware SVGA, vmport, e1000, AHCI, NVMe): the live ISO boots by UEFI to its shell with the console on the SVGA screen; done; real VMware after the MVP (owner's decision, 2026-11-14; Workstation's download needs a Broadcom account) |
| 4 | Uses all the CPUs it is given (SMP: APIC, ACPI tables) | done: both kernels (gcc, pxx) pass the full regression at 4 CPUs |
| 5 | Unmodified Alpine: `apk add`, ssh in, a C compiler, a few common services | done (QEMU) |
| 6 | The installer partitions a disk, installs, and the machine boots from it; GPLv2 drivers only as source, built on the machine after consent (see PROVENANCE.md) | done: QEMU (GPT, BIOS and UEFI) and VirtualBox (AHCI and NVMe); VMware after the MVP |
| 7 | Self-hosting: on Rainyday, pxx rebuilds pxx (byte-identical) and the Rainyday kernel, and that kernel boots | done: pxx byte-identical (tools/selfhost.sh); the kernel built on Rainyday by Alpine's make and pxx (-j4, 19 s) is byte-identical to the host's build, and boots (tools/kernelhost.sh) |
| 8 | Stability: the full regression green, and a stress run (parallel builds, many processes) of several hours with no panic | regression: done; stress: an hour of rebuilding the kernel on Rainyday from clean with processes churning beside it (119 builds, all byte-identical, memory flat) after fixing the leaks it found; then four hours of it (2026-11-14, the pxx-built kernel): 438 builds, 0 bad, free memory flat (kernel small blocks grow some 24 per build: deleted directories are kept) |

## Out of scope for the MVP

Real hardware; real VMware (its devices are in, as QEMU emulates them); vmxnet3; graphics and a desktop; Wi-Fi, sound, USB beyond what a VM
needs; the ESP32; cgroups, io_uring and user namespaces.

## Order of work

1. SMP: the local APIC and I/O APIC, the ACPI tables (MADT), the other
   CPUs started, and the kernel's locking made safe for them.
2. Booting from an image: GRUB (multiboot) on a hybrid ISO, BIOS and
   UEFI; a console on the VGA text screen or framebuffer as well as serial.
3. The devices of the other hypervisors: AHCI, e1000/e1000e (and
   vmxnet3). These have public specifications and are small; they are
   written from the specifications. A compatibility layer for reusing BSD
   drivers comes with the real-hardware target.
4. The live image and the installer.
5. The kernel built on Rainyday; the stress run; then the real hypervisors.
