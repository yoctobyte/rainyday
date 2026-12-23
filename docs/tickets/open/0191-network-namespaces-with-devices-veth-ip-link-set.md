---
id: 0191
type: feature
area: net
prio: 35
parent: 0164
blocked-by:
owner:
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
