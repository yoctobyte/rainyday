---
id: 0057
type: feature
area: fs
prio: 35
parent: 0051
blocked-by:
owner:
created: 2026-11-19
summary: the in-kernel ext2/ext4 stays the default; a filesystem in a user process (rump's, or our own ext code built for user space) as an option per mount, for an untrusted image or when isolation matters more than speed
---

# 0057 A filesystem in user space, as an option

The owner (2026-11-19): user-space drivers cost performance, and ext
already lives in the kernel, so moving it out is optional, not the plan.
Why have it at all: the isolation core's guarantees hold only if the rest
of the kernel does not write outside its objects (0051); a filesystem
parsing a hostile image (0028) is the likeliest place for that, and in a
process its worst is its own crash. Shape: a mount option or a separate
fstype (Linux's FUSE protocol is the natural ABI: fuse2fs, rump's
puffs/p2k run unchanged), the in-kernel ext the default.

Done when: an ext4 image mounted through a user process (FUSE: fuse2fs or rump p2k) passes the fs tests; the in-kernel ext the default; the cost measured and in the docs.

## Log

- 2026-11-19: opened.
