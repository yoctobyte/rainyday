---
id: 0216
type: feature
area: mm
prio: 60
parent: 0067
blocked-by:
owner: rainyday
created: 2026-12-25
summary: swap: programs' private pages put out compressed into RAM (zram), then on to a disk or a file as the RAM tier fills; swapon/swapoff, mlock for real, systemd's zram-generator and hibernation's resume place
---

# 0216 Swap: zram and disk, one on top of the other

The owner (12-25): swap is essential, not only for desktops; combine zram
and (compressed) swap on the fly.

## Design

- A swapped-out page leaves a non-present page table entry holding its
  swap entry (vm_set_soft; x86-64 first, the other ports refuse it with
  uvm.c's defaults and swapon says EINVAL). No reverse map needed: the
  pages are found by walking address spaces (a clock, the accessed bit).
- Only private pages with one user go: not shared mappings, device memory,
  huge pages, pinned pages (DMA, KVM), copy-on-write pages still shared,
  or mlock'd ones (VMA_LOCKED: mlock is real now).
- The page is unmapped and shot down before it is read, so no thread
  writes it meanwhile; putting out never sleeps (RAM tier), all under the
  big lock.
- Tiers: the compressed RAM pool (zram, LZ4; zero and one-word pages take
  nothing; incompressible ones a frame each). Next: a disk or file area of
  lower priority; zram's cold pages written on to it as the pool fills
  (Linux's zram writeback, done by itself), and swap-out straight to a
  disk staged through the pool.
- Reclaim order: the page cache's clean pages first, then swap (the
  machine's, oom.c; a cgroup's memory.max, memory.high, memory.reclaim).

## Steps

1. Core and zram: swap.c, the hooks (fault, fork, munmap, exit, mremap,
   install), zram0 with sysfs (disksize, comp_algorithm lz4, reset,
   initstate, mm_stat, mem_limit), swapon/swapoff, /proc/swaps, meminfo,
   sysinfo, mlock. user/swaptest.
2. Disk and file areas (mkswap's header; a file's extents by FIEMAP), the
   writeback from zram to them, swap-out to a disk with no zram.
3. memcg's memory.swap.current/max/events, /proc/PID/status VmSwap and
   smaps' Swap, MADV_PAGEOUT and MADV_COLD, core dumps of pages that are out.
4. Hibernation's resume place in a swap area (0067).
5. The other ports' vm_set_soft (the ports session).

## Log

- 2026-12-25: opened (owner's go via the 0067 question).
- 2026-12-25: step 1 done. mm/swap.c (zram, the pool, swap areas, the clock),
  vm_set_soft/vm_get_soft/vm_next_soft/vm_young on x86-64 (weak defaults
  elsewhere: swapon EINVAL), uvm.c's hooks, oom.c and memcg.c reclaim
  cache then swap, mlock/munlock/mlockall/munlockall real (VMA_LOCKED; not
  inherited by a fork's child, MCL_FUTURE for new regions), swapon/swapoff,
  /proc/swaps (pollable: POLLPRI at each change, as systemd watches it; the
  GNOME boot showed 'Failed to watch /proc/swaps' until it was), meminfo's
  SwapTotal/SwapFree and CommitLimit, sysinfo, /proc/devices' 252 zram.
  user/swaptest: a 32 MiB cgroup writes 96 MiB (text, zeros, one word,
  noise): 66 MB out, no kill, every page back as written, twice; a fork's
  child reads them and writes its own; mremap carries them; munmap frees
  them; mlock'd pages stay in; swapoff brings all back. gcc (with memcg,
  oom, mmap, mincore, dmafork, thp, core, bigmem, vma, mprot, smap,
  pagemap, seal, shmshare, cgroup tests: 16/16) and pxx; i686 and aarch64
  build; systemdtest PASS; GNOME boot clean.
- 2026-12-25: core dumps of pages that are out (from step 3): coredump.c looked at present pages only, so one that was out went into the core as zeros and a region wholly out was not in it. Now each is swapped in and written. swaptest dumps a process of 24 MiB in an 8 MiB cgroup: 3807 of its 6144 pages were wrong in the core before, none now.
- 2026-12-25: step 5 done: the entries on aarch64, ARMv7, ARMv6, i686,
  riscv64, riscv32, loongarch64, ppc64le, MIPS and s390x (arch/common/vm.c
  with each pt.h's pt_soft, pt_young, pt_used; ARMv6 and s390x their own),
  CONFIG_SWAP in their profiles. Entries of 32 bits hold 8 areas of 2^26
  pages (256 GiB each; ARMv6 half that): a larger slot number is refused by
  vm_set_soft, so step 2 must not give one out there. Where the CPU keeps no
  accessed bit, vm_young makes the entry one that faults and the fault
  (vm_used) makes it whole. Found on the way: the number is kept inverted on
  x86-64 and i686 (L1TF: it read as the address of low RAM); a private file
  page written and put out while another thread's fault slept on the disk
  was covered by the file's page again (uvm.c's "same"); the zero page over
  neighbours that are out. swaptest also looks whether pages in use stay:
  1 MiB read again and again beside 32 MiB written in 16 MiB: 1600 to 4400
  pages of it gone out in 131072 looks (aarch64 without vm_young: 40800).
  Left: swap_reclaim starts each time at a space's first page, so low
  addresses are asked most often; and a page whose translation stays in the
  TLB looks unused (as on Linux).
- 2026-12-25: step 2 done, as Linux's zswap: a disk or file area has the
  same compressed pool in front of it (putting out still never sleeps);
  kswapd0 writes the oldest pages to their own slots, as they are, in runs
  of up to 16, once the pool passes accept_threshold_percent of
  max_pool_percent of RAM, down to 10 points below; enabled=N writes them
  out at once. A disk page's fault sleeps on the read, then looks at the
  entry again (another thread may have it in already, or munmap'd it).
  Before an OOM kill, swap_wait has kswapd0 write the pool out (memory
  back, the fault tried again). Areas by priority, and a zram at its
  mem_limit hands on to the next one: zram first, then the disk, on the fly.
  Swap files on a filesystem with fiemap (ext2): no holes (EINVAL, as
  Linux), a page not in one piece on the disk not used, not writable while
  swap (ETXTBSY); tmpfs refused. The device's cached blocks dropped at
  swapon, swapoff and zram reset (a refused write's dirty block had made
  every later fsync EIO). /sys/module/zswap/parameters/ (enabled,
  max_pool_percent, accept_threshold_percent, compressor), /proc/vmstat's
  pswpin/pswpout/zswpin/zswpout/zswpwb. swaptest: a 16M zram (prio 100)
  and a 96M loop disk (prio 10): zram full, 58 MB on the disk, 13828 pages
  written back, all as written, no kill; an ext2 swap file (image made by
  units.sh with the host's mke2fs; busybox here has none), zswap off: 11328
  pages written, all back after swapoff. Not done: a separate zram's cold
  pages moved on to a disk (zram's own writeback/backing_dev); pages
  written compressed to the disk; discard.
- 2026-12-25: step 2 on the ports, and two flaws of it: a fault that slept
  on the disk mapped its page with the region's rights from before the
  sleep, so an mprotect meanwhile was undone for that page (swapprottest:
  400 times PROT_READ, 306 writes went through; none now): swap_in asks the
  region itself (uvm_page_flags, fault()'s too). And a loop device could be
  let go (LOOP_CLR_FD) under its swap area, whose pages then could not be
  written or read: an area holds its device open now, so it goes after
  swapoff, as on Linux. swaptest checks that, and that umount under a swap
  file says EBUSY; its disk tests are half as large on the ports.
- 2026-12-25: step 3 (but smaps, which Rainyday has no file for yet):
  each slot keeps the cgroup its page was counted to (memcg's owner
  number; a fork's child naming the slot adds nothing, as Linux);
  memory.swap.current, .peak, .max (past it a page stays in: with 0 the
  cgroup is OOM-killed at memory.max, as Linux), .events (max, fail);
  /proc/PID/status VmSwap; pagemap's bit 62 with the area in bits 0-4 and
  the slot in 5-54 (the slot to CAP_SYS_ADMIN only, as Linux 5.14+).
  zent's gen is 8 bits now (room for the owner). swaptest checks them all.
- 2026-12-25: kswapd0 holds each slot it writes (refs) instead of
  comparing a generation count: with swap nearly full one freed slot is
  handed out again and again, and the 8-bit count could come round within
  one slow write (the ports session's reading). A swap file's device is
  held open too: after a lazy umount (MNT_DETACH) the file stays swap and
  a self-clearing loop device under it stays bound till swapoff, which
  takes /proc/swaps' name once the path is gone. swaptest checks it.
- 2026-12-25: step 4, for swap partitions (and disks): hibernating to a
  resume= device that is a swap area in use writes the image into its
  longest run of free slots (reserved meanwhile, kswapd0 stopped first),
  seen as a block device of its own, so the arch's writer and reader are
  unchanged; the header's signature says so (RDYHIBER01 and the run in
  place of SWAPSPACE2, as Linux's S1SUSPEND). The boot takes the image
  from there and puts SWAPSPACE2 back (also when there is none to take);
  the resumed machine frees the slots and writes the signature back; a
  swapon of a marked area takes it as it is. A swap area not in use is
  refused as a resume disk (not written over). tools/s4test.sh SWAP=1: a
  process in a 16 MiB cgroup with 48 MiB, 32 MB of it in the area: back
  with its pages as written, the area in use, swapoff/swapon fine, the
  third boot's swapon too. Not yet: a swap file (resume_offset=).
  Found on the way: resume had faulted since 0194 (the direct map no
  longer runs code, and the resume stub was jumped to there): fixed apart.
- 2026-12-25: (the ports session's reading) a swapon of an area still
  marked kept the image: a boot without resume= in between, then one with
  it, would have taken back a machine whose disks had changed. swapon now
  drops the mark first (no swapon if that write fails); the window's
  bounds check cannot wrap. s4test.sh SWAP=2: a boot without resume=
  between; the boot with it after starts afresh.
- 2026-12-25: a swap file as the resume place, as Linux: resume=<its disk>
  resume_offset=<its header's page there> (also /sys/power/resume_offset).
  A file need not be one piece on the disk (ext2: an indirect block every
  1024), so the image no longer takes one run: up to 255 runs of free
  slots, the longest, their table a page in the longest's first slot, the
  mark pointing at it; the window maps through it (the arch's writer and
  reader unchanged), every entry bounds-checked at boot. s4test.sh SWAP=3:
  a 160 MiB swap file on the resume disk's ext2, 32 MB of a process in it:
  back with its pages; SWAP=1 and 2 still pass. 255 runs cap the room
  (127 MiB in that file once its slots are scattered); a page per run
  table, chained, would lift it when an image needs more.
- 2026-12-25: (the ports session's reading of 2ff49547) a wrong or missing
  resume_offset= sent the raw image to sector 0 of the swap file's mounted
  partition. Now the raw image goes only to a disk nothing uses (not
  mounted, not open, no partition of it held, no swap area on it, no swap
  or image signature, no resume_offset=); with resume_offset= the boot
  never reads the raw disk. The room's first page (the image's header) is
  zeroed and flushed before the mark, so an older image in the same slots
  never looks whole under a new mark. s4test.sh SWAP=4: an offset one page
  off, then none: both refused, e2fsck clean; SWAP=1..3 and plain pass.
- 2026-12-26: /proc/PID/smaps and smaps_rollup (were missing): per region
  Size, Rss, Pss (each page over its mappings), Shared/Private
  Clean/Dirty, Anonymous, Swap, SwapPss, Locked, VmFlags; procfs is every
  port's, so no dirty or accessed bits: a region's own pages count dirty,
  a file's clean, Referenced is Rss. smapstest (gcc and pxx built): 1 MiB
  touched of 4: Rss, Anonymous, Private_Dirty 1024; forked: Shared_Dirty
  1024, Pss 512; rollup's Rss = VmRSS; a block per maps line. swaptest:
  rollup's Swap = VmSwap (17408 kB). Discard: done apart, 0222.
- 2026-12-26: done. Not done, on purpose: zram's own backing_dev and
  writeback (a cold page from zram0 on to a disk): a disk area's staging
  (compressed in RAM, the coldest to the disk) is that tier already, so a
  zram in front of a disk is not needed for it; pages written to the disk
  compressed: a packed layout of its own for little (Linux's zswap writes
  them whole too). Either can come as its own ticket if a use shows up.
