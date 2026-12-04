---
id: 0072
type: bug
area: security
prio: 85
parent: 0015
blocked-by:
owner:
created: 2026-12-04
summary: the second cloud review (security core, base 6a7868b): ten findings, all fixed with tests that fail on the old code
---

# 0072 Ultrareview 2: the security core's ten findings

What and why.

Done when: 

## Log

- 2026-12-04: opened.
- 2026-12-04: Ultrareview 2 (2026-12-04) on review/core (base 6a7868b: the security core's files at 47fdc22 under main's tree; 42 files, 7.3k lines): ten findings, all verified against the code before a fix.
- 2026-12-04: Fixed (1/10): vga_decoder gave the legacy VGA ports to any display-class (0x03xx) gated function on bus 0, so a driver of a second card (virtio-gpu, a bochs-display, a second VGA) could reach the boot console card's ports. Now only a VGA-compatible device (class 0x030000) in the range a bridge forwards VGA to (the innermost), else bus 0, and only when it is the one VGA-compatible device there, gated or not. vgagatetest NONE=1 (a second std VGA and a bochs-display beside it: none of the four gated devices has the ports; fails on the old code), in precommit.
- 2026-12-04: Fixed (3/10): Landlock let a sandboxed process change the mount tree. A root daemon restricting itself (allowed without no_new_privs) could bind /etc under an allowed path and read /etc/passwd through it. Now mount (bind, remount), umount, move_mount and pivot_root are EPERM for a domain that handles file access, as Linux's sb_mount/sb_umount/sb_remount/move_mount/sb_pivotroot hooks (landlock_mount). And a TCP-only layer made every cross-directory rename or link EXDEV (it has no refer in its grants): layers handling no file access are skipped in landlock_move, as in Linux. landlocktest checks both, as root; on the old code all seven sub-checks failed (status 254).
- 2026-12-04: Fixed (5/10): /proc/<pid>/setgroups said "deny" but nothing enforced it. setgroups(2) now refuses (EPERM) in a user namespace whose setgroups is "deny", or whose gid_map is not yet written (Linux's userns_may_setgroups, the CVE-2014-8989 rule; the first namespace as before). And uid_map/gid_map took only two lines: each line is stored made at 33 bytes, in a 96-byte buffer; the buffers now hold the five lines the parser allows. nstest: setgroups before gid_map, a three-line map, setgroups after deny, and setgroups allowed with a gid_map and no deny; the old kernel fails it.
- 2026-12-04: Fixed (6/10): netlink bind took any port id, so an unprivileged uevent socket could bind a udevd worker's port and, being newer (first in the list), take the events the manager unicasts to it (the worker times out, the device's rules never run). bind now refuses (EADDRINUSE) an id another socket of the same protocol and namespace holds, as Linux's netlink_insert; nl_port's automatic ids skip ids bound by hand. ueventtest: a second socket on the worker's port refused and the event still the worker's (both failed on the old kernel), another protocol on the same id allowed (as Linux).
- 2026-12-04: Fixed (7/10): vfio_audit (invariants=N) panicked on a device given back untouched (vfio_unbind puts it in pass-through; the audit took it for a gated device not blocked). Given-back gates are now checked against what they should be: pass-through when no driver had them, blocked when one did. vgagatetest GIVEBACK=1 (IOMMU=1, invariants=1: both gated devices given back through sysfs, 2000 returns to user mode): the old kernel panics, the new passes; in precommit.
- 2026-12-04: Fixed (8/10): TCP's MAX_ORPHANS (256) counted TIME_WAIT and FIN_WAIT_2 orphans, so on a busy server every close past 256 recent closes became a RST and its unsent data was lost. Only closed connections still holding data to send are counted now (what the cap is for: a zero-window peer pinning buffers); TIME_WAIT never, as Linux. tcpclosetest: 300 FIN_WAIT_2 orphans, then a connection writes 1000 bytes and closes: its peer reads all 1000 and EOF (the old kernel: ECONNRESET).
- 2026-12-04: Fixed (9/10): Unix stream writer marks (for SCM_CREDENTIALS) were recorded for every reader, and at 32 unread writer changes every writer waited, while poll still said POLLOUT. A reader without SO_PASSCRED never reads them, so 32 short-lived writers (log clients, say) stalled the socket for good. Marks are now kept only for a SO_PASSCRED reader (without, its credentials are the peer's, as before), and poll's POLLOUT matches send (not while the marks are full). Reads already woke writers. scmtest stream_marks: 40 writers to a non-passcred reader (old: the 33rd got EAGAIN), and poll with the marks full, then writable after the read (old: POLLOUT while send waits).
- 2026-12-04: Fixed (10/10): a hot-added bridge got subordinate = secondary, so a bridge behind it (a dock, a hub of slots) had no bus number left and everything behind it was lost. bridge_setup now opens the subordinate as far as the free numbers in the parent's range go; once the subtree is numbered (pci_slot_add's recursion), bridge_close shrinks it to the highest bus used, leaving the rest to siblings. diskhotplugtest BRIDGE=1 NESTED=1 (a bridge behind a hot-added bridge, the disk behind that, all at once; ejected and back): passes on pc and q35, the old kernel says 'no bus number left' and loses the disk; in regress. All ten findings fixed: each tested, the old code shown failing.
- 2026-12-04: Gate at ed11c70: precommit on gcc all pass (97/97 units, every VM line). The pxx section first ran on a stale pxx kernel (precommit tests what is in kernel/build/pxx; its make test step rebuilds it only later); rerun on the rebuilt pxx kernel: 97/97 units, vgagatetest NONE, GIVEBACK and IOMMU PASS, the nested bridge ok. Closed.
- 2026-12-04: open -> done.
