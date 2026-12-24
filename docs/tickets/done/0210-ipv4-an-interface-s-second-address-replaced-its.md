---
id: 0210
type: bug
area: net
prio: 55
parent: 
blocked-by:
owner:
created: 2026-12-24
summary: RTM_NEWADDR kept one IPv4 address an interface; a second one, a peer, a lifetime, a label were taken and lost, silently
---

# 0210 IPv4: an interface's second address replaced its first

An interface had one IPv4 address and one mask. `ip addr add` of a second
one said yes and dropped the first. A peer address (OpenVPN's, any
point-to-point link) was ignored, so the peer had no route; a lifetime
(networkd, dhcpcd) never ran out; `ifconfig eth0:1` was ENODEV; a route's
`src` was shown and not used; a policy rule with a selector the kernel does
not know (a uid range, ports, an interface) lost it, and then matched
everything. All against "what is taken is enforced".

Done when: an interface has several addresses as on Linux, and
user/addr4test.c gives the same on Linux and here.

## Log

- 2026-12-24: opened.
- 2026-12-24: done, in net/addr4.c. A list an interface (256 at most): the first of a subnet primary, the next secondary; a primary's end takes them along, or with net.ipv4.conf.*.promote_secondaries the first takes its place. Peers, lifetimes (told to rtnetlink's listeners when they run out), labels and the ioctls' NAME:x, broadcast as given, noprefixroute, a metric; EEXIST and NLM_F_REPLACE; other addresses on lo. ARP answers for each address, asks from the one on the subnet, and takes the answer of a gateway that is on no subnet of ours (a /32 with an on-link route, as hosting providers give). The source address is the route's `src`, or the one on the next hop's subnet; masquerade too. A subnet's own route may be deleted (dhcpcd puts its own); a route is deleted only by its own gateway, protocol and source. A UDP connect with no route is ENETUNREACH (it succeeded). Rules: FRA_PROTOCOL kept; unknown selectors EOPNOTSUPP. The 10.0.2.15 the kernel gives eth0 at boot goes when the first address is given, as before.
- 2026-12-24: user/addr4test.c compared with Linux 6.18 (Alpine's kernel in QEMU): the same on both. Not as Linux: ARP answers only for the asked interface's own addresses (Linux: any of the host's); the last address gone leaves the interface's other routes; lo's addresses have no lifetimes. (A rule's other selectors: done the same day, in 0070's log.)
- 2026-12-24: open -> done. landed
