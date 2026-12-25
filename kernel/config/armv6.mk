# Profile armv6: a Raspberry Pi 1 or Zero (BCM2835, ARM1176) with its device
# tree: QEMU's raspi0. A serial console, the firmware's screen, an SD card,
# its USB through a driver process (drivers/usbhid).
ARCH            := armv6
CONFIG_MMU      := y
CONFIG_SDHCI    := y    # the SD card (dev/sdhci.c)
CONFIG_VFIO_PLATFORM := y    # its USB controller, handed to a driver process (dev/vfio_platform.c)
CONFIG_SYSFS    := y
CONFIG_FUSE     := y
CONFIG_OVERLAY  := y    # overlayfs: containers\' layers (podman, Docker; fs/overlay.c)
CONFIG_BPFDEV   := y    # bpf(2) for cgroups' device programs (runc, crun, systemd's DeviceAllow=; bpfdev.c)
CONFIG_MEMCG    := y    # the cgroup memory controller (docker --memory, MemoryMax=; memcg.c)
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
CONFIG_INVARIANTS := y
