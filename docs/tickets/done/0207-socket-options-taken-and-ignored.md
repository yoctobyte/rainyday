---
id: 0207
type: bug
area: net
prio: 60
parent: 
blocked-by:
owner:
created: 2026-12-24
summary: setsockopt says yes to every option it does not know: keepalive, linger, TTL, device binding, UDP segments do nothing, silently
---

# 0207 Socket options taken and ignored

`sys_setsockopt` (kernel/net/socket.c) ends in `return 0`: every option of
SOL_SOCKET, IPPROTO_IP, IPPROTO_TCP and of levels nobody knows is accepted,
done or not. That breaks the rule that what is not here is refused.
SO_RCVTIMEO was one of them: iputils' ping hung on it, any program with a
receive timeout could (fixed 2026-12-24, socktimeotest).

To do (each: do it, or refuse it with ENOPROTOOPT as a kernel without it):

- keep promises: SO_KEEPALIVE with TCP_KEEPIDLE, KEEPINTVL, KEEPCNT;
  TCP_USER_TIMEOUT; SO_LINGER (0: a reset at close); SO_RCVLOWAT;
  SO_BINDTODEVICE; SO_REUSEPORT; IP_TTL, IP_TOS, IP_MULTICAST_TTL, _LOOP,
  _IF; IP_PKTINFO, IP_RECVTTL, IP_RECVTOS; SO_TIMESTAMP; TCP_MAXSEG
- refuse: UDP_SEGMENT, UDP_GRO (a QUIC program would send its segments as
  one datagram), IP_TRANSPARENT, TCP_FASTOPEN, SO_ZEROCOPY, unknown
  options and levels
- hints, fine to accept: TCP_NODELAY, TCP_CORK, TCP_QUICKACK, SO_PRIORITY,
  SO_BUSY_POLL, SO_RCVBUF, SO_SNDBUF (read back what Linux would say)

Done when: a unit sets each option above and sees its effect or
ENOPROTOOPT, on Linux the same but for the refused ones.

## Done 2026-12-24

kernel/net/sockopt.c is a table of the options that are one number each;
what is not in it, or in socket.c, is ENOPROTOOPT, set or read. Doing what
they say: keepalive, user timeout, SYN count, linger of 0, RCVLOWAT,
MAXSEG, TTL, TOS, hop limit and traffic class (TCP's too), PKTINFO and the
others told by recvmsg and taken from sendmsg, timestamps, BINDTODEVICE,
REUSEPORT, FREEBIND, BIND_ADDRESS_NO_PORT, ICMP_FILTER, IPv4 multicast
(groups, IGMP version 2 reports: igmp.c), MSG_WAITALL. An accepted socket
has its listener's options. A connect keeps the address bind gave (it took
the route's). sockopttest; the same on Linux.

Left: SO_LINGER with a time is kept, but close does not wait (the data is
sent all the same); source filters of multicast (IP_ADD_SOURCE_MEMBERSHIP,
MCAST_*) are refused; recvmsg reads 64 KiB at most, MSG_WAITALL too;
TCP_INFO, UDP_SEGMENT, TCP_FASTOPEN, SO_ZEROCOPY are refused.

## Log

- 2026-12-24: opened.
- 2026-12-24: open -> done. sockopttest
