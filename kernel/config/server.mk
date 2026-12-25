# server: a headless machine (the gate host's first step, ticket 0163's
# Part 2): pc's units without the desktop's. No GPU drivers' /dev/dri and
# /dev/dri-host, no /dev/fb0, no NT personality (rulsw), no usbfs for
# rumpusb, no /dev/kvm. The screen console and the keyboard stay (a server
# is still looked at), and USB through usbhid (nbd, input) too.
#   make PROFILE=server
# Profile pc: an x86-64 PC or virtual machine. Every unit on.
# A unit is on with "y"; anything else (or absent) leaves it out.
ARCH            := x86_64
CONFIG_SCREEN   := y    # the console on the screen (framebuffer or VGA text) and the PS/2 keyboard
CONFIG_PCI      := y    # PCI devices (needed by AHCI, NVMe, e1000; virtio uses it when there)
CONFIG_VIRTIO   := y    # virtio disks and network (PCI and MMIO transports)
CONFIG_AHCI     := y    # SATA disks
CONFIG_NVME     := y    # NVMe disks
CONFIG_NBD      := y    # network block devices (/dev/nbdN): disks served by a process (USB storage)
CONFIG_E1000    := y    # Intel e1000/e1000e network
CONFIG_SECCOMP  := y    # seccomp(2), PR_SET_SECCOMP
CONFIG_FB       := n    # /dev/fb0 over the boot framebuffer
CONFIG_INPUT    := y    # input devices: /dev/input/eventN (evdev), /dev/uinput
CONFIG_VFIO     := y    # the device gate: PCI devices handed to driver processes (VFIO); needs PCI
CONFIG_DRI      := n    # /dev/dri served by a process (a GPU driver in user space: dev/dri.c, docs/gpu.md)
CONFIG_VDSO     := y    # the vDSO: clock_gettime, gettimeofday and time without a system call (vdso.c, ticket 0096)
CONFIG_NTSYNC   ?= n    # /dev/ntsync: NT's waitable objects in the kernel, Linux's interface (Wine, NOT; ntsync.c, ticket 0085); off by default
CONFIG_KVM      := n    # /dev/kvm on VT-x: QEMU, libvirt, Firecracker run guests (arch/x86_64/kvm.c, ticket 0166)
CONFIG_RULSW    := n    # NT processes: their system calls forwarded to NOT, a userland server (/dev/rulsw; rulsw.c, ticket 0083)
CONFIG_USBFS    := n    # Linux's usbfs (/dev/bus/usb) served by a process (rumpusb: NetBSD's USB stack; dev/usbfs.c)
CONFIG_AML      := y    # the ACPI namespace (AML): PCI interrupt routing, the power button, sleep states
CONFIG_IOMMU    := y    # Intel VT-d: gated devices confined to their owner's memory
CONFIG_MMU      := y    # paging: protected processes, fork with copy-on-write, mmap (off: no MMU, ESP32)
CONFIG_FUSE     := y    # filesystems served by a process: /dev/fuse (fuse2fs, ntfs-3g; fs/fuse.c)
CONFIG_OVERLAY  := y    # overlayfs: containers\' layers (podman, Docker; fs/overlay.c)
CONFIG_BPFDEV   := y    # bpf(2) for cgroups' device programs (runc, crun, systemd's DeviceAllow=; bpfdev.c)
CONFIG_MEMCG    := y    # the cgroup memory controller (docker --memory, MemoryMax=; memcg.c)
CONFIG_SWAP     := y    # swap: zram (compressed pages in RAM) and swapon(2); programs\' private pages put out when memory runs short (mm/swap.c; needs MMU)
CONFIG_SYSFS    := y    # /sys (off: a sysfs mount is empty; it costs a microcontroller ~80 KB)
CONFIG_PTRACE   := y    # ptrace(2): debuggers, strace
CONFIG_COREDUMP := y    # core dumps: core_pattern, a file or a program (coredump.c; needs MMU and PTRACE)
CONFIG_KEYS     := y    # keyrings: add_key, request_key, keyctl (systemd's session keyrings, cryptsetup; keys.c)
CONFIG_NFTABLES := y    # nftables: an IPv4 packet filter (nft, firewalls; net/nft.c)
CONFIG_INVARIANTS := y  # invariants=N: the core's invariants checked as it runs (mm/invariants.c; needs MMU)
CONFIG_NPROC    := 4096     # the process table: 19.5 MB; scans stop at the most used at once, the run queue keeps scheduling off the table (0043)
