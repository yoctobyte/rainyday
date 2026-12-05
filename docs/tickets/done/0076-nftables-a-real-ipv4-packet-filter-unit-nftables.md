---
id: 0076
type: feature
area: net
prio: 2
parent: 0070
blocked-by:
owner:
created: 2026-12-05
summary: nft(8) rulesets enforced on IPv4 input and output; anything not enforced is refused
---

# 0076 nftables: a real IPv4 packet filter (unit NFTABLES)

Today (aeb067d) the NETLINK_NETFILTER socket opens and reports an empty
ruleset. Every change is refused, so nothing is accepted without being
enforced. Firewalls (nft scripts, firewalld) and systemd-networkd's
IPMasquerade=/NFTSet= need the real thing.

The rule throughout: a batch is applied whole or not at all, and anything
the filter can't enforce (an expression, a hook, a family) refuses the
whole batch with EOPNOTSUPP. A ruleset is never half taken.

Stages:
1. Unit NFTABLES (kernel/net/nft.c). Tables (families ip and inet) and
   chains: base chains of type filter on input and output, with priority
   and policy; regular chains. Transactional batches, generation, dumps.
   The hooks are called from net_rx_ip_local (input) and ip_send /
   ip_send_packet (output), and a chain's policy is enforced.
2. Rules: immediate (verdicts: accept, drop, jump, goto, return,
   continue), cmp, payload (network and transport header), meta (len,
   protocol, nfproto, l4proto, iif/oif, iifname/oifname, skuid/skgid),
   bitwise, counter. Rules are dumped back so `nft list ruleset` shows
   them.
3. Sets (anonymous and named, constant elements, intervals) and lookup;
   ct state through a small connection tracker; reject.
Later: NAT (we don't forward), IPv6 (no IPv6 stack yet), log.

Done when: `nft -f` with a typical host firewall (policy drop on input; lo,
established and ssh accepted) is enforced in QEMU, an nfttest proves the
drops and accepts, and `nft list ruleset` shows the rules back.

## Log

- 2026-12-05: opened.
- 2026-12-05: Stages 1 and 2 in (unit NFTABLES, kernel/net/nft.c): tables (ip, inet; dormant), base chains of type filter on the five hooks with priority and policy, regular chains, jump/goto/return (loops and more than 16 deep: ELOOP), rules with immediate, cmp, range, payload (network, transport), meta (len, protocol, nfproto, l4proto, iif/oif, iifname/oifname, iiftype/oiftype, mark), bitwise (mask/xor), byteorder, counter. Batches whole or not at all (on a copy, swapped in); anything else refused with EOPNOTSUPP. Hooks: prerouting/input in net_rx_ip_local (lo's too), output/postrouting in ip_route; a filtered UDP or ICMP send is EPERM, as Linux. Dumps give the rules back as sent, the counters' values in; single gets acked when asked (nft reads to the ack). nfttest: drops on input and output over lo, a counter, a refused batch leaving nothing, ELOOP, a jump, a policy drop, delete; runs on Linux the same. In the image: nft -f of a host firewall (policy drop; iif lo, tcp dport 22, udp counter, icmp echo-request), nft -a list ruleset shows it back, delete by handle, flush; ct state and a set literal: 'Operation not supported'. Next: stage 3 (sets and lookup, ct state, reject).
- 2026-12-05: Stage 3 in: connection tracking for ct state (TCP/UDP by ports, ICMP echo by id, others by address; ICMP errors quoting a tracked flow related; a new flow kept only once its packet passed input or postrouting; Linux's default timeouts; on only while a rule asks); sets (anonymous with __set%d named, constant after their batch, gone with their last rule; named; exact and interval; elements added and deleted; set and element dumps) and lookup (also inverted); reject (tcp reset, icmp and icmpx unreachable; never to an ICMP error, a reset, a broadcast or a later fragment; 1000 a second). Rules dump lookups and jumps by name. Found with nft --debug=netlink: libnftnl numbers set elements 1, 2, ... (Linux does not check), now taken. nfttest covers each. In the image: a host firewall with ct state established,related and invalid, iif lo, a named set, an anonymous set with a range, icmp echo, reject with tcp reset and a counted final reject: nft -f takes it, nft list ruleset shows it back as written, add element works, flush. Left for later (refused, EOPNOTSUPP): maps and verdict maps, NAT, log, limit, meta skuid/skgid, ct beyond state, IPv6 (no IPv6 stack), netdev/bridge/arp families, owner tables.
- 2026-12-05: open -> done. Done: a typical host firewall is enforced (nfttest) and nft lists it back.
