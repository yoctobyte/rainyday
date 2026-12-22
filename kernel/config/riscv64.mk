# Profile riscv64: a 64-bit RISC-V machine with a device tree and SBI firmware: QEMU's virt.
# PCI and virtio over MMIO, a serial console. Not yet: USB, a screen, ACPI,
# an IOMMU and with it the device gate (0167).
ARCH            := riscv64
CONFIG_VIRTIO   := y
CONFIG_PCI      := y
CONFIG_AHCI     := y
CONFIG_NVME     := y
CONFIG_E1000    := y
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
