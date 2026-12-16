---
id: 0151
type: bug
area: fs
prio: 30
parent: 0092
blocked-by:
owner:
created: 2026-12-16
summary: /proc/PID/maps (all generated proc files) cut at 32 KiB (ramfs.c GEN_MAX) and regenerated on every read(): a process with many mappings loses its highest regions from maps, so NOT reports mapped pages as free/no-access (0150's dwrite.dll load fault)
---

# 0151 procfs: generated files cut at 32 KiB, regenerated per read

Kernel side (rainyday's), found by rainyday-userspace in 0150.

kernel/fs/ramfs.c fs_read(): a generated file (ip->gen) is built into a GEN_MAX (32768) buffer **on every
read()**, cut to 32767 bytes, and the slice at `off` is returned. Two faults:

1. **Cut at 32 KiB.** gen_pid_maps's APPEND stops at n. A Windows program under NOT with Wine's D3D/D2D DLLs
   and Mesa has more than ~600 regions (each image's sections its own protection), so the highest regions
   (where an image that missed its base lands, 0x7f...) are not in maps at all. Linux's maps has no limit.
2. **Regenerated per read.** A reader in pieces (stdio: 1-4 KiB reads) gets each piece from a fresh
   generation: a region mapped or unmapped by another thread between two reads shifts the text, and lines
   are skipped or doubled (Linux's seq_file resumes at the last region instead).

Effect under NOT (not/nt_mem.c region(): /proc/PID/maps is how NOT knows a range): NtProtectVirtualMemory's
old protection comes back as PAGE_NOACCESS for a mapped page, so ntdll's import snapping (protect RW, write,
protect back to "old") leaves the page PROT_NONE and its next read faults (0150: dwrite.dll's IAT,
STATUS_ACCESS_VIOLATION in LdrpHandle..ImportDescriptor, LoadLibrary error 998). NtQueryVirtualMemory
(VirtualQuery) reads the same file: mapped memory reported MEM_FREE, which an allocator may then map over.
Seen: `not: 30: /proc/30/maps ends at 32767 bytes, before 0x7f491afed000` and the fault there, 1 run in 5.

Fix suggestion (yours to pick): generate maps (and the other per-pid files) with no fixed cap (grow the
buffer, or a size pass first), and keep one generation per open file: built on the read at offset 0, the
later reads served from it (as seq_file), freed at close.

Done when: tools/d3d11-check.sh NOTGPU=1 with 0150's stripped dwrite.dll passes 10 runs out of 10, and a process with >1000 regions sees all of them in /proc/self/maps, read in 1 KiB pieces while another thread maps and unmaps.

## Log

- 2026-12-16: opened.
- 2026-12-16: 2026-12-16 (kernel session): fixed. fs_gen: a generated file's text in a buffer as big as it needs (from 32 KiB, doubled while the generator's length says it did not fit, up to 16 MiB). read(): one text per open file, made at a read from offset 0 and served to the reads after it (as seq_file: a reader in pieces sees one whole text; a read from 0 again, after a seek, makes it anew); freed with the file. user/mapsbigtest (in the quick list): 3000 regions, maps 144 KiB read in 1000-byte pieces: all there, in order; then 20 reads in 512-byte pieces while a thread maps and unmaps: each one text, in order, none twice. ok on gcc and pxx; on 320adb4 it fails (the text cut at 32 KiB mid-line). Other gen readers (sendfile, splice, the kernel's own fs_read) get the whole text too, made per call.
- 2026-12-16: open -> done.
