---
id: 0081
type: umbrella
area: dev
prio: 50
parent: 
blocked-by:
owner:
created: 2026-12-05
summary: Umbrella: performance against Alpine on the NUC (the owner's yardstick). Mostly solved: disk raw 479/502 MB/s, ext4 300/326 write and 475/476 read, TCP 858/936 send and 929/935 receive, no hangs. Open: user code 25-30% slower, pipes half speed, the last TCP send gap.
---

# 0081 NUC benchmark vs Alpine: hang after ~1.2 GiB TCP receive, TCP send 20 Mb/s, AHCI read 8x slow, no turbo

What and why.

Done when: 


## State (2026-12-06): what is solved, what is open

Kept open as the general performance umbrella (the owner). The NUC's own
benchmark: plexus ~/nuc-bench (bench.sh; run it from /tmp, not sda6).

Solved (details in the log below):
- TCP receive hang after ~1.2 GiB, and TCP send at 20 Mb/s: fixed; now
  send 858 vs 936 Mb/s, receive 929 vs 935.
- Raw disk read 61 -> 479 MB/s (Alpine 502): the buffer cache walk on
  every raw read, 512 KiB AHCI requests, read ahead in the driver.
- ext4 write+fsync 74 -> ~300 MB/s (326), read 155 -> ~475 (476): crc32c
  by the CPU, read ahead past extent lookups, 512 KiB runs, AHCI writes
  left in flight (a failure returned by the next flush).
- "No turbo": not the cause. Each Intel CPU now asks for its top clock;
  the NUC already ran at ~2.5 GHz (Alpine ~2.7).

Open:
- User code 25-30% slower with the same binaries (awk loop 22.8 vs
  17.7 s, sha256 of a file 101 vs 132 MB/s). The first thing to chase:
  memory type of user pages (PAT/MTRR), interrupt rate, SMT placement,
  large pages.
- Pipes at half speed (dd|cat 900 vs 1923 MB/s).
- TCP send 858 vs 936 Mb/s.
- CPU cost itself (TCP receive 27% vs 7% CPU, dd zero->null 4.5 vs 15
  GB/s): low priority by the owner's word; throughput first.
- Optional: AHCI step 1 (fewer copies, CPU only), USB items in 0082.

## Log

- 2026-12-05: opened.

From poke-bc for the owner, 2026-12-05. Queue only: no token spend until the owner's go.
Data: plexus ~/nuc-bench/2026-12-05/ (bench.sh, alpine.txt, rainyday.txt, iperf3-server.log).
Same script on both OSes; iperf3 to plexus over the direct gigabit link.

| | Alpine 6.18 | Rainyday 724ff8f |
|---|---|---|
| busybox sha256, 1 GiB | 125 MB/s | 98 MB/s (1.6 vs 2.7 GHz: no turbo/P-states?) |
| dd /dev/sda5 bs=1M, 1 GiB | 502 MB/s | 63 MB/s |
| ping x100 | 0.327 ms | 0.182 ms |
| TCP nuc->plexus | 936 Mb/s, 4% cpu | 20.4 Mb/s, ~0% cpu (stall-bound: a segment per tick / ACK clocking?) |
| TCP plexus->nuc | 935 Mb/s | 925 Mb/s for 10.8 s, then hang |

Items, most important first:
1. The hang: ~1.17 GiB received at 925 Mb/s, then nothing from the NUC: no ARP replies, link
   up. NIC path or the whole system unknown (headless). Repro: plexus `iperf3 -s -B 10.66.0.1`;
   NUC `iperf3 -c 10.66.0.1 -t 15 -R` (Alpine's iperf3 on sda6 bench/, LD_LIBRARY_PATH=bench/usr/lib).
   Suspects: e1000e RX ring wrap/refill, a 32-bit counter (~1.2 GiB is not 4 GiB though), the
   receive window/sequence handling, memory exhaustion. 0079 (replug) may be the same bug.
2. TCP send 20 Mb/s: ~0% cpu, so it waits: send window/cwnd, delayed ACK or Nagle interplay,
   or one segment per timer tick.
3. AHCI 63 MB/s raw: one command at a time, small transfers, or polling (NCQ, PRD size).
4. CPU: no P-states/turbo (intel_pstate/ACPI _PSS): 1.6 GHz vs 2.7.
Also: the iTCO watchdog (LPC 8086:9cc3) would self-heal hangs on this headless box: logged
on 0073. The owner wants the HD 6000 (8086:1626) tested later (gpu-driver-goal: i915).
- 2026-12-05: The iperf3 -R hang (20:38, 724ff8f+itco): the 90 s receive stopped at exactly 1024 MiB, then the NUC never answered again while the iTCO watchdog (60 s) was running: the kernel lived, the network (rumpnic, wm0) died. A 15 s run (1.62 GB at 928 Mb/s) before it was fine. Added rainyday-netwatch (tools/live; rainyday.netwatch=MIN[:DEV]): MIN minutes without the gateway after it once answered, the state is written to DEV and the box reboots. tools/netwatchtest.sh passes in QEMU. Next: the NUC's cmdline gets rainyday.netwatch=5:/dev/sda6, then repeat to catch rumpnic's state at 1 GiB.
- 2026-12-06: 12-06 on the NUC (now on plug PM3, Alpine default): the iperf3 -R hang is TX in the kernel's own e1000e (I218-V, PCH; dmesg 'eth0: e1000e (PCH) at 0:25.0 (MSI)'), not rumpnic (idle). netwatch snapshots across the stall: rx +58 packets and +58 MSIs (plexus's ARPs), tx frozen at 1233880; tcpdump on plexus: nothing from the NUC after the stall; plexus ARPs unanswered. netwatch rebooted it at 333 s uptime (missed 10) into Alpine: the recovery chain works. An earlier run (12:23) stalled with the NUC's own pings still answered (missed 0) while plexus could not reach it: a second shape, also TX-side. Next: e1000.c's TX path vs Linux e1000e's PCH workarounds.
- 2026-12-06: e1000.c: (1) PCH init as Linux's e1000_initialize_hw_bits_ich8lan (CTRL_EXT b22, TXDCTL0/1 b22, TARC0 b23/24/26/27, TARC1 b24/26/30 and b28 by MULR, RFCTL NFS filtering off; Lynx Point on: packet buffer ECC + CTRL.MEHE), none of which Rainyday set; (2) a TX self-heal: the ring full and TDH unmoved for 1 s logs the card's registers and sets the card up again (as after a suspend). QEMU (no PCH model): multinictest, carriertest e1000/e1000e PASS. To test on the NUC.
- 2026-12-06: FIXED the RX hang: it was the I218's MAC-PHY clock, Linux's 'Work-around I218 hang issue' (e1000_k1_workaround_lpt_lp, for 8086:155A/1559/15A2/15A3; the NUC's is 15A3): at each 1000 Mb/s link-up K1 off, FEXTNVM6 bit 8 (REQ_PLL_CLK) on, K1 back. Without it the card took frames (TDH caught up with TDT, tx counter rising) but none reached the wire, while RX went on; EEE was not it (off at plexus: still hung). With it, UEFI boot: iperf3 -R 90 s = 9.70 GB at 925 Mb/s, again with plexus's EEE back on 9.69 GB at 924; the self-heal never fired. Still open here: TCP send 5.94 Mb/s (15 s, owner's item 1).
- 2026-12-06: FIXED TCP send (owner's item 1): 13.6 -> 859 Mb/s on the NUC (15 s), 857 over 30 s; RX 929 still. Cause, from a capture on plexus: every second a ~1.0 s silence ended by a retransmit (the fixed 1 s RTO, reset to 1 s on every ACK, no fast retransmit), and segments of 1024 B (tcp_send called output() per 1 KiB copy) plus 2331 one-byte ones (no sender SWS avoidance), which closed plexus's window (Linux's per-skb memory) and caused the losses. Fixed in tcp.c: output once per write; RFC 1122 sender SWS; RTT-based RTO (RFC 6298, Karn, 200 ms min); fast retransmit on 3 dup ACKs; a frame the card had no room for (send_seg's result, IP_FILTERED apart) sent again at the next tick. After: segments 1460, no gaps over 50 ms, plexus's window 64075-65535. QEMU: tcptest tcpclosetest epolledgetest multinictest PASS.
- 2026-12-06: Raw disk read 63 vs 502 MB/s (AHCI, owner's item 3), parked by the owner until after USB; ideas, not measured: ~1 ms per 64 KiB request where the SSD needs ~0.13. Suspects: (1) SATA link power management left on by the firmware (ALPM partial/slumber between requests; Rainyday never sets a policy, Linux's default max_performance turns it off) - if so the disk needs digging; (2) wakeup latency after the completion interrupt; (3) QD1 with 64 KiB requests (slot 0 only, no NCQ, BLK_MAX_SECTORS 128, two bounce copies, no readahead). Measure first: PxCMD ALPE/ASP, PxSCTL/PxSSTS IPM at boot; dd block sizes; per-command time.
- 2026-12-06: AHCI raw read: measured on the NUC with ahci.stats=1 (new: per-command issue->interrupt and interrupt->noticed, a line per 4096 commands) and the boot's new 'link pm' line. Not the link: PxSCTL IPM 0x3 (partial and slumber not allowed), PxSSTS active. Not the disk or the wakeup: 133 us issue->irq per 64 KiB (490 MB/s), 2-5 us irq->noticed. But 1.02 ms per request: 0.9 ms went to bsync_dev, which a raw device's read calls first, every 64 KiB (rw_user's bounce), and which walked the whole block cache (an eighth of RAM: ~256k buffers) for dirty ones. Fix: a count of dirty buffers (set_dirty/clear_dirty), no walk when none. dd /dev/sda5: 61 -> 330 MB/s (bs=64k), 337 MB/s (bs=1M); disktest (ext4, AHCI) and blktest pass. The rest to Linux's 502: 64 KiB requests at queue depth 1 (~50 us of copies, kmalloc and syscall per request while the disk idles): larger requests (BLK_MAX_SECTORS, AHCI's PRDs) next.
- 2026-12-06: AHCI, the rest (337 -> ~500 MB/s), not done: per 64 KiB request ~50 us besides the disk's 133 us, at queue depth 1 so the disk idles meanwhile. About half is copies (AHCI's bounce -> blkdev_rw's kmalloc'd bounce -> rw_user's bounce -> the user: three of 64 KiB), the rest kmalloc of 64 KiB per call, the syscall's loop and the sleep/wakeup. Larger requests alone don't help (the copies grow with them), and BLK_MAX_SECTORS is global (virtio-blk, NVMe's PRPs, hibernation size by it). Plan: (1) blkdev_rw without its own bounce (the driver's bounce straight to the caller's kernel buffer; one copy fewer, no kmalloc); (2) a per-device request limit (blkdev max_sectors, 0: BLK_MAX_SECTORS) with AHCI at 256-512 KiB, its bounce allocated contiguous instead of in the image; (3) raw reads larger than one request: the next command issued before the copy of the last (two bounces), so the disk never idles. (1)+(2) should give ~420, (3) the rest.
- 2026-12-06: AHCI steps 2+3 done (the owner: those two fix the throughput, 1 is CPU): AHCI takes 512 KiB requests (blkdev max_sectors per disk, 0: the old 64 KiB; its buffers contiguous, allocated at attach, the image's 64 KiB bounce the fallback); a block device read or written as a file moves up to 1 MiB a call (rw_user's bounce, BLK_RAW_MAX); blkdev_rw reads whole sectors straight into that buffer (no bounce of its own: step 1's half); and a read of more than 64 KiB reads the next as many ahead into a second buffer while it copies out and the caller copies to its user (one command at a time all the same; whoever comes next settles it; a write or any other read drops it). NUC, dd /dev/sda5: bs=1M 479 MB/s (twice; Alpine 502), bs=4M 470, bs=64k 399 (64 KiB commands, no read ahead). sha256 of the same 512 MiB read at bs=64k, 1M, 4M: equal. Note: ahci.stats=1 itself costs ~25% (clock reads in the interrupt and per command): its numbers are for the breakdown, not the rate. blktest, disktest (ext4, AHCI) pass. Next: ext4 (poke-bc's rerun: write+fsync 80 vs 326 MB/s, read after remount 155 vs 476).
- 2026-12-06: ext4 on the NUC (poke-bc's test: 1 GiB dd conv=fsync to sda6, remount, read): probes showed write 14 s of which 8.9 s crc32c (byte at a time; 2.3 GB checksummed for 1 GiB written: the 4 KiB block bitmap on every block allocated; rm of the file another 5.3 s) and disk 3.4 s; read: 262k single-block disk reads, read ahead never fired (the extent tree's leaf, read from the cache on every lookup, moved last_read). Fixed: crc32c in lib/ (the CPU's crc32 instruction where CPUID says SSE4.2, arch/x86_64/crc32c.S, general registers only; slicing by 8 elsewhere), read ahead keyed on where the disk's last read ended (cache hits don't count), runs up to the disk's own most (RUN 128 blocks: 512 KiB on AHCI, which then reads ahead in the driver as well). NUC: write+fsync 74 -> 205 MB/s (Alpine 326), read after remount 155 -> 474 (Alpine 476), rm of 512 MiB 0.27 s. disktest ext4 (AHCI 4k, virtio 1k, -cpu qemu64 for the table path, pxx kernel), ext2, blktest pass. Next: the rest of the write gap.
- 2026-12-06: ext4 write, the rest: probes after the crc fix: of 4.8 s, the disk 2.7 s and the CPU (extent map, allocation, cache) ~1.5 s, one after the other. AHCI now leaves a large write (more than 64 KiB: the block cache's runs) in flight: its data copied into whichever of buf/buf2 the command in flight is not using, issued, and the caller goes on; whoever comes next waits for it first. Only on a disk with a flush command: a failed one is kept (werr, a kprintf) and the next flush returns EIO (fsync, sync, umount make one), as Linux reports writeback errors. NUC: ext4 write+fsync 205 -> 300/286 MB/s (Alpine 326), read 476/474 (Alpine 476); a 300 MB random file copied, synced, remounted: sha256 equal; e2fsck -fn of sda6 from Alpine: clean (only the live mount's orphan_present). disktest ext4 AHCI, blktest pass; pxx builds.
- 2026-12-06: CPU gap on the NUC (Alpine's own busybox binaries on both): sha256 of a file in tmpfs 101 vs 132 MB/s, awk loop 22.8 vs 17.7 s (pure user code ~25-30% slower), pipe dd|cat 900 vs 1923 MB/s, dd zero->null 4.5 vs 15 GB/s. Not the clock: IA32_PERF_CTL now asks each CPU for its highest ratio (cpu.c cpu_perf, a boot line with APERF/MPERF); it already ran at ratio 25 (~2.5 GHz) and stays there; Alpine's cpuinfo shows 2694 MHz on a busy core (~8%). The rest is still open: suspects for user code slower with no syscalls: memory type of user pages (PAT/MTRR, e.g. not write-back), timer or other interrupt rate, both threads of one core busy (SMT placement), TLB (no large pages; PCID). Next: read MTRRs/PAT of a user page and the interrupt counts on the NUC. Owner: CPU overhead itself is low priority; this is throughput of user code, so it counts.
- 2026-12-06: made the performance umbrella (the owner): state summarized above.
- 2026-12-10: User code gap closed (d6b5c36 + the switch). cpubench (static, same binary) on the NUC: the awk loop 17.6 s Alpine vs 19.0 s Rainyday f9eecf2, ALU 2.38 vs 2.56 TSC ticks/iter: the whole gap was the clock, 2.5 vs 2.7 GHz. Cause: Rainyday idled with hlt (C1), where a core counts as active, so the busy core got the two-core turbo ratio. Proof on Alpine: its cpuidle states limited to C1/C1E give 2.565 ticks/iter, exactly Rainyday's; up to C3 is enough for 2.38. Fix: on Intel with MWAIT C3 sub-states, an invariant TSC and ARAT (not under a hypervisor), an idle CPU whose spells average over idle_deep_us (default 200 us; /proc/sys/kernel/idle_deep_us; idle=halt: never) waits in MWAIT hint 0x10. NUC after: ALU 2.381 ticks/iter, awk 17.66 s (Alpine 17.64), sha256 1 GiB 99 -> 125 MB/s (Alpine 125), ext4 write+fsync 164 -> 335 MB/s, raw read 490, ext4 read 492, ping 0.21 ms. Memory bandwidth and latency were already equal (read 64M 19-20 GB/s both, chase 256M 92 vs 86 ns: no large pages). Page faults are 3x Linux's (1380 vs 470 ns/page): open. TCP send today 690-780 Mb/s with C3 or with hlt alike (12-06: 857), and Alpine at the same time 925: plexus under load ~28. Without window scaling Rainyday's sender has at most 64 KB in flight, so it suffers from a longer round trip where Alpine does not: next, window scaling (RFC 7323).
- 2026-12-10: TCP gap closed (2ddfd7c + e1000 rings). TCP: window scaling (RFC 7323, ours 3), 256 KiB send and receive buffers, Reno congestion control (RFC 5681, IW10), the send buffer a ring (it was memmoved down on every ACK), the receive ring copied by memcpy. Window scaling alone took receive down to 330-390 Mb/s: e1000.c's rings had 64 descriptors, and a 256 KiB window arrives as ~175 frames at once; now 256 each (as Linux's e1000e). NUC, bench.sh with plexus at load ~20: TCP send 925 Mb/s (Alpine 925-936), receive 937 (Alpine 935), receive CPU 23%; ping 0.20 ms; sha256 127 MB/s (Alpine 125), raw read 488 (502), ext4 write+fsync 339 (326), read 492 (476). plexus's ss shows wscale:3,10. QEMU: tcptest tcpclosetest sigpipetest martiantest closetest efaulttest nfttest landlocktest epolledgetest selecttest, tools/nettest.sh (8.9 MB from the host, hash right), multinictest and carriertest with busybox-pxx53fd (the regression's: the payload's plain busybox has 19 applets and cannot run them). Open on this umbrella: page faults 3x Linux's (1380 vs 470 ns/page), pipes, CPU cost.
- 2026-12-10: Page faults: not a Rainyday slowness. Probes (throwaway build) on the NUC: ~600 ns of a 1215 ns fault inside trap(), 310 ns of it zeroing the page. Alpine with THP set to never: write fault 1438 ns/page, munmap 201, read fault 780 (the zero page): Rainyday's own 4 KiB path is faster. Alpine's 464 ns is THP (default always): one fault per 2 MiB. Moved to 0107 (THP and a zero page). Left on this umbrella: pipes (dd|cat 900 vs 1923 MB/s), CPU cost.
- 2026-12-11: Pipes: the cause was poll_chan. Every pipe read and write woke poll_chan, and every poller in the system sleeps on that one channel, so on the NUC's live system (dropbear, init, acpid, udhcpc, drivers) each 4 KiB through a pipe cost ~14 context switches and an IPI every second write (probe build: /proc/prb, not kept). Fix: a pipe wakes pollers only if pipe_poll looked at it since its last such wakeup (pollers look again, under the lock, before they sleep). Also: writes to /dev/null and /dev/zero are not copied in, and /dev/zero's reads copy from zeros in .bss (no memset+copy). Tried and dropped: a ticket lock for the big lock (fair, but on 4 CPUs idle CPUs woken by IPI queued in front of the busy ones: 4 KiB pipe 745 -> 246 MB/s natively) and keeping rw_user's 64 KiB bounces (no measurable gain). NUC (gcc kernel, this tree): dd bs=4k|cat 222 -> 1006 MB/s (Alpine 2609), bs=64k 980 -> 2626 (3200), bs=1M 1116 -> 2592 (2179), dd zero->null 1M 5729 -> 17430 (15170); a C program's 4 KiB pipe writes 246 -> 2085. QEMU -smp 2: selecttest evtest pidtest scmtest closetest efaulttest epolledgetest epollnesttest splicetest sigpipetest spawntest systest cputimetest madvtest limtest nstest peerfdtest pass. Next: the same poll_chan wakeups on sockets and ttys (unix sockets: X11, Wayland, D-Bus), and the 4 KiB pipe case (2.6x).
- 2026-12-11: Sockets and ttys: the same poll_chan change as pipes. A socket (sock_poll_wake: udp, unix, tcp through its socket or listener) and a tty (tty_poll, pty_master_poll) wake pollers only if one looked at them since the last wakeup; a unix socket's poll also marks its peer (a writer's room is the peer's ring). QEMU -smp 2: epolledgetest epollnesttest looptest peerfdtest scmtest selecttest tcpclosetest tcptest ttytest unixdiagtest unixqtest closetest credtest misctest sigpipetest efaulttest shmsharetest nstest speedtest pass. Still open: the cross-CPU pipe ping-pong (16.7 us a round at -smp 2 vs 7.6 at -smp 1) and 4 KiB pipes on the NUC (1006 vs Alpine 2609 MB/s).
