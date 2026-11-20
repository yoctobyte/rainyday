---
id: 0035
type: bug
area: gate
prio: 70
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: The owner can clear INTx-disable and storm a shared line, rewrite a bridge's windows, or put the device in D3/FLR and leave its BARs at 0.
---

# 0035 Config space: the kernel keeps what is the kernel's

Audit Medium "device gate". `dev/vfio.c:612-657`.

- Command bit 10 (INTx disable) virtualised, as vfio-pci does.
- Header type other than 0 (bridges) refused at gate time.
- PM control and PCIe FLR through config space virtualised, BARs restored
  after a reset the owner causes.

Done when: 0039's tests: the owner's writes to these bits do not reach the device (or are followed by a restore), and a shared-line storm cannot be made.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-20: Fixed in kernel/dev/vfio.c: command bit 10 virtual (the device's is the kernel's; with INTx on, the owner's write masks/unmasks as vfio-pci); header type other than 0 refused at gate time (gate_add, vfio_bind EINVAL; vfio_init no longer indexes by ngates); PMCSR power state virtual (device stays D0); Initiate FLR in Device Control or Advanced Features control does the kernel's reset (irqs off, BARs and header put back). Also VFIO_DEVICE_RESET issued the FLR before reset() saved the header, so it put back zeroed BARs: now checked with can_flr, not started. New /sys/bus/pci/devices/*/config (read-only, 64 bytes without CAP_SYS_ADMIN, as Linux) so the test sees the device's own registers. Tests: user/vfiotest.c checks each against sysfs (fails on the old kernel: INTx cleared, D3 reached and BAR gone, BAR 0 = 0 after FLR and after VFIO_DEVICE_RESET); tools/vfiotest.sh adds a pci-bridge to vfio-pci.ids and wants it refused. All five variants pass on gcc and pxx. Not done: other Device Control fields (MPS/MRRS) and Link Control pass through; MSI-X state is not restored after the owner's FLR (interrupts are turned off; the owner sets them again).
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059
