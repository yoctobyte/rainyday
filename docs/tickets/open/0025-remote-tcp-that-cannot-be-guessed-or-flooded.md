---
id: 0025
type: bug
area: net
prio: 85
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: Predictable initial sequence numbers (spoof a connection from any address), wide RST/data acceptance, sequential ports, no SYN cookies, and a null listener crash.
---

# 0025 REMOTE: TCP that cannot be guessed or flooded

Audit H2, H4, Medium SYN flood and UDP port hijack.

- ISN: RFC 6528 (a keyed hash, SipHash, of the address/port pair with a
  boot secret, plus a clock); `net/tcp.c:60`, `:159`.
- RFC 5961: RST only on an exact sequence match (else a challenge ACK),
  ACK range checked for data; trim after the RST check (`:391-424`).
- A bad ACK to a half-open connection drops it (`:434`).
- Random ephemeral ports (RFC 6056), checked against bound UDP sockets;
  delivery to the most specific socket (`net/tcp.c:570`, `net/socket.c:107`).
- SYN cookies, or a small half-open record with buffers only once
  established (`:337`).
- `enqueue_accept` with no listener: RST and close (`:805`, `:444`).
- Global IP ID; rate limits on RST and ICMP replies.

Done when: a host-side script (scapy or a small C tool over a tap) checks: ISNs of consecutive connections look random, an off-by-one RST is ignored, 1000 spoofed SYNs leave ssh reachable, an ACK after the listener closed is answered with RST; gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-18: 0022 added the basic part: the ACK for an out-of-window segment goes out at most once per HZ/2 per connection (oow_ack in net/tcp.c, Linux's tcp_invalid_ratelimit). Still open here: RFC 5961's challenge ACK for a RST or SYN in the window, and a global limit.
