---
id: 0156
type: feature
area: proc
prio: 40
parent: 
blocked-by:
owner:
created: 2026-12-17
summary: the kernel half of 0155's NT call path: one read takes every queued request, one write every reply; a queued call wakes NOT's pollers only
---

# 0156 /dev/rulsw: batched reads and writes, NOT's pollers woken alone

Kin of 0155 (NOT throughput). 0155's kprof (ntbench, APP mode, b6c7d3d): per NT call NOT polls, reads one request and writes one reply. poll 3.8 us, read 1.8 us, write 1.4 us (the big lock held 3+ us). And each queued call woke every poller in the system (wakeup(&poll_chan)), not only NOT.

Kernel side:
1. A read of /dev/rulsw gives as many queued requests as fit (at least one: it waits for it, or EAGAIN). NOT's read of one request's size works as before.
2. A write takes every whole reply in it. It stops at the first one refused: the count before it, or that one's error. Less than one reply is EINVAL. Half a reply at the end is left over (a short write).
3. A queued request wakes only the pollers keyed to /dev/rulsw (poll_key and poll_wake_key, as eventfd's).

NOT's side is rainyday-userspace's: read a burst in one read and answer it in one write, and use poll only when the read would block.

Done when: user/rulswbatchtest passes (quick list), and NOT's single-request reads and writes still work (its suite).

## Log

- 2026-12-17: opened.
- 2026-12-17: batched read and write, keyed poll wake (rulsw.c); rulswbatchtest ok in units (3 NT children: one read takes 3 calls, one write answers 3, stop at an unknown tag, half a reply left over, EINVAL under one reply, delegated exits carry the statuses). Left open for NOT's side and a kprof re-run (rainyday-userspace).
- 2026-12-17: open -> done. NOT reads 16 at a time since 80130df (rainyday-userspace): process_vm_readv per request 4.56 -> 0.79 us, all NOT syscalls 9.5 -> 6.0, their kernel time 26.6 -> 16.1 us (ntbench, kprof; plexus loaded, ratios). rulswtest, d3d8-ddraw, sdlrender, winmerge and dosboxx PASS on e40f961.
