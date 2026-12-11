---
id: 0109
type: bug
area: mm
prio: 70
parent: 
blocked-by:
owner:
created: 2026-12-11
summary: twice on the NUC, a file read out over ssh right after boot came out with 8 KiB replaced by data from 8 KiB later; not reproduced since
---

# 0109 Data through ssh on the NUC twice came out with 8 KiB moved

What and why. Data corruption on a running system: the worst kind of bug,
even if seen twice and not since.

Done when: the cause is found and fixed with a test, or enough runs (with
the probes below) show it cannot be reproduced and the leads are closed.

## Log

- 2026-12-11: opened.
- 2026-12-11: Seen twice, on the NUC (Rainyday head, 3d9939b and 60b7c59 images, each the first ssh sessions after a boot, with msibench streaming over USB). A 23.5 KB text file, freshly written on the NUC (dd from /proc/kprof to /tmp/r; md5sum on the NUC right after it: correct), read out by a new ssh session (cat, then dd: so not sendfile): the copy kept its size, but bytes 4015..12206 held the bytes of 12207..20398, which then came again in their place (8192 bytes lost, 8192 twice). Both times the same offset, 4015. The file on the NUC stayed right; every later copy was right. ssh's MAC did not fail, so the bytes were wrong before dropbear sealed them: in its read from the pipe, or in its memory. Not reproduced since: 600 local pipe copies under the same USB load, 60 ssh copies (40 under load, 20 idle), 5 replays of the exact sequence (write in one session, read in the next).
  Ruled out by reading: the pipe copies in and out (no page handed over); rw_user's buffer is its own per call; the zero page (bc0baab) on fault, mprotect, uvm_access (debugger writes), vfio's DMA pinning (a write fault first), fork; CR0.WP is set on every CPU. New user/zeropagetest (quick list): pages read first (the zero page), then written by a store, read(2) (one page and many at once), process_vm_writev, after mprotect, mremap, fork (both sides) and MADV_DONTNEED: each keeps its own data and fresh pages still read zero; ok, also with invariants=1 (frame counts checked).
  A separate, real sendfile bug was found and fixed on the way (9ab5274: a short write into a socket lost data); it explains a third, different-looking bad copy but not these two (dd).
  Next: on each NUC boot, copy a known file over ssh in the first session and compare (cheap probe); look at what dropbear does first in a session (its buffers are fresh malloc pages: read before written?).
- 2026-12-11: Reproduced and understood in part. The first ssh copy after a boot came out with exactly the same 8 KiB moved as before (608e4f... again), and a probe (fresh anonymous memory, read only) showed the shared zero page (bc0baab) full of data: every byte nonzero, a 4 KiB piece of a file uploaded earlier in that boot. So the zero frame had been freed (its count to zero while still mapped everywhere) and given out again (a pipe's ring, a read's buffer or a tmpfs page), and every read-first page in every process then saw that frame's data: dropbear's two buffers read before written shared it, hence 8 KiB moved. Also a leak of one process's data into others' fresh memory: a security bug, open since 2026-12-10. Not yet found: which path frees it once too often (the 32-bit count does not wrap; fault, fork, mprotect, uvm_access, vfio pinning balance theirs; QEMU's USB test, zeropagetest and mmaptest with invariants=1 do not hit it). Now: frame_free never frees the zero page (frame_kept) and says once who freed it one time too many (pmm, and vm's deferred frees with the caller), so the hole is closed whatever the cause, and the next NUC run names it.
- 2026-12-11: NUC with the free guard (d554951): it never fired, yet the first download after boot again came out moved and left the zero page full of the file's text. So the zero frame is not freed and reused: something writes it in place, i.e. some process held a writable mapping of it (the plaintext is written by dropbear or by the kernel's copy into dropbear's buffer). Guard two: vm_map and vm_protect never give a user mapping of the zero frame the write bit, and say once who asked (with the caller); a write then faults and copies as it should.
- 2026-12-11: Guard two (ec6b0da) did not fire either, and the zero page was dirty again after the first download: no user mapping of it ever became writable. So the likeliest is older than the zero page: a frame freed twice. frame_free did not look for a count already 0, so a second free put the frame on the free list twice and two owners got it; the zero page, long-lived and mapped everywhere, is merely where it shows. Now: frame_free refuses a free of a frame with no users and says who (once); frame_alloc skips a frame on the free list that has users and says so; give() (RAM joining at boot) starts each frame at one user so its free is not refused. QEMU: zeropagetest, mmaptest, splicetest, vmatest ok, nothing said.
- 2026-12-11: The double-free check (71062e6) did not fire either; the zero page again held the download's bytes after the first download. What it held tells where: file bytes 20390..23849 from the page's first byte, the last of dropbear's reads (they began at 4015, 12207, 20390), then older bytes: so dropbear's read buffer page was the zero frame when the read's data was copied in, and the copy did not fault. No free twice, no frame given out twice, no user mapping of it made writable through vm_map or vm_protect; CR0.WP is never cleared; no PCID, and vm_switch always reloads CR3. Probe: zerowatch (boot word, or /proc/sys/kernel/zerowatch at run time): at each entry from user mode and each return, the zero page is looked at; the first times it is not zero, who and where are said (entry: that process's user mode wrote it; return: the kernel did, in that call), then it is zeroed again.
