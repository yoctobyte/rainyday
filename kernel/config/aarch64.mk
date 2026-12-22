# Profile aarch64: a 64-bit ARM machine with a device tree: QEMU's virt.
# virtio over MMIO, a serial console. Not yet: PCI and what needs it (0167),
# ACPI, a screen.
ARCH            := aarch64
CONFIG_VIRTIO   := y
CONFIG_MMU      := y
CONFIG_VDSO     := y
CONFIG_SYSFS    := y
CONFIG_FUSE     := y
CONFIG_KEYS     := y
CONFIG_INPUT    := y
CONFIG_PTRACE   := y
CONFIG_SECCOMP  := y
CONFIG_NBD      := y
CONFIG_NFTABLES := y
CONFIG_INVARIANTS := y
