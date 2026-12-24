# Profile microvm: x86-64 for Firecracker and QEMU's microvm machine:
# virtio over MMIO only, a serial console; no PCI, no screen, none of the
# PC's disk and network cards. Also the first proof that units switch off.
ARCH            := x86_64
CONFIG_VIRTIO   := y
CONFIG_MMU      := y
CONFIG_VDSO     := y
CONFIG_SYSFS    := y    # /sys (off: a sysfs mount is empty; it costs a microcontroller ~80 KB)
CONFIG_PTRACE   := y
CONFIG_COREDUMP := y    # core dumps: core_pattern, a file or a program (coredump.c; needs MMU and PTRACE)
