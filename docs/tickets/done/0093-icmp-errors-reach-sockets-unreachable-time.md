---
id: 0093
type: feature
area: net
prio: 70
parent: 
blocked-by:
owner:
created: 2026-12-10
summary: Rainyday's ICMP does echo only: errors from routers and hosts are dropped, none are sent for closed UDP ports, an unanswered ARP is silent; sockets never hear (split from 0091)
---

# 0093 ICMP errors reach sockets: unreachable, time exceeded; port unreachable sent; ARP failure as host unreachable

Found through NOT (0091: ping's and tracert's ICMP errors under NOT). The
kernel's ICMP (kernel/net/net.c icmp_rx) handles echo requests and
replies only. As Linux does, it should:

- Take ICMP errors in (destination unreachable 3, time exceeded 11,
  parameter problem 12; source quench ignored): from the quoted IP header
  and first 8 bytes, find the socket (UDP by addresses and ports; TCP by
  its connection; a ping socket by its id) and tell it: a connected UDP
  socket's next call fails with the errno (ECONNREFUSED for port
  unreachable, EHOSTUNREACH, ENETUNREACH...; SO_ERROR); a connecting TCP
  socket fails at once on hard errors (port/protocol unreachable) and,
  for the soft ones (host, net), when its retries end; with IP_RECVERR
  set, a sock_extended_err (SO_EE_ORIGIN_ICMP, type, code, the sender as
  offender) on the error queue (recvmsg MSG_ERRQUEUE, POLLERR).
- Send them: port unreachable for a UDP datagram no socket takes (rate
  limited, as icmp_rx's replies; not to broadcasts), protocol unreachable
  for an unknown protocol.
- An ARP that gets no answer (retries, then about 3 s): the parked
  packets dropped and their senders told: host unreachable (the local
  host as the offender), as Linux's neighbour failure.

Tests: a VM with a network (QEMU user net) for the ARP case and UDP to
a closed port on the host side; lo for port unreachable to ourselves
(UDP connect + send to a closed port: ECONNREFUSED on the next recv);
a ping socket with IP_RECVERR getting the ARP failure; NOT's ping
(rulswtest) showing "Destination host unreachable".

Done when: all of the above, with those tests.

## Log

- 2026-12-10: opened.
- 2026-12-10: Kernel: ICMP errors (3, 11, 12) to UDP, ping and TCP sockets (Linux's errno table, hard/soft); IP_RECVERR + recvmsg(MSG_ERRQUEUE) with sock_extended_err and the offender; POLLERR; port unreachable sent (rate limited, quoting up to 576 bytes); an unanswered ARP (3 s) tells its sender host unreachable. nettest icmperr (tests/net.sh) passes on gcc and pxx kernels and matches Linux. Left: protocol unreachable; TCP's case untested; NOT's ping under rulswtest.
- 2026-12-10: Neighbours: RTM_GETNEIGH dumps the ARP cache, /proc/net/arp added (ip neigh, busybox arp, NOT's arp -a). NOT's ping shows 'Destination host unreachable' from an unanswered ARP (rulswtest, gcc and pxx kernels).
- 2026-12-10: Protocol unreachable sent for a protocol no raw socket takes (nettest icmperr: proto 253 via IP_HDRINCL, seen by a raw ICMP socket; gcc and pxx). Done. Not covered by a test: TCP's side (tcp_icmp_err: hard errors end a connect at once, soft ones are told when the retries run out), written to Linux's table.
- 2026-12-10: open -> done.
