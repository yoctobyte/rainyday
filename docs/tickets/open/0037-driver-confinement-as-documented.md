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
