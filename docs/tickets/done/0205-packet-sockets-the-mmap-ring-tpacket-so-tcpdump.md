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
- 2026-12-24: done: TPACKET_V2 receive ring in net/packet.c (libpcap tries V3, then takes V2), PACKET_STATISTICS, RESERVE, IGNORE_OUTGOING, unknown options refused; lo's packets reach packet sockets; BPF's protocol load in host order. packettest; tcpdump 4.99.6 in Alpine captures on eth0, any and lo, and writes and reads a pcap file. Not there: TPACKET_V3, the send ring, fanout
- 2026-12-24: open -> done. packettest, tcpdump
