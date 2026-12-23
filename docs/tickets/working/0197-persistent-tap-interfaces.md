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
