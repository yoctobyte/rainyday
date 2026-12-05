---
id: 0081
type: bug
area: net
prio: 70
parent: 
blocked-by:
owner:
created: 2026-12-05
summary: poke-bc benchmarked Rainyday 724ff8f against Alpine on the NUC: a TCP receive hangs the NIC or system after ~10.8 s at 925 Mb/s; TCP send is 20 Mb/s (936 on Alpine); raw AHCI read 63 vs 502 MB/s; sha256 22% slower (no turbo/P-states?). Waits for the owner's go.
---

# 0081 NUC benchmark vs Alpine: hang after ~1.2 GiB TCP receive, TCP send 20 Mb/s, AHCI read 8x slow, no turbo

What and why.

Done when: 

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
