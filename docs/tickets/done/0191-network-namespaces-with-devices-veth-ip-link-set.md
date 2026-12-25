---
id: 0191
type: feature
area: net
prio: 35
parent: 0164
blocked-by:
owner: rainyday-2
created: 2026-12-23
summary: veth pairs and links moved into another network namespace: what podman, Docker and libvirt's per-guest networks need
---

# 0191 Network namespaces with devices: veth, ip link set netns

Found in 0164's inventory (item 6). Today the first network namespace has
every device; another has only its own loopback (net.c's net_in_first
gates every device path), and RTM_NEWLINK makes only bridges. Containers
(podman, Docker, LXC, systemd-nspawn's --network-veth) and libvirt's
per-guest networks put one end of a veth pair into the container's
namespace and the other on a bridge in the host's.

The work, roughly:
- A device's namespace (a netdev's owner; 0 the first), and the lookups
  (nl_dev, by name, by index, link dumps, sysfs's class/net) seeing only
  their namespace's devices.
- Per namespace: addresses, routes and rules (fib.c), neighbours (ARP,
  ND), the filter's tables and conntrack (nft.c), the sysctls that are
  global now (0190 makes another namespace's writes EOPNOTSUPP).
- veth (RTM_NEWLINK kind veth with VETH_INFO_PEER): a pair whose frames
  cross; `ip link set DEV netns PID|NAME` (IFLA_NET_NS_PID, IFLA_NET_NS_FD);
  a namespace's devices back to the first when it ends (veth: deleted, as
  Linux).
- macvlan/ipvlan later, if wanted.

A large change through net.c, ipv6.c, netlink.c, fib.c and nft.c: its own
batch of tests (every net unit, tunvnettest, brtest, fibtest, nfttest).

Done when: `ip link add v0 type veth peer name v1; ip link set v1 netns
N` and addresses on both ends carry ping and TCP between the namespaces;
v0 on a bridge with a tap reaches a QEMU guest; podman runs a container
with its default (bridge) network.

## Log

- 2026-12-23: opened.
- 2026-12-23: a design for the owner to say yes or no to (no code yet).

  **Approach: tag, don't copy.** The tables stay where they are, global
  and of the sizes they have; each entry gets the namespace it belongs to,
  a small number (0 the first, up to NETNS_MAX, 16 to start: an unshare
  past it ENOSPC, as Linux's max_net_namespaces), and every lookup adds
  "and it is the namespace at hand". The other way, a struct of every
  table per namespace, moves ~40 tables and all their code at once: tags
  can land table by table, with nothing changing while every device is
  still in namespace 0. The cost: the tables' room is shared (one
  namespace could fill the ARP cache for all), so later a per-namespace
  share of each (a quota at insert), as Linux's gc_thresh per netns.

  **What gets the tag** (file: tables):
  - net.c: netdevs (the device's namespace: the root of it all),
    arp_cache, pending (ARP's queue), netif's gw/dns/gw_index (an array by
    namespace), ip_forwarding, ip_rp_filter, icmp_rate.
  - ipv6.c: addrs, routes, pmtus, nds; ll_done/rs_left/rs_next are per
    device already (they follow it).
  - fib.c: routes, rules, rules6 (each namespace starts with Linux's
    default rules: made at the namespace's first use).
  - frag.c: fqs. bridge.c: fdb follows its bridge's device.
  - nft.c: tables (each namespace its own ruleset, genid, handles), the
    hooked/natc/hooked6 arrays by namespace number, flows and nats tagged.
  - sockets: already their namespace's (sock's ns, net_use).
  - sysctls: 0190's globals become arrays by namespace; another
    namespace's writes then taken instead of EOPNOTSUPP.

  **Packets.** Out: a socket's send already runs in its namespace
  (net_use). In: a frame from a device is handled in the device's
  namespace (net_ctx set around net_rx: the mechanism exists), so routing,
  ARP, the filter and the socket lookup see only that namespace's. Each
  net_in_first() gate (net.c 15, netlink.c 19, ipv6.c 3, packet.c 3,
  nft.c 2, tun.c 1, procfs.c 5) becomes "the device's namespace is the one
  at hand" or goes.

  **Locking.** All of it runs under the big lock, as now: no new locks.
  A namespace's end: its holds count (ns.h: sockets and packets in it,
  loopq's included) reaches 0, then its veths are deleted (with their
  peers, as Linux), its other devices go back to namespace 0 (down, their
  addresses flushed), and every entry with its tag is cleared; the number
  is free again only after that.

  **Steps, each landing on its own (with the net units: tcptest,
  inet6test, fibtest, nfttest, brtest, tunvnettest, martiantest, closetest,
  sysctltest, multinictest):**
  1. Namespace numbers; netdev's tag; device lookups (nl_dev, by name,
     link dumps, /sys/class/net, /proc/net/dev, SIOCGIF*) see their
     namespace's. Nothing visible changes (all devices in 0).
  2. Frames in handled in their device's namespace; the net_in_first()
     gates rewritten.
  3. ARP, ND, IPv6 addresses, routes, rules, pmtu, fragments tagged; netif's
     and the sysctls by namespace.
  4. nft per namespace (rulesets, hooks, conntrack, NAT).
  5. veth (RTM_NEWLINK kind veth, VETH_INFO_PEER; a frame out of one end
     is net_rx on the other, in its namespace).
  6. ip link set DEV netns PID|NAME (IFLA_NET_NS_PID, IFLA_NET_NS_FD):
     down, flushed, moved (a name taken there: EEXIST, as Linux), a
     uevent each side. A namespace's end as above.
  7. A netnstest unit (veth across two namespaces: ping, TCP, nft in each,
     the end of one), then podman's default bridge network in Alpine.
  Roughly 1-2 days for 1-6 with tests; step 1 alone is small.
- 2026-12-23: decided (the owner let me decide this one, directly): go: build it in the seven steps above, after 0163's cheap mitigations and 0192's second measurement. Why: the one large gap 0164 lists, and the design keeps the existing locking.
- 2026-12-23: taken by rainyday-2 (agreed with the kernel session): built tonight on a branch, step by step.
- 2026-12-23: open -> working.
- 2026-12-23: built, all seven steps, on a branch (merged with main 28f5b18d). As designed but for: the tag is a pointer to the namespace, not a number (no NETNS_MAX), and what a namespace has one of (gateway, sysctls, rulesets) is on the heap with it; a namespace's end runs in a kernel thread, in the background as Linux's; the tables' room is still shared, without a quota per namespace. /sys/class/net shows the first namespace's interfaces only.
  Real tools asked for more, each fixed as Linux has it: namespace files bind-mounted (ip netns, podman); /proc/PID/exe and execveat keep the file's mount (crun ran itself again without end); a FIFO opened to read before any writer is not at its end for poll (crun's 'start' got SIGPIPE); statfs flags of the RAM root; MS_BIND before the propagation flags; fchmod on a socket; /proc/thread-self; EBUSY for unlinking a mount point; IFA_F_NODAD; ESRCH for a default route that is not there; settings per interface in /proc/sys/net/ipv{4,6}/conf/NAME (rp_filter, route_localnet, arp_notify, accept_ra, autoconf, accept_dad: done, not only taken); packet marks in nftables and iptables (MARK, -m mark, ip rule fwmark for forwarded packets); a link message with flags and mask 0 leaves the link up.
- 2026-12-23: tests at bb7c1ac4 (seven, 4 CPUs): the quick unit list 148/148 (gcc; netnstest and exemnttest new); pxx 6/6 and clang 4/4 of the units nearest; tools/nettest.sh passes; aarch64, riscv64, armv7, armv6, loongarch64 and esp32s3 build (their units not run). tools/netnscheck-guest.sh in Alpine: veth across namespaces, a bridge, ping both ways, TCP to the internet by NAT, marks, a namespace's end; podman runs a container without a network and on its default bridge (ping to the gateway, wget by NAT and DNS), with crun, cgroups off, --ulimit nofile=1024:1024 (0196) and the vfs driver (0198). v0 on a bridge with a QEMU guest's tap: ping and TCP from the other namespace to that guest (QEMU by TCG inside Alpine; under our KVM the guest does not boot: 0166); ip tuntap add is not there (0197).
- 2026-12-23: working -> done. every 'Done when' line holds; lands on main in the morning.
- 2026-12-25: net.ipv6.conf.{all,default,lo,NAME}.hop_limit (1..255), done and not only taken: a router's advertisement sets its interface's (it was the namespace's before), a new interface has default's, a route's hoplimit goes first, IPV6_UNICAST_HOPS reads what a packet would get. networkd wrote it at each boot and logged a failure. routemtutest: ok on Linux 6.18 and here (gcc, pxx, clang).
