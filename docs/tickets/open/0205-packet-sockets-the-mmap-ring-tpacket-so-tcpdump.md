---
id: 0205
type: feature
area: net
prio: 35
parent: 
blocked-by:
owner:
created: 2026-12-24
summary: tcpdump stops at the mmap of its ring; plain recvfrom on packet sockets works
---

# 0205 packet sockets: the mmap ring (TPACKET), so tcpdump runs

tcpdump (libpcap 1.10) stops at "can't mmap rx ring: No such device":
packet sockets work here with recvfrom, but libpcap wants
PACKET_VERSION, PACKET_RX_RING and an mmap of the ring, and has no other
way. (Before that it stopped at SIOCETHTOOL's ENOTTY; now EOPNOTSUPP.)

Needed: TPACKET_V2 and V3 rings (libpcap tries V3 first), poll on them,
PACKET_STATISTICS, and classic BPF filters on the socket
(SO_ATTACH_FILTER: see whether packet sockets take them).

Done when: `tcpdump -ni eth0 icmp` shows a ping in Alpine, and a test
reads packets from a ring.

## Log

- 2026-12-24: opened.
