# Profile s390x: a 64-bit IBM Z machine (z13 or newer), big-endian: QEMU's
# s390-ccw-virtio. The console is the service processor's. No PCI (0167).
ARCH            := s390x
CONFIG_MMU      := y
CONFIG_VIRTIO   := y
CONFIG_VDSO     := y
CONFIG_SYSFS    := y
CONFIG_FUSE     := y
CONFIG_DRI      := y
CONFIG_SCREEN   := y
CONFIG_FB       := y
CONFIG_INPUT    := y
CONFIG_KEYS     := y
CONFIG_PTRACE   := y
CONFIG_COREDUMP := y    # core dumps: core_pattern, a file or a program (coredump.c; needs MMU and PTRACE)
CONFIG_SECCOMP  := y
CONFIG_NBD      := y
CONFIG_NFTABLES := y
CONFIG_INVARIANTS := y
CONFIG_OVERLAY  := y
CONFIG_BPFDEV   := y
CONFIG_MEMCG    := y
CONFIG_SWAP     := y    # swap: zram (compressed pages in RAM) and swapon(2); programs\' private pages put out when memory runs short (mm/swap.c; needs MMU)
CONFIG_NPROC    := 4096     # the process table, threads included, as on a PC (19.5 MB)
