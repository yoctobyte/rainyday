# Profile riscv32: a 32-bit RISC-V machine with an MMU (Sv32), a device tree and SBI
# firmware: QEMU's virt. As riscv64's.
ARCH            := riscv32
CONFIG_VIRTIO   := y
CONFIG_PCI      := y
CONFIG_AHCI     := y
CONFIG_NVME     := y
CONFIG_E1000    := y
CONFIG_MMU      := y
CONFIG_VDSO     := y
CONFIG_SYSFS    := y
CONFIG_FUSE     := y
CONFIG_OVERLAY  := y
CONFIG_BPFDEV   := y
CONFIG_MEMCG    := y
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
