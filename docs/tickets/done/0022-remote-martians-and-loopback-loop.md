---
id: 0022
type: bug
area: net
prio: 95
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: One SYN with source = destination hangs the machine; packets to 127/8 and from our own addresses are accepted from the wire.
---

# 0022 REMOTE: martian packets dropped; the loopback queue cannot loop

Audit C6 (**reproduced** from a local raw socket: the VM froze) and H3.

- `to_us` (`net/net.c:159`) accepts 127/8 on any interface. 127/8 only on
  `lo`; from a real interface drop any packet whose source is 127/8, one
  of our addresses, 0.0.0.0 (except DHCP), a broadcast or multicast, and
  whose destination is 127/8.
- `loop_send` (`net/net.c:363`) drains a queue it refills, interrupts off
  and the big lock held. Bound the work per call (one pass over what was
  queued when it started; the rest later, from a deferred context).
- `net/tcp.c:405`: an ACK answering an out-of-window segment that is
  itself a bare ACK feeds the loop; RFC 793's rule, plus 0025's challenge
  ACK rate limit.

Done when: `tools/` net test: from the host (QEMU user net or a tap), a SYN with source = the guest's address, and a packet to 127.0.0.1 through eth0, both dropped and the guest answers ping after; the raw-socket self-SYN no longer hangs; gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-18: open -> working. claimed by rainyday
- 2026-11-18: fixed: packets from an interface (net_rx, net_rx_l3) pass martian() first: dropped from 127/8 or to it, from our own addresses, from multicast/broadcast, from 0.0.0.0 unless to a broadcast (DHCP); the loopback path (loop_run) is unchanged. loop_send handles what was queued when it started; the rest at the next call or net_timer (which runs it before the any_up check). TCP's ACK for an out-of-window segment: at most one per HZ/2 per connection (oow_ack; the rest of the challenge-ACK work is 0025). user/martiantest.c (quick list): a TUN interface plays the wire (the 'from the host' check of the ticket, done inside the guest: the same code path, net_rx_l3); configured by ioctl, no 'ip'. The old kernel delivers every martian, then hangs on the self-addressed SYN (timeout); fixed: ok. Not run on Linux: it needs root or a user namespace, and plexus blocks unprivileged ones. Full regress (both kernels): 127 ok once two old problems were fixed (see the commit after this one).
- 2026-11-18: working -> done.
