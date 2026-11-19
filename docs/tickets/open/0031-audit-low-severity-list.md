---
id: 0031
type: bug
area: security
prio: 40
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: ARP learning, broadcast echo, ping sockets' ICMP types, MSS 0, put_name over-read, netlink IFNAME, device-trusted lengths, kmalloc size wrap, mq_timedsend leak, loop name, uinput null, IPC seq wrap, MAP_FIXED_NOREPLACE.
---

# 0031 The audit's low-severity list

The Low list of docs/security-audit-2026-11-18.md, and the Medium items no other child takes (SysV
semaphore `seq` wrap, `ipc.c:636`). Small, independent; do them in
passing, or split one out when it grows. Tick them off in the log.

Done when: each item fixed or rejected with a reason, in the log.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-20: net items done (net/net.c, net/tcp.c, net/socket.c, net/netlink.c; tested by user/tcptest.c, gcc and pxx, each failing on the old kernel except netlink): ARP learns only from a unicast neighbour on the interface's subnet, not our own address, a new entry only from a packet to us (a request for our address or the reply to ours), else it only updates one there; an echo request to a broadcast or multicast address is not answered; ping sockets (SOCK_DGRAM, IPPROTO_ICMP) send type 8 code 0 only, else EINVAL as Linux; a peer MSS below 88 is raised to 88 (0 stalled the connection); netlink IFLA_IFNAME is copied and terminated (ifname_attr) before RTM_GETLINK looks it up (was strcmp on the attribute in place; not observable from a test, by reading only); the IP ID is no longer one global counter (ticket 0025). put_name (net/unix.c): already clamped to sizeof sa in the tree ("a 108-byte path has no room for its NUL"), nothing to do.
- 2026-11-20: 2026-11-20 (lead): ping sockets open to every user (seen by the network agent): kept. Linux's own default ping_group_range is '1 0' (nobody), but systemd >= 243 sets it to all groups, as Ubuntu and most current systems run; ping sockets send only echo requests (now enforced) and were made for exactly this. Rejected as a change.
