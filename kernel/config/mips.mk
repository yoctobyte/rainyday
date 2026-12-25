# Profile mips: a 32-bit big-endian MIPS machine: QEMU's Malta with a 24Kc
# or 24Kf. PCI and virtio, a serial console; no display driver, no USB (its
# drivers read their structures as a little-endian CPU does: 0167).
ARCH            := mips
CONFIG_VIRTIO   := y
CONFIG_AHCI     := y
CONFIG_NVME     := y
CONFIG_E1000    := y
CONFIG_PCI      := y
CONFIG_MMU      := y
CONFIG_SYSFS    := y
CONFIG_FUSE     := y
CONFIG_OVERLAY  := y
CONFIG_BPFDEV   := y
CONFIG_MEMCG    := y
CONFIG_SWAP     := y    # swap: zram (compressed pages in RAM) and swapon(2); programs\' private pages put out when memory runs short (mm/swap.c; needs MMU)
CONFIG_KEYS     := y
CONFIG_INPUT    := y
CONFIG_SCREEN   := y
CONFIG_FB       := y
CONFIG_DRI      := y
CONFIG_USBFS    := y
CONFIG_SECCOMP  := y
CONFIG_NBD      := y
CONFIG_NFTABLES := y
CONFIG_PTRACE   := y
CONFIG_COREDUMP := y    # core dumps: core_pattern, a file or a program (coredump.c; needs MMU and PTRACE)
CONFIG_VDSO     := y
CONFIG_INVARIANTS := y
