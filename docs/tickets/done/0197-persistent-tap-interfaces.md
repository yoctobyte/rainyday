---
id: 0197
type: feature
area: net
prio: 45
parent: 
blocked-by:
owner: rainyday-2
created: 2026-12-23
summary: ip tuntap add (TUNSETPERSIST, attaching to an interface there already) is refused; libvirt and scripts make their taps so
---

# 0197 Persistent TUN and TAP interfaces

`ip tuntap add t0 mode tap` gets EINVAL: the interface lives as long as
its descriptor (net/tun.c), TUNSETPERSIST takes only 0, and a second open
cannot attach to a name that is there. QEMU making its own tap works.

Done when: an interface made with ip tuntap outlives it, QEMU or OpenVPN
attaches to it by name (its owner or group without CAP_NET_ADMIN, as
Linux), a second attach gets EBUSY, and ip tuntap del or ip link del
removes it.

## Log

- 2026-12-23: opened, from 0191's check with a nested QEMU guest.
- 2026-12-23: open -> working. taken by rainyday-2, on branch night
- 2026-12-23: built: a persistent interface keeps its struct tun without a file; TUNSETPERSIST, TUNSETOWNER and TUNSETGROUP, attaching by name, IFF_TUN_EXCL, no link while no file has it, ip link del of a TUN or TAP, sysfs's tun_flags, owner and group, IFLA_INFO_KIND tun. user/tunpersisttest.c in the quick list. In Alpine: ip tuntap add, show, del; QEMU attaches to t0 by name and its guest answers across a bridge and a veth. IFLA_LINKINFO lost its nested flag, which Linux does not set (ip tuntap show skipped every link). Units 6/6 (tunpersisttest, tunvnettest, brtest, netnstest, rtnltest, ueventtest); OpenVPN itself not tried. No multiqueue.
- 2026-12-23: working -> done.
