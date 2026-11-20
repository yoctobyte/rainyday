---
id: 0037
type: bug
area: gate
prio: 70
parent: 0016
blocked-by:
owner:
created: 2026-11-18
summary: The docs promise each driver its own mount namespace and user; nothing calls unshare(CLONE_NEWNS), and all usbhid instances share one uid. Seccomp lists are the only wall against mremap (C7).
---

# 0037 Driver confinement as documented

Audit item 10 of the device review. `drivers/lib/confine.c`,
`drivers/usbhid/usbhid.c:199`.

- `confine_become`: a mount namespace with nothing but what the driver
  needs (or an empty root), then the uid drop, no-new-privs, seccomp.
- A uid per instance (`drv-usb.N`) where practical, or no signals between
  instances.
- Review each driver's seccomp list against what it really calls; keep it
  minimal, and note the list in the driver's header.
- The vfio fd: `CAP_SYS_RAWIO` is checked at open only; say so in
  `docs/userland-drivers.md`, or re-check per operation in no-IOMMU mode.

Done when: 0039's tests run inside the real confinement and fail to: open a file, signal a sibling driver, mremap a BAR, ptrace anything.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-20: confine_become (drivers/lib/confine.c): a mount namespace of its own with an empty read-only tmpfs root (chroot after mount: pivot_root cannot move an initramfs root), then ids, no-new-privs, seccomp; tgkill in the filter only to its own tgid, so instances sharing drv-usb cannot signal each other (instead of a uid per instance). Seccomp lists reviewed and written in usbhid.c and rumpnic.c headers (usbhid: pause dropped, used only before confinement; the rest needed by glibc or pxx's libc). docs/userland-drivers.md: confinement as built, CAP_SYS_RAWIO checked at open only, isolation groups. Test drivers/lib/confine_test.c (tools/vfiotest.sh LIB=1): a confined driver holding a gated NVMe cannot open a file, signal a same-uid sibling, mremap its BAR, ptrace or process_vm_readv; ok on gcc and pxx kernels (gcc and pxx builds), IOMMU=ir and none; with the old confine.c it fails (files open, tgkill kills the sibling). usbtest xhci/uhci/ohci/companion/IOMMU=ir with -u 150 and rumpnictest e1000, igb -u 150, pcnet IOMMU=1 BIND=1 -u 150 pass on both kernels. Left: rump's threads, started before confinement, keep the old root (root is per thread after unshare, as on Linux): only the filter walls them.
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059
