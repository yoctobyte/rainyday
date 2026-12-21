---
id: 0165
type: feature
area: net
prio: 45
parent: 0164
blocked-by:
owner:
created: 2026-12-21
summary: IPv6 for real: addresses, neighbour discovery, ICMPv6, SLAAC, UDP and TCP over IPv6, routes, ip6 nftables
---
# IPv6, a real stack

Today (99c3bb6) AF_INET6 is a dual-stack stub with IPv4 inside: `::` and
`::ffff:a.b.c.d` work, every other IPv6 address is refused. The owner
(12-21) wants the real thing, so a server can run on today's networks.

## Steps

1. **Wire and addresses.** ETH_P_IPV6 in and out on e1000, virtio-net and
   tun. Per interface: a link-local address from the MAC (EUI-64), ::1
   on lo, static addresses by RTM_NEWADDR/DELADDR (AF_INET6), told by
   `ip -6 addr`. Duplicate address detection (one NS, as Linux's default).
2. **Neighbour discovery and ICMPv6:** NS/NA (the ARP of IPv6), the
   solicited-node multicast groups, echo, errors (unreachable, packet too
   big, time exceeded), router solicitation and advertisement.
3. **SLAAC:** a router's prefix makes an address and a default route
   (QEMU's slirp advertises fec0::/64, so it can be tested).
4. **UDP and ICMPv6 sockets** with real addresses; the IPv4-mapped form
   stays, so dual-stack servers work as now. Then **TCP** over IPv6
   (the pseudo-header, the MSS from the MTU).
5. **Routes:** the FIB gets IPv6 tables (`ip -6 route`, `ip -6 rule`), so
   Tailscale and WireGuard can route IPv6 too.
6. **nftables:** ip6 tables run (today they are kept, never run), and
   inet tables see IPv6.
7. **/proc/sys/net/ipv6** (disable_ipv6, forwarding, ...), what
   tailscaled and systemd-networkd read.

Not now: fragmentation (owner 12-19: not needed), extension headers
beyond skipping them, mobile IPv6, privacy addresses (maybe later).

## Done when

Rainyday in QEMU gets an address by SLAAC, pings6 out, serves nginx on
`[::]:443` to a client over IPv6, and ufw's ip6 rules are enforced.

## Log
- 2026-12-21: steps 1-3 and the netlink side of 5 (net/ipv6.c): link-local addresses (EUI-64), ::1, static addresses, NS/NA with a neighbour cache, echo replies, RS and RA, SLAAC with lifetimes, a main route table (by gateway or device, blackhole, unreachable, prohibit), ICMPv6 errors (rate limited). ip -6 addr/route/neigh. QEMU slirp: fec0::/64 by SLAAC, default via fe80::2. nft fails closed on IPv6 until it runs ip6 rules (step 6). e1000 takes all multicast (RCTL.MPE). No DAD yet.
- 2026-12-21 (2): step 4: UDP, TCP and ICMPv6 sockets over IPv6. A bind to an IPv6 address (ours), IPV6_V6ONLY on :: now takes IPv6 (no IPv4 port, as before), :: dual takes both; connect, sendto, recvfrom, accept and names with sin6_scope_id for link-local; ping sockets and raw ICMPv6 (ICMP6_FILTER), IPV6_UNICAST_HOPS. TCP: a connection over IPv6 keeps its addresses (lip/rip a keyed fold, for the ISN and cookies alone); listeners say which families they take. /proc/net/tcp6, udp6 (AF_INET6 sockets, mapped ones as ::ffff:), if_inet6. Alpine on QEMU: ping -6 (::1, own, fec0::2, fe80::2%eth0), python http.server and nginx on [::] over ::1, the global address and IPv4. Left: ICMPv6 errors to sockets, raw IPv6 other than ICMPv6, multicast groups, step 6 (nft on IPv6), step 7 (/proc/sys/net/ipv6), DAD.
- 2026-12-21 (3): step 6: nftables runs on IPv6 (no longer fails closed). ip6 and inet chains on IPv6 packets: payload (the transport header past extension headers), meta nfproto/protocol/l4proto, conntrack with 128-bit addresses (IPv4 as mapped; ICMPv6 echo by id, errors related, ND/RA/MLD untracked new), reject (TCP reset over IPv6, ICMPv6 unreachable, icmpx mapped), LOG with IPv6 addresses; ip6tables extensions icmp6, hl, rt (type), REJECT with ICMPv6 codes; ip6 tables refuse icmp and addrtype. Alpine: ip6tables REJECT on [::1] enforced, ufw enable with IPv6: ping6 to the router (ND and ct) still works. nfttest: an inet rule on IPv6 resets [::1]:7504, IPv4 to the same socket passes.
- 2026-12-21 (4): ICMPv6 errors to sockets (UDP: ECONNREFUSED and the rest, as icmpv6_err_convert; TCP: SYN_SENT ends), /proc/sys/net/ipv6/conf/{all,default,lo}/{forwarding,disable_ipv6} (0; 1 refused). Left: DAD, multicast groups (mDNS, IPV6_JOIN_GROUP), ip -6 rule, path MTU, raw IPv6 other than ICMPv6, per-interface conf dirs.
- 2026-12-21 (5): ip -6 rule: IPv6 rules beside IPv4s (net/fib.c; Linux defaults 0 local, 32766 main), fwmark/mask, invert, suppress_prefixlength, unreachable/blackhole/prohibit; IPv6 routes in any table, throw routes; SO_MARK on IPv6 sends (TCP too). fibtest: Tailscale setup over IPv6 on the TUNs.
- 2026-12-21: (6): multicast groups (IPV6_JOIN/LEAVE_GROUP, MULTICAST_IF/HOPS, local copies), path MTU (Packet Too Big kept ten minutes; UDP EMSGSIZE, TCP MSS shrinks), raw IPv6 sockets of any protocol with IPV6_CHECKSUM, DAD (one NS, a second tentative, DADFAILED on a conflict). ip rule takes "from all". Alpine: ip -6 rule with a blackhole table 52, then a table-52 route, ping6 follows. Units on gcc and pxx: inet6test fibtest rtnltest tunvnettest nfttest tcptest.
- 2026-12-21: open -> done. Done-when met in QEMU: SLAAC, ping6 to the router, nginx on [::] over IPv6, ufw ip6 rules enforced. Not done, as planned: fragmentation, privacy addresses, per-interface conf dirs (IPv4 has none either), MLD reports (switches that snoop may not forward joined groups).
- 2026-12-21: (7): fragmentation after all (owner 12-21: kernel work). net/frag.c reassembles IPv4 and IPv6 (8 packets, 30/60 s, overlaps drop the packet, repeats ignored) before the filter sees them; sends past the path MTU go out fragmented (not TCP; IP_MTU_DISCOVER DO/PROBE, IPV6_DONTFRAG/MTU_DISCOVER: EMSGSIZE). lo takes 64 KiB packets (was: >1500 dropped). IPv4 UDP and ping up to 64 KiB (were 1472). Alpine: ping -s 3000 to 10.0.2.2 answered; IPv6's fragments checked in a pcap (slirp reassembles no IPv6). Limit: 4 packets wait for an unresolved IPv6 neighbour (8 for ARP): a first datagram of more fragments loses its tail.
