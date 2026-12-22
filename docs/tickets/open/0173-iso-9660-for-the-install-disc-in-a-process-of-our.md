---
id: 0173
type: feature
area: fs
prio: 70
parent: 0171
blocked-by:
owner:
created: 2026-12-22
summary: a disc's ISO 9660 read by a process, not the kernel, without a rump build: part of the core the installer ships
---

# 0173 ISO 9660 for the install disc, in a process of our own

The kernel does not parse untrusted media (the owner, 0126), and the
install disc is one like any other. rumpfs reads ISO 9660, but is a rump
build: large, and not in the core Nodisx ships. Two ways:

- a small read-only ISO 9660 server of our own over FUSE (MIT, built by
  pxx, confined as rumpfs is): Rock Ridge names, files over 4 GB in
  several extents;
- or rumpfs shipped as a binary with NetBSD's notices, if its pxx build
  turns out small and simple enough.

The first looks better: one more small program in the core. It must find
the disc by its label, on sr0 or on a stick.

Done when: the program, built by pxx, mounts a DVD-size ISO from
/dev/sr0 and from a stick, every file's checksum right, and damaged
images give errors, not crashes.

## Log

- 2026-12-22: opened.
