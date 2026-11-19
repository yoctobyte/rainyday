---
id: 0057
type: feature
area: fs
prio: 60
parent: 0051
blocked-by:
owner:
created: 2026-11-19
summary: ext2/ext4 moves to a user process (the plan); the in-kernel ext stays as an option (a config or mount choice) where it can
---

# 0057 ext in user space; in the kernel as an option

The owner (2026-11-19, corrected): move ext to user space; keep the
in-kernel ext as an option too, if possible (performance). Why: the isolation core's guarantees hold only if the rest
of the kernel does not write outside its objects (0051); a filesystem
parsing a hostile image (0028) is the likeliest place for that, and in a
process its worst is its own crash. Shape: a mount option or a separate
fstype (Linux's FUSE protocol is the natural ABI: fuse2fs, rump's
puffs/p2k run unchanged); the user-space ext the default, the in-kernel
one kept as a CONFIG option or a mount choice.

Done when: an ext4 image mounted through a user process (FUSE: fuse2fs or rump p2k) passes the fs tests and is the default; the in-kernel ext still builds and passes as the option; the cost measured and in the docs.

## Log

- 2026-11-19: opened.
