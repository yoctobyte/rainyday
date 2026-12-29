# Profile aarch64: a 64-bit ARM machine with a device tree: QEMU's virt.
# PCI and virtio over MMIO, a serial console.
ARCH            := aarch64
CONFIG_VIRTIO   := y
CONFIG_PCI      := y
CONFIG_AHCI     := y
CONFIG_NVME     := y
CONFIG_E1000    := y
CONFIG_VFIO     := y    # the device gate: PCI devices handed to driver processes (VFIO)
CONFIG_IOMMU    := y    # ARM SMMUv3: gated devices confined to their owner's memory
CONFIG_KVM      := y    # /dev/kvm where the machine is entered at EL2 and has a GICv3 (arch/aarch64/kvm.c)
CONFIG_AML      := y    # ACPI machines: virtio in memory, PCI interrupt lines, I/O ports
CONFIG_MMU      := y
CONFIG_VDSO     := y
CONFIG_SYSFS    := y
CONFIG_FUSE     := y
CONFIG_OVERLAY  := y    # overlayfs: containers\' layers (podman, Docker; fs/overlay.c)
CONFIG_BPFDEV   := y    # bpf(2) for cgroups' device programs (runc, crun, systemd's DeviceAllow=; bpfdev.c)
CONFIG_MEMCG    := y    # the cgroup memory controller (docker --memory, MemoryMax=; memcg.c)
CONFIG_SWAP     := y    # swap: zram (compressed pages in RAM) and swapon(2); programs\' private pages put out when memory runs short (mm/swap.c; needs MMU)
CONFIG_KEYS     := y
CONFIG_INPUT    := y
CONFIG_SCREEN   := y    # the console on the loader's framebuffer (or a display driver's), and keyboards
CONFIG_FB       := y    # /dev/fb0
CONFIG_DRI      := y    # /dev/dri, served by a process
CONFIG_USBFS    := y    # /dev/bus/usb, served by a process
CONFIG_PTRACE   := y
CONFIG_COREDUMP := y    # core dumps: core_pattern, a file or a program (coredump.c; needs MMU and PTRACE)
CONFIG_SECCOMP  := y
CONFIG_NBD      := y
CONFIG_NFTABLES := y
CONFIG_INVARIANTS := y
CONFIG_NPROC    := 4096     # the process table, threads included, as on a PC (19.5 MB)
