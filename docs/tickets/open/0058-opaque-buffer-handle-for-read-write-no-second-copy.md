---
id: 0058
type: feature
area: fs
prio: 20
parent: 0015
blocked-by:
owner:
created: 2026-11-19
summary: Optional: an opaque user-or-kernel buffer handle for the hot read/write paths, to drop 0024's second copy where it costs.
---

# 0058 Opaque buffer handle for read/write (no second copy)

Since 0024 stage 2, read and write copy their data through a kernel
buffer of up to 64 KiB at the syscall: one rule (nothing below the
syscall layer sees a user address), at the cost of a second copy. The
owner chose that and gives up the performance gladly; this ticket is the
optional way back for the paths where it would matter (large regular-file
reads, networking), if it ever does.

Not a user/kernel flag through file_read/file_write: one driver that
forgets to look at it is the original bug again. Instead an opaque handle
(as Linux's iov_iter): `struct ubuf` holds the segments and whether they
are user or kernel memory; a driver only calls `ubuf_put(b, src, n)` /
`ubuf_get(b, dst, n)`, which pick memcpy or copy_to/from_user. A driver
never holds an address it could dereference. Converted kind by kind; the
others keep the bounce.

Done when: the converted paths take the handle and skip the bounce,
efaulttest and the full regression green on gcc and pxx, and a measurement
shows it was worth it.

## Log

- 2026-11-19: opened.
- 2026-11-25: Measured (user/speedtest: a 64 MB file in /tmp read by pread, against memcpy of the same in the same run): Rainyday in QEMU 3349 MB/s in 64 KiB reads (28% of memcpy), 3717 MB/s in 1 MiB reads (40%); Linux 7.0 on the host 5810 MB/s (34%) and 5881 MB/s (55%). Taking the bounce out might bring Rainyday to Linux's share: some 1.2x for 64 KiB reads, 1.4x for large ones, on files in memory only. Parked: not worth touching the rule the assurance core rests on, unless a real workload says otherwise.
