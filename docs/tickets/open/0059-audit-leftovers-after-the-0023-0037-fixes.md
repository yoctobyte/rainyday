---
id: 0059
type: hardening
area: security
prio: 40
parent: 0015
blocked-by:
owner:
created: 2026-11-20
summary: smaller things the fixing agents saw outside their tickets, not yet done
---

# 0059 audit leftovers after the 0023-0037 fixes

The agents fixing 0023-0037 (2026-11-20) listed what they saw outside their
scope. The cheap ones were done at the merge (0031's log). These are left,
each small, none known to be exploitable as is:

- /proc access checks use the real ids where Linux uses fsuid (procfs.c).
- protected_fifos / protected_regular (0029 did symlinks and hardlinks).
- TIOCSPGRP from a background process: no SIGTTOU; TIOCSCTTY: no read check.
- ext2/4: extent writes against a concurrent truncate (the lock is dropped
  while a block reads); blocks claimed twice and bitmap/count mismatches
  are not cross-checked (0028 checks each structure alone).
- rumpnic's threads keep the root they had before confine_become (0037);
  harmless while the root is the empty one, but they should follow.
- VFIO: MSI-X table not restored after an owner-triggered FLR; Device
  Control / Link Control fields not virtualised beyond FLR (0035).
- A read-only region with a DMA-pinned page: mprotect to writable then a
  write fault (0056's shared_frame path) — check it copies correctly.
- mincore walks page by page (slow on huge ranges, not a security issue).
- Symlink nesting is 8 (Linux 40 in all, nested less): kept, by choice.
- ext2_mount failure paths: checked 2026-11-20, no leak (the block cache
  is one global pool; f freed on each path) — struck.

Done when: each item fixed with a test, or rejected here with a reason.

## Log

- 2026-11-20: opened.
