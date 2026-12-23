---
id: 0198
type: feature
area: fs
prio: 50
parent: 
blocked-by:
owner: rainyday-2
created: 2026-12-23
summary: no overlayfs: podman and Docker copy whole images (podman's vfs driver) instead of stacking layers
---

# 0198 overlayfs

podman works with its vfs storage driver (0191), which copies every layer
for every container: slow and large with real images. Its default, and
Docker's, is overlayfs (lowerdir, upperdir, workdir: copy up on write,
whiteouts, opaque directories).

Done when: mount -t overlay with several lower directories passes a unit
(copy up, whiteout, rename, an unlinked open file), and podman runs with
STORAGE_DRIVER=overlay.

## Log

- 2026-12-23: opened, from 0191's podman check.
- 2026-12-23: open -> working. taken by rainyday-2, on branch night
