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
- 2026-12-26: FITRIM (fstrim) on ext2/ext3/ext4: a fs op (trim); each
  group's free runs under its allocation lock, only blocks a file may
  hold (data_ok: a damaged bitmap never sends metadata), a never-written
  group (BLOCK_UNINIT) trimmed without building its bitmap (nothing
  written); root's (EPERM), EOPNOTSUPP on a disk that cannot, EROFS
  read-only; the range's len back as the bytes told. discardtest: an
  ext4 with an 8 MiB file deleted: 11 MiB told, 2107 pages holding
  anything before, 59 after, the other file as written. Done.
  Not done (not asked): ext4's -o discard (online, at each free).
- 2026-12-26: ext2/ext4 -o discard (online; nodiscard): a freed block
  joins one run under the allocation lock, told when the run breaks, at
  the end of a truncate, delete or punch, at FITRIM and umount, and before
  any block of it is handed out again (so a block is never told once it
  has a new owner); a disk that cannot be told: the mount fails
  (EOPNOTSUPP); /proc/mounts and mountinfo say discard. discardtest: a
  deleted 4 MiB file's blocks hold nothing at once (1083 pages to 59); 200
  files made and 180 deleted at once, a file over just-freed blocks: all
  as written after a remount; nodiscard. Not done: remount -o discard
  (only at mount).
- 2026-12-27: -o discard told a freed block at once, while what let it go
  (the inode, extent and bitmap blocks: written only at fsync, sync and
  umount) was still old on the disk: after a power cut a file pointed at
  blocks the disk had dropped (tools/cuttest.sh, not landed yet: "invalid
  extent node" in 3 cuts of 6). Now the runs are queued and told by
  discard_commit once no truncate, delete or punch is half way: the
  disk's dirty blocks written, its cache flushed, then the queue (those
  blocks not handed out meanwhile); a queued block handed out again
  leaves the queue. Committed at fsync, sync, FITRIM, umount and when the
  queue is long. On the way: sync(2) shared syncfs's case and took its
  first register for an fd (EBADF, nothing synced, whenever it was not
  one: glibc's sync() ignores it). discardtest: the deleted file's blocks
  told after the sync, not before; truncated after fsync and remounted,
  with and without discard; sync() with -1 there.
- 2026-12-27: tools/cuttest.sh (user/cutchurntest.c): power cuts in the
  middle of discard and swap-file writes, ext4 with no journal, 8 rounds;
  e2fsck must find no block in two files, every file fsynced must read
  back as written (those cut short after their fsync: any length, every
  byte left right). It found, with and without -o discard: a block a
  truncate let go of handed to another file at once and written before
  the truncated inode, so after the cut that file held the other's bytes
  (2 files of 726; once two files claimed one block). Now every freed
  block (not only with -o discard) waits in the queue till a commit has
  written what let it go; the allocator passes them by; with only queued
  blocks left it commits, or if it cannot then takes them all the same
  (no ENOSPC with room: discardtest fills, empties and refills at once).
  cuttest: 8 cuts with and without discard, 0 wrong of 464 and 317. The
  churn makes fewer files in the time (a commit writes the metadata
  first). Left: no periodic writeback (bdflush, next).
- 2026-12-27: bdflush (dev/bcache.c, from rainyday-2's find: a 6 h gcc
  build's directory entries were never written): nothing reached a disk
  but at sync, fsync, umount or when the cache wanted the buffer. Now a
  kernel thread writes what has been dirty 30 s, looking every 5 s (as
  Linux's dirty_expire 3000 and dirty_writeback 500 centisecs), and
  commits ext2's freed blocks every 30 s. flushtest: a file's data and a
  directory's entry on the disk by themselves (33 s), nothing synced.
  Quick list 180/181 (smaptest's "ok;" line, as before), fs units 11/11,
  cuttest 6 cuts ok, i686 aarch64 riscv64 esp32s3 build. Not yet: the
  pages of shared mappings (written at sync, fsync and munmap only).
- 2026-12-27: shared mappings' pages written by bdflush too (before: only
  at msync, fsync, munmap and sync). A file's shared page is mapped
  read-only till written: the write fault marks it (fs_page_dirtied: a
  bit per page, the file on a list, held); fork and mprotect give no
  write access to such a page without that fault. Every 30 s bdflush
  takes each listed file: its marked frames held, the marks cleared, the
  pages write-protected in every mapping (a write meanwhile marks them
  anew), then written one by one (fs op writepage: ext2, overlay). A file
  unmapped meanwhile (a region cut short, which wrote nothing; a process
  gone, whose page tables go before its regions are written) is on the
  list all the same; sync and umount flush the list first. ext2_reclaim
  never drops a marked page (fs_page_mdirty; rainyday-2's kcached will
  test it too). flushtest: a mapping's write on the disk by itself (54 s),
  the same page again (57 s), a page cut short and a gone process's page
  (34 s). Quick list 181/181, mm/fs units, i686 aarch64 riscv64 esp32s3.
- 2026-12-27: cutchurntest also writes through shared mappings: half the
  keep files filled in a mapping and msynced, and churn files scribbled
  in mappings never synced (bdflush and munmap write them, racing the
  truncates and unlinks). Keep files are now written under another name
  and renamed once fsynced (the guest's own check read back every keep-*
  there, those a cut caught halfway too: size 0 after a cut mid-write is
  right, and the host's check, of the announced ones only, said 0 wrong).
  8 cuts nodiscard (857 keep files) and 8 discard (648) on 4 CPUs at
  2a0fcdd5: ok. Not explained: one earlier run (before the rename) had an
  announced shr- file at its full length with 47684 zero bytes, seen by
  the host; not seen again in 16 cuts since (the sequence differs now).
- 2026-12-27: a file written through a mapping on an overlay is held till bdflush has written it (6110c229): the overlay's umount found it open and stayed in memory for good, and its layers' disk could never be unmounted (EBUSY; overlaytest on ext2 failed on main). umount and the end of a mount namespace write the list first; overlaytest: an overlay in a namespace that ends
- 2026-12-27: an overlay page's second mapped write was never marked (472d205b: the upper file is listed, reprotect looked for mappings of that inode, and they hold the overlay's): the page stayed writable after bdflush's first write, and only fsync, msync or munmap wrote what came later. reprotect follows fs_backing; flushtest: two writes through an overlay (the second failed before)
