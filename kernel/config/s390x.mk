# Profile s390x: a 64-bit IBM Z machine (z13 or newer), big-endian: QEMU's
# s390-ccw-virtio. The console is the service processor's. No PCI (0167).
ARCH            := s390x
CONFIG_MMU      := y
CONFIG_VDSO     := y
CONFIG_SYSFS    := y
CONFIG_FUSE     := y
CONFIG_KEYS     := y
CONFIG_PTRACE   := y
CONFIG_SECCOMP  := y
CONFIG_NBD      := y
CONFIG_NFTABLES := y
CONFIG_INVARIANTS := y
