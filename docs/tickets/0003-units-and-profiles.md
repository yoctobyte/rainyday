# 0003 Units and profiles in the build

State: open

The Makefile chooses whole files per unit (`ARCH`, `PROFILE`, Linux's
`obj-$(CONFIG_X)` pattern); a generated or hand-kept `config.h` per
profile defines `CONFIG_*`; each unit's header gives inline stubs when
off. First units: PCI, ACPI, AHCI, NVMe, e1000, virtio, namespaces,
seccomp, ptrace, ext2/3/4, networking, the screen console.

Done when: `make PROFILE=pc` gives today's kernel; switching a unit off
builds and boots (minus that feature); no `#ifdef CONFIG_` in `.c` bodies
except with a comment.
