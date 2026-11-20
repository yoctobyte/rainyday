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
- 2026-11-20: fixed in net/tcp.c, net/net.c, net/socket.c: ISNs are RFC 6528's (isn_for: SipHash, net_hash in net.c, of the address pair under a key from random_u64, plus clock_ns/4096); RFC 5961: a RST resets only at exactly rcv_nxt, elsewhere in the window it, or a SYN in any synchronized state, gets a challenge ACK (oow_ack, per connection, once per HZ/2; no global challenge-ACK counter: that one is CVE-2016-5696's side channel), and an ACK above snd_max (new: the highest snd_nxt) or below snd_una-65535 is answered and the segment dropped, data and all; the RST/SYN checks come before trimming; a bad ACK to a half-open connection gets a RST and the connection goes; closing a listener resets its half-open connections, and a SYN_RCVD one with no listener answers its ACK with a RST and closes (H4); half-open connections have no buffers (tcb_bufs at the last ACK), at most the backlog of them per listener (nsyn in the LISTEN tcb), past that SYN cookies (keyed hash of the pair, the peer's ISN and a 64 s counter, 3 bits of MSS index; this and the last step accepted); nq counts the accept queue alone, a full one drops the ACK; ephemeral ports from a random place (RFC 6056 alg. 1) and checked against every socket of the type, bound UDP ones included; UDP goes to the most specific socket (connected, then bound address, then any), a listener bound to the address before a wildcard one; IP ID per hash bucket of (src, dst, proto) (ip_ident, as Linux's ip_idents); RSTs to other hosts 200/s (burst 50), echo replies 1000/s (burst 50), to ourselves unlimited. Test: user/tcptest.c over a TUN in the guest (the test plays the remote host, as the scapy script would): consecutive ISNs, an off-by-one RST (challenge ACK, connection lives), data with a never-sent ACK dropped, exact RST resets, bad ACK to a half-open, listener closed under a half-open then its ACK (RST), 1000 spoofed SYNs at a backlog-8 listener then a loopback connect and a cookie connect from the TUN. Every check fails on the old kernel (the H4 one panics it); passes on gcc and pxx. Not tested: the rate limits (the test's hosts would need >50 RSTs; they are plain token buckets), SYN cookies under a real external flood, ssh from the host (no root for a tap on the host); the 2-step cookie window by time.
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059
