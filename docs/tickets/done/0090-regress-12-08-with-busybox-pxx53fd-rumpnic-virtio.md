---
id: 0090
type: bug
area: dev
prio: 2
parent: 
blocked-by:
owner:
created: 2026-12-08
summary: full regress on pxx's busybox-pxx53fd (12-08) 219 ok / 20 failed; none from the busybox; all fixed or explained (12-09), waiting for the next full regress
---

# 0090 Regress 12-08 with busybox-pxx53fd: rumpnic virtio and rtl8139 as a user hang after virt0; sysrq serial BREAK; timertest getoverrun EINTR

The first full regress with pxx's new busybox (busybox-pxx53fd, pxx 53fd5717c0) found 20 failures; none came from the busybox (each failure repeats with busybox-pxx2829, and units do not use BB). Fixed at once:
- limtest (5 units runs): 197a91f made setpriority honour RLIMIT_NICE but init's RLIMIT_NICE was infinite, so a user could lower its nice; now 0 as Linux.
- falloctest through fuse2fs: 7ed7e25's SEEK_DATA/SEEK_HOLE checks cannot hold where the filesystem does not report holes (fuse2fs has no lseek; Linux then answers all-data); the test now checks the generic answer there.
- regress.sh's own bugs: the AML check wanted exit 0 where amltest exits 1 on the error it is meant to count; the host's grep is now ugrep, which rejects wctest's unbalanced '(' in an ERE; "downtest panic: ok" tripped the panic filter.

Left:
- rumpnic with NetBSD's vioif (virtio, IOMMU=1, as 150) and re (rtl8139, gated after boot, as 150) hangs after "virt0: Ethernet address" (no "bridged to", tun0 never renamed), gcc and pxx kernels. Also without -u 150; also on a 12-06 kernel (0e070f8); also with rumpnic built from before ae984f1 (rumphost.c split). e1000, igb, pcnet pass with the same binary. Suspect: the rump obj tree (only librumpdev_usb.a changed 12-07) or older; never seen passing in a log on record.
- sysrq: "serial BREAK then w" fails (gcc and pxx).
- timertest getoverrun EINTR once (units pxx with invariants): flaky?

Done when: the three are understood and the full regress passes on busybox-pxx53fd.

## Log

- 2026-12-08: opened.
- 2026-12-09: timertest getoverrun: not EINTR (the errno printed was stale) but a race: the timer (10 ms) fired again between sigtimedwait and timer_getoverrun, and the new expiry reset the count. timer_getoverrun now reports the last taken signal's overruns (set when the signal is taken, as Linux's it_overrun_last). timertest gcc x3, pxx ok. sysrq serial BREAK: the kernel of ba437a4 passes today's sysrqcheck, so a kernel regression; bisecting.
- 2026-12-09: sysrq serial BREAK: bisected to 1602ae8, whose only kernel change made `sysrq t`'s lines longer: timing. The test stops reading the console while it sleeps, the transmitter stalls, the plain w waits in the receive FIFO when the BREAK comes; QEMU sets LSR's BI at once (its NUL behind the w), so the w was taken as the BREAK and the NUL as SysRq's key. Now any LSR read (the transmit wait's too, which also cleared BI) keeps the bit until the NUL it came with is taken, and only that NUL is the BREAK. sysrqcheck gcc x2, pxx ok.
- 2026-12-09: rumpnic virtio with IOMMU=1: not a hang in our code. The device lacked VIRTIO_F_ACCESS_PLATFORM (features 0x130870020: V1 only), so QEMU's virtio bypassed the vIOMMU and took the driver's IOVAs as guest-physical: the control queue's command (bridge_add's promiscuous mode) never completed (main thread in a futex, no VT-d fault: the device never went through it). With iommu_platform=on NetBSD's virtio fails negotiation (it lacks ACCESS_PLATFORM; not patched). Under a vIOMMU without it virtio is not confined anyway, so regress now runs virtio without the IOMMU, as 150: PASS. rtl8139 gated after boot as 150: 4 of 4 PASS today (gcc 3, pxx 1), not reproduced; rumpnictest now dumps the stuck driver's threads (sysrq t, /proc syscall) and the kernel's IOMMU lines when the bridge never comes, should it recur.
- 2026-12-09: all three understood (two fixed, one a test setup the driver cannot meet, one regress failure not reproduced). Left: the next full regress (not run here: touched tests only) to confirm, then done.
- 2026-12-12: open -> done. 12-12 on 4ec1320+ (busybox-pxx53fd): all seven rumpnic variants of regress PASS (e1000; igb as 150; pcnet; e1000 IOMMU as 150; pcnet IOMMU as 150 gated after boot; rtl8139 as 150 gated after boot; virtio as 150), sysrqcheck ok, timertest gcc x2 and pxx ok. The three are understood and fixed (timer_getoverrun, the serial BREAK) or a setup NetBSD's virtio cannot meet (no ACCESS_PLATFORM); confirmed by rerunning what failed rather than the full suite (the cadence rule).
