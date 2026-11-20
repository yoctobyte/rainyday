---
id: 0028
type: bug
area: fs
prio: 60
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: Inode size, per-group counts, extent headers, dirent lengths and inode numbers from the disk are used as indexes and lengths without checks: out-of-bounds kernel writes from a crafted image.
---

# 0028 ext2/ext4: a hostile image is refused, not trusted

Audit H11.

- Superblock: `inode_size` a power of two in [128, block size]; blocks
  and inodes per group at most block size × 8; `inodes_count` at most per
  group × groups; `first_data_block` and `reserved_gdt` sane
  (`fs/ext2.c:2869`).
- Extents: `entries <= max <= capacity` (4 in the inode, `(bsize-12)/12`
  in a block), each child's depth one less than its parent's
  (`:948`, `:1016`, `:1136`); `ext_trunc` bounded.
- `icache_put` (`:582`): no doubling that wraps.
- `dir_walk`: `name_len + 8 <= rec_len <= what is left of the block`.
- A failed check: the mount fails (EUCLEAN) or the inode is marked bad,
  logged once.

Done when: a set of crafted images (tools/, one per check) each refused or read safely, and a short fuzz run (mutating a small ext4 image, mounting it through a loop device, listing and reading it) with no crash; gcc.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-20: kernel/fs/ext2.c: a 'checks' section (sb_check, gd_check, block_ok, ino_ok, dirent_ok, ext_hdr_ok, ext_node_ok, raw_inode_ok, corrupt; pure, to share with the user-space driver of 0057). Superblock: inode_size a power of two in [128, bsize], blocks/inodes per group <= bsize*8 (ipg >= inodes per block), inodes_count <= groups*ipg, first_data_block = (bsize==1024), reserved_gdt <= bsize/4, descriptors fit in group 0, inode tables fit the disk; every group descriptor at mount and at each gd_get (bitmaps/table inside the disk, high halves 0). Inodes at iget: a known type, links > 0, file_acl, direct/indirect block numbers or the extent root (entries <= max <= 4) checked; refused -> EUCLEAN. Extent nodes checked at each walk (entries <= max <= (bsize-12)/12, depth = parent's - 1, keys ascending, blocks inside the disk, hi halves 0); ext_trunc checks each child before recursing and loops on the count it checked; entries rechecked before each memmove that follows a sleep (ext_room_ok), ext_punch/ext_drop_empty free blocks after the tree is changed; root depth capped. icache_put: 64-bit doubling, capped at inodes_count+1. dir_walk: 12 <= rec_len, rec_len%4 == 0, name_len+8 <= rec_len <= what is left, inode 0/root/[first_ino, inodes_count] -> else EUCLEAN for the walk (lookups, unlink, rmdir, rename return it). Block numbers: data/tree/indirect blocks must lie in [past the descriptors, blocks_count); alloc_block skips others, free_block ignores them. Bad inode: info->bad, read/write/truncate/punch fail EUCLEAN; first damage logged once per mount. Mount fails EUCLEAN on a bad superblock, descriptor or root. Also fixed (found by the test): getdents on a mounted ext root (parent NULL) dereferenced NULL (syscall.c getdents_dyn). Test: tools/ext-hostile.sh KERNEL (24 crafted images, one per check, + 3 sound ones incl. 4k ext4 with an htree, then 200 fuzzed copies each of a 1k ext4 and ext2 image) with user/exthostile.c; in tools/regress.sh disks section (not in units' quick list: needs the images). gcc and pxx: ok; seed 7 x600 ok. Old kernel: r-ext-loop never finishes (ext_trunc recursion), fuzz hangs, r-ext-rootmax/node-entries read without error. Left: logical (not memory) damage from blocks shared between files is not detected (no full system-zone/bitmap cross-check); concurrent writers of one file can still confuse an extent path across a sleep (bounds now hold; that is 0023's race).
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059
