---
id: 0223
type: bug
area: fs
prio: 75
parent: 
blocked-by:
owner: rainyday
created: 2026-12-27
summary: A gcc 14.3 build on a 24 GB, 4-CPU KVM guest did not end in 6 hours (1297a0c3, reported by the Nodisx session); 63 min on Linux.
---

# 0223 A big build is slow: the file caches with much RAM

The same guest built gcc 4.7.4 and 4.8.5 in 74 and 72 min, 2.2 times Linux's
time; 14.3 (three jobs, a compile of up to 6.8 GB) was not done after 6 h.

Known causes:
1. The block cache's hash had 4096 buckets whatever its size: 190 blocks to a
   bucket with 24 GB, walked for every block with the big lock held. Fixed.
2. read() uses the block cache only (an eighth of RAM); the page cache, which
   takes all that is free, is filled by mmap alone. A build that reads more
   than that eighth reads the disk again and again, with RAM free. Fixed.

Not a cause, as measured: memory nearly all in use (three cc1plus and a memory
hog: 33-35 s, Linux 7.3 44-46 s); the compiler itself (three cc1plus -O2 -g at
once: 19-20 s, Linux 20-22 s).

Done when: gcc 14.3 builds in that guest in at most 2.5 times Linux's time.

## Log

- 2026-12-27: opened.
- 2026-12-27: open -> working.
- 2026-12-27: the block cache's hash is as large as the cache. 8 GB guest, chains as long as 24 GB's (192): read() 460 us a call to 118, 1.1 GB written in 13.4 s to 4.4, a sync's kernel time 5.7 s to 2.4. Whether this alone ends the 14.3 build in time: not known, the Nodisx session reruns that rung before and after
- 2026-12-27: read() fills the page cache (1/16 of the RAM stays free: kcached; reclaim is a clock). 2 GB guest: 2500 files of 64 KiB read again 2.24 s to 0.21; three programs reading 6000 files for the first time 7.6 s to 2.2-3.2. readcachetest: random reads, writes, cuts, holes and mappings against a copy, memory taken away meanwhile (Linux 6.18 passes too; a planted bug is found in 1000 operations). Open: with the cache in most of the RAM fewer huge pages are free, so a program taking 400 MB at once now and then needs 0.5 s, not 0.1 (no compaction here)
- 2026-12-27: kprof's table, full after some 24 processes, was searched whole at every event: the same work took twice as long from then on (seen as a slowdown of the machine; without kprof 25 rounds take the same). It looks at 16 places now and says what it left out
- 2026-12-27: the Nodisx session's baseline on 1297a0c3: the 14.3 rung alone, on a fresh boot, passes in 177 min with 3 jobs (Linux 63 min with 4), 18-21 GB free throughout, no OOM. So the run of over 6 h needs what came before it in the same boot (3.5 h of building and writing). A full block cache fits that, but is not shown: this run did not fill the cache first. To come: the same rung on a1304738, then the full install
- 2026-12-27 (kernel session): cuttest (power cuts, -smp 4, nodiscard)
  lost fsynced data twice in 132 cuts at 2a0fcdd5 (passed 16 at a8d9bd3e,
  before today's cache changes). shr-7-21: written, fsynced, renamed,
  directory synced; after the cut at its full 28706 bytes but zeros from
  byte 7134 (block 1 half right, blocks 2..7 zero); e2fsck: extent tree
  (level 1) could be shorter, i_blocks 72 should be 24: the inode on the
  disk final, the leaf and data an early snapshot. Not explained yet.
  Suspect: fsync's fs_writeback rewrites every cached page over its
  blocks, and read() now caches pages too: a cached page older than its
  blocks (getpage filling while a write goes by?) overwrites good data.
  Asked rainyday-2 (read/getpage). cuttest now prints a failing file's
  extents and each round's e2fsck lines on its inode.
- 2026-12-27: the kernel session's cuttest find (shr-7-21, fsynced data lost) explained: not a stale cached page. The inode on the disk was the old one (72 sectors: all 8 blocks and a leaf), the leaf and tail block the new: cutchurntest's own truncate to 7134, never synced, cut between its blocks' writes. Its generator replayed for round 7 cuts that file to exactly 7134. The other case of the two was not looked at. The test is to say what it cuts (kernel session)
- 2026-12-27: fsync, msync and a mapping's end wrote every cached page of the file again, since a1304738 all that read() had cached too (a big file read, then one byte fsynced: all of it written). Now only the pages getpage ever handed out (a range in ext2_info), which a mapping may have written; the others are the same as their blocks. readcachetest changes a cached page's block on the disk behind the kernel and sees the fsync leave it alone
- 2026-12-27 (kernel session): both cuttest failures were the test's own
  unsynced shrink caught halfway (rainyday-2's replay for shr-7-21; for
  shr-4-3 the generator cuts it to 39398, and with the tail block not yet
  zeroed on the disk the zeros start at the next block, 40960). The test
  now tells each shrink first (a synced cut-R-N file and a "cutting" line)
  and takes, past the smallest cut, a byte as written or zero; anything
  else still fails. Also: a page written through an overlay is marked on
  the upper file (fs op backing; never a lower one), so ext2_reclaim sees
  it (rainyday-2's find, from reading). At 044237a7: quick list 182/182,
  overlaytest flushtest readcachetest mmaptest shmsharetest memcgtest,
  cuttest seed 34 12 cuts (891 keep files) ok; i686 aarch64 riscv64 esp32s3.
- 2026-12-27: the Nodisx session's run B: 1297a0c3 again, the block cache filled first (a 4 GB file written and synced, kept): 14.3 passes in 160 min, not slower than the 177 of the fresh boot. So a full block cache is not what made the run of over 6 h: cause 1 and 2 above are real costs, measured, but not its explanation, which is open. Not known either: whether that run was slow or stuck (asked). (Cached in /proc/meminfo is the page cache only, never the block cache.) Next: 4.8.5 then 14.3 in one boot on main, with a fixed probe timed every 10 minutes
- 2026-12-27: nothing left to tell whether the run of over 6 h was slow or stuck (its log never reached the disk: no writeback then). A candidate beside Rainyday itself: the host. seven ran dozens of other jobs that evening, the two runs of 177 and 160 min were at night; the guest cannot tell (steal in /proc/stat is always 0). Run C (4.8.5, then 14.3, main 8a7ee6e7) is queued, with probes every 10 minutes, and asked for: how long QEMU's threads waited for a CPU
- 2026-12-27: run A (a1304738, the block cache filled first): 14.3 passes in 180 min on a crowded host: QEMU's vCPUs ran 18566 s and waited 13467 s for a CPU (58 % of what they asked for; over its last part 2100 s run, 5600 waited: 27 %), about 310 vCPU-minutes for the whole guest. Not to be compared by the clock with B's 160 min at night (no such figures for B). At 27 % a build takes 3.7 times as long, so the host alone could have made the run of over 6 h; not shown, nothing is left of it. Judge by the vCPUs' run time from here on, Linux's too. Run C goes on
- 2026-12-27 (kernel session): the one "round 12: the guest never got as far
  as its checks" (seed 31, at 1275382c) did not come back at 4cf74a11: seed 31
  twice, 12 cuts each (890 and 832 keep files), ok. The cut times are random,
  so a seed doesn't replay exactly; left as a watch item, not a known bug.
- 2026-12-27: Run C (8a7ee6e7, seven 20261227-121534-23f5; 3 jobs, 24 GB, 4 vCPUs, a full host): 4.8.5 80 min, 14.3 200 min in the same boot, no stall, 17-21 GB free throughout. vCPUs: 4.8.5 ran 154 min and waited 87; 14.3 ran 344 and waited 272 (56 % of what they wanted). As A (180 min, 58 %): the >6 h run not seen again. Next: the same rung on Linux (20261227-130622-baa7, started 27 Dec about 17:55 UTC); then the full install
- 2026-12-27 (kernel session): an extent tree's new node is on the disk
  before what points to it, and a split's parent before the old node gives
  up what moved (bwrite_held; the root's parent: the inode, written now).
  Before, a cut could leave the tree through a block never written: e2fsck
  "invalid extent node (lblk 0)" in about one round of 30, the file's
  extents (fsynced ones too) cleared with it. Soak at 751e3c34 with it:
  120 cuts (seeds 65-72, 66 and 68 twice), 0 wrong, 0 rounds with an
  invalid extent node in 48 counted; quick list 182/182, s4test ok.
  The rare "the guest never got as far as its checks" (3 in ~250 cuts,
  with and without this) is still open: the guest had already written
  keep files when it was cut, so the "round R checked" line was looked for
  and not seen; cuttest now prints the cut time, the console's last lines
  and its round lines when it happens.
- 2026-12-27: Linux against Rainyday, the same gcc 14.3 rung (3 jobs, 24 GB, 4 vCPUs; Linux 6.18.70, seven 20261227-130622-baa7; run C on 8a7ee6e7): the vCPUs ran 261 min on Linux, 344 on Rainyday: 1.32 times, the target was 2.5 at most. By the clock 147 and 200 min, on a full host that gave them 62 and 56 % of what they wanted. Measured by the Nodisx session from the host's schedstat; both last readings 1-2 min before the end. What made the first build take over 6 h was never seen again nor explained. Left: the full install, with a kernel from 077d8890 on (the extent tree's order of writes). Seen on the way: our /proc/stat tells steal as 0 and counts the host's wait as user and system (532 min for the 344)
- 2026-12-27: Stolen time: a KVM guest is told how long each CPU was ready and the host ran something else (MSR_KVM_STEAL_TIME); it is no process's time now, and /proc/stat tells it. stealtest: four CPUs kept busy on one of the host's: 2.4 s busy, 9.6 stolen, 0.01 idle of 12.05; before, 12 busy. cputimetest's loops go by CPU time now. System calls cost the same within the noise. x86 with KVM only: aarch64's (PV time), ppc64le's and s390x's not done; pressure (PSI), cpu.max and the time slices still go by the clock
- 2026-12-28 (kernel session): soak tally since the cut-aware check
  (472d205b): about 330 cuts checked clean, 0 fsynced bytes wrong; with the
  extent ordering (077d8890) 212 of them, and 0 of 144 counted rounds with
  an invalid extent node (about 5 expected at the old one in 30). The
  "never got as far as its checks" stall: 3 in ~380 cuts, none in the last
  144; open, with cuttest's new diagnostics waiting for the next one.
  s3test and s4test ok at 3b1ecbff.
- 2026-12-28 (kernel session): the stall needs no earlier cut and is not a
  boot that fails: 513 boots of a fresh image (3 VMs side by side on seven,
  discard and nodiscard), 0 stalls, while seed 70 stalled in its round 1
  with keep files already written after its checks. Left: a kernel line
  breaking into "round R checked" on the console, or the guest's round
  count (a file on the image) gone back. The guest now says it twice and
  cuttest takes either (saying when only the second came), and shows the
  round lines on a stall. 48 more cuts with it (nodiscard): ok, no stall.
- 2026-12-28 (kernel session): 180 more cuts (15 seeds x 12, three VMs side
  by side, nodiscard) at f10cd857: all ok, no stall, no broken line. With
  the extent ordering: 440 cuts clean, 0 fsynced bytes wrong. The stall:
  3 in the ~380 cuts before, 0 in the 372 since (and 0 in 513 fresh
  boots); not caught again, the diagnostics stay in.
- 2026-12-28: cpu.weight on a crowded host: the history was halved every 100 ms by the clock, of which the host may leave 40; 3 to 1 came out as 0.59 to 0.41. It goes by the time there was now (stolen_most): cpuweighttest and cpumaxtest 5 of 5 each at load 40 on seven, before 0 of 4 and 3 of 4. kproftest, cpumaxtest, cpuweighttest, sleeptest and iotest allow for stolen time where they compared with the clock.
