---
id: 0159
type: bug
area: fs
prio: 50
parent: 
blocked-by:
owner:
created: 2026-12-17
summary: user/privfuzz (root: loop-control, LOOP_*, BLKPG, BLKRRPART, partition I/O, sysfs, mounts, hostile MBRs) panicked the kernel in a minute: bwrite divided by a block size of 0
---

# 0159 Root fuzzing of loops and block devices: a block size taken away under dirty blocks divided by zero

Poke (12-17): a robustness pass. tools/fuzz.sh on head (0bd168ad's code), seed 1217, 10 minutes each with 2 CPUs: pxx 2.41 M calls, gcc 5.19 M, nothing found. Its generations run as uid 1000, so the root-only surfaces added since 0055 were never fuzzed: loops, partitions, BLKPG, block sizes (0070, 0126).

user/privfuzz.c: root, an 8 MiB tmpfs file with a random MBR, eight loops, and two workers making random calls for SECS seconds (the list is in the file's header). A supervisor reports a worker whose count stops for 20 s.

Found:
1. A kernel panic within the first minute (gcc: trap 0, divide error, in bwrite; the pxx kernel just went silent). LOOP_SET_BLOCK_SIZE and a loop's unbind synced, forgot the device's blocks and then set bsize to 0. But bsync sleeps, so another worker could write a block meanwhile, and bcache_forget skips blocks that are held. A block of the device was left with bsize 0, and the next sync divided by spb() = 0 in run_max.

Fixed:
1. bcache_drop_disk(d): writes the disk's blocks, waits (a tick at a time) until none is held or dirty, then forgets them all. Its caller changes the size before it sleeps again. Loop unbind and LOOP_SET_BLOCK_SIZE use it, and SET_BLOCK_SIZE checks for EBUSY again afterwards. Backstop: bwrite of a block whose device has no block size is EIO (dirty cleared) and run_max no longer divides by 0.

Done when: privfuzz passes on both kernels, on 1 and 2 CPUs.

## Log

- 2026-12-17: opened.
- 2026-12-17: privfuzz ok after the fix: gcc 2 CPUs 60 s 2.24 M calls; pxx 2 CPUs 1.52 M, 1 CPU 0.98 M; looptest, partscantest, blkcachetest ok. In the quick list (20 s).
- 2026-12-17: open -> done. the panic fixed; privfuzz in the quick list
