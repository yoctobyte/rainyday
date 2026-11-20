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
- 2026-11-20: Non-network items (branch fix-misc): kmalloc refuses a size whose header and page rounding would wrap or whose page count passes 32 bits (no caller found; by review). SysV IPC: sleepers in semtimedop, msgsnd, msgrcv keep a 64-bit generation, not the 14-bit seq that wrapped after 16,383 remove/create cycles (by review: the wakeup comes long before 16,383 cycles in a test). uinput: UI_DEV_DESTROY makes the next device before it lets the old one go, so u->dev is never 0 (out of memory: ENOMEM, device kept). MAP_FIXED_NOREPLACE: already by regions (1ec7769, ticket 0019); the same page-by-page walk was left in msync/mincore's range_mapped, now by regions too; rangetest maps 16 TiB PROT_NONE and runs NOREPLACE, msync, mincore over it (the old kernel did not finish in 60 s; now instant; Linux, gcc, pxx ok). Device lengths: virtio-net takes a used length only up to its buffer, ignores (does not repost) an id that is not one of its descriptors, and reclaims at most its own tx descriptors; e1000/igb take a written-back length only up to BUFSZ (untested: needs a hostile device model). Rejected: the mq_timedsend leak (since 0024 a copy that cannot be made returns EFAULT and the message is freed; no exit mid-copy any more); the loop name (terminated since 17cb428, 0024). Left: put_name (net/unix.c, with the network items); a device that keeps setting DD or moving its used index keeps the IRQ handler looping (no budget).
- 2026-11-20: 2026-11-20 (lead): after the merges, the agents' out-of-scope finds handled: e1000/igb and virtio-net interrupt handlers take at most a ring's worth per interrupt; pagemap's exclusive bit counts DMA pins out; statx gives a pipe's or socket's number as fstat; pidfd_send_signal to a process group carries the caller's siginfo; /proc/<pid> is root's while the process is not dumpable (procfs_owner on every id or dumpable change). What is left went to 0059.
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059
