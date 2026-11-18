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
