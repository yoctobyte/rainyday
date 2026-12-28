# Profile armv7: a 32-bit ARM machine with LPAE and a device tree: QEMU's virt
# (Cortex-A7, A15). PCI and virtio over MMIO, a serial console and a screen.
ARCH            := arm
CONFIG_VIRTIO   := y
CONFIG_PCI      := y
CONFIG_AHCI     := y
CONFIG_NVME     := y
CONFIG_E1000    := y
CONFIG_MMU      := y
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
CONFIG_SECCOMP  := y
CONFIG_NBD      := y
CONFIG_NFTABLES := y
CONFIG_PTRACE   := y
CONFIG_COREDUMP := y    # core dumps: core_pattern, a file or a program (coredump.c; needs MMU and PTRACE)
CONFIG_VDSO     := y
CONFIG_INVARIANTS := y
CONFIG_NPROC    := 1024     # the process table, threads included (5 MB)
