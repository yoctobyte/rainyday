---
id: 0222
type: feature
area: block
prio: 50
parent: 0216
blocked-by:
owner: rainyday
created: 2026-12-26
summary: discard (TRIM, UNMAP, Deallocate): the block layer's blk_discard and BLKDISCARD, virtio-blk, NVMe, AHCI and loop; then swap's discard and ext2's FITRIM (fstrim)
---

# 0222 discard: telling a disk which blocks hold nothing

What and why. An SSD (and a thin disk image: QEMU's discard=unmap, a
loop file) only knows a block is free when it is told: without that its
free space shrinks, writes slow down (the SSD's garbage collection), and
a disk image never gets smaller. Nothing told it before: no discard in
the block layer at all.

Done when:
- the block layer: blk_discard(d, sector, n) (whole granules only, split
  at the disk's most per call); BLKDISCARD on a device open for writing
  (EBUSY while mounted or swapped on), BLKDISCARDZEROES 0, BLKSECDISCARD
  refused; /sys/block/X/queue/discard_max_bytes, discard_granularity
  (0: none), as Linux; blkdiscard works.
- drivers: virtio-blk (VIRTIO_BLK_F_DISCARD, T_DISCARD), NVMe (Dataset
  Management, Deallocate, when ONCS says so), AHCI (DATA SET MANAGEMENT
  with TRIM, when IDENTIFY's word 169 says so), loop (a hole punched in
  its file).
- swap: swapon's SWAP_FLAG_DISCARD (the area once at swapon; freed disk
  slots in runs after, by kswapd0).
- ext2/ext4: FITRIM (fstrim) over the free blocks.

## Log
- 2026-12-26: the block layer (blk_discard: whole granules, split at the
  disk's most; BLKDISCARD on a descriptor open for writing, EBUSY while
  mounted, swapped on or a partition held; BLKSECDISCARD EOPNOTSUPP;
  queue/discard_max_bytes, discard_max_hw_bytes, discard_granularity);
  virtio-blk (F_DISCARD, T_DISCARD, the config's limits), NVMe (Dataset
  Management with AD, when ONCS bit 2), AHCI (DATA SET MANAGEMENT TRIM,
  IDENTIFY words 169 and 105), loop (a hole punched in its file; over a
  disk, that disk told). Swap: SWAP_FLAG_DISCARD (and _ONCE, _PAGES, as
  Linux): the area at swapon; a freed slot whose page was on the disk
  marked, kswapd0 discards the marked free runs once 256 are (held while
  the disk works, counted as I/O; a slot taken again loses its mark).
  user/discardtest (units, x86-64: QEMU's three kinds with discard=unmap):
  each reads zeros where discarded, the rest as written; the loop's file
  4 MiB smaller; the refusals; swap: 0 pages hold anything after swapon,
  2048 with a process's pages out, 0 once it is gone. Still: ext2's FITRIM.
