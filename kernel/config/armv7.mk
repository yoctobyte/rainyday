# Profile armv7: a 32-bit ARM machine with LPAE and a device tree: QEMU's virt
# (Cortex-A7, A15). PCI and virtio over MMIO, a serial console. Not yet: more
# than one CPU, the vDSO, USB, a screen (0167).
ARCH            := arm
CONFIG_VIRTIO   := y
CONFIG_PCI      := y
CONFIG_AHCI     := y
CONFIG_NVME     := y
CONFIG_E1000    := y
CONFIG_MMU      := y
CONFIG_SYSFS    := y
CONFIG_FUSE     := y
CONFIG_KEYS     := y
CONFIG_INPUT    := y
CONFIG_SECCOMP  := y
CONFIG_NBD      := y
CONFIG_NFTABLES := y
CONFIG_PTRACE   := y
CONFIG_INVARIANTS := y
