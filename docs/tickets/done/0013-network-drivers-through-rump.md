---
id: 0013
type: feature
area: net
prio: 50
parent:
blocked-by:
owner: 
created: 2026-11-15
summary: Several network interfaces, TUN/TAP, and NetBSD's NIC drivers as processes through rump.
---

# 0013 Network drivers: several interfaces, TUN/TAP, NetBSD's drivers through rump

State: done (2026-11-26).

Real machines mostly have NICs the kernel does not drive (Realtek
8111/8168 on most consumer boards, Intel I225/I226 on newer ones), and
QEMU and VirtualBox cannot emulate those. NetBSD has drivers for nearly
all of them. Through rump they can run as ordinary processes over the
device gate, as usbhid does, instead of each being written here.

Done when: in QEMU, rump's `wm`, `pcn` and `vioif` each drive a card as
a process, and the card's traffic goes through Rainyday's own TCP/IP stack
(ping, a TCP transfer, DHCP) on an interface beside the kernel's e1000;
gcc and pxx; in regress.

## Steps

1. **Several network interfaces.** Today the stack has one Ethernet
   interface (the global `netif`, first card only). It needs an array:
   each interface with its name, index, MAC, address, state, counters
   and send function; the outgoing interface chosen per packet (its
   subnet, else the default route's); netlink (`ip link/addr/route`),
   sysfs, /proc/net and AF_PACKET listing all of them. Every e1000,
   e1000e, igb and virtio-net card then gets an interface.
   *Done:* up to eight interfaces; e1000 takes up to four cards.
   tools/multinictest.sh (virtio-net, e1000e, igb on three networks,
   DHCP on two, a fetch through each). Its guest uses pxx's busybox
   since 28292a07c7 (the host's before). Before that: pxx's bound only
   AF_INET up to 9685a15027 (89ec512880 fixed it); variables set with
   putenv/setenv were lost across exec, so udhcpc's script got no
   $interface (fixed in 3576cc8d67); and its busybox config left out
   FEATURE_FANCY_PING, so `ping -c N` was not understood (the config,
   not pxx: gcc with the same config says the same). Its config also
   leaves out FANCY_HEAD/TAIL, so the tests say `tail -n N`.
2. **TUN/TAP** (Linux's `/dev/net/tun`, `TUNSETIFF`): a process makes
   an interface; frames the stack sends to it are read from the fd, and
   frames written to the fd are received. This is to network drivers
   what uinput is to usbhid and NBD to USB disks.
   *Done:* net/tun.c. TAP (a random locally administered MAC) and TUN
   (an l3 interface: no ARP, ARPHRD_NONE), with or without struct
   tun_pi; the name from the request, or tapN/tunN; it goes when the
   file is closed (TUNSETPERSIST: off only). netlink, sysfs (made and
   removed with it) and /proc/net/dev show it, with its drop counters.
   tools/tuntest.sh: user/tapecho plays the host behind a TAP and a
   TUN; ping through each, a full-size frame, and the interfaces gone
   after.
3. **The rump PCI glue over vfiodev** (about 400–600 lines, estimated in
   0011's spike), and a frame bridge from rump's ifnet to a TAP fd.
   First with `wm` (QEMU's e1000/e1000e/igb), `pcn` and `vioif`; built
   by gcc, then pxx (the toolchain is the main risk: docs/rump-usb.md).
   *With gcc:* drivers/rumpnic (docs/rump-nic.md). wm (e1000, e1000e,
   igb) and pcn (pcnet) each drive QEMU's card as a process, and Rainyday's
   own stack does DHCP, ping and a TCP fetch through it, also under the
   IOMMU; tools/rumpnictest.sh, in regress. Found on the way and fixed:
   the gate's BARs are virtual now (sizing works, as with Linux), and
   vfiodev's DMA memory is aligned in its virtual address too. With
   `-u USER` it gives up root under seccomp, as usbhid does (shared code
   now: drivers/lib/confine.c); that found a kernel bug, tgkill's
   si_code, which hung glibc's setuid in any threaded process. Its
   interface is eth0 (eth%d) in Rainyday, renamed from virtif's tun0: Rainyday
   renames interfaces now (`ip link set X name Y`, SIOCSIFNAME; only
   while down, as Linux; tuntest checks it). In the live image: cards
   no kernel driver took are gated after boot (sysfs `driver_override`
   and `drivers_probe`, new in the kernel), init runs rumpnic for them,
   and DHCP follows. Also `re` (QEMU's rtl8139 is an 8139C+; on real
   boards the 8168/8111), and `rge` and `igc`, linked in but untested
   (QEMU has neither): rump components of ours, as NetBSD has none
   (drivers/rumpnic/components). The rump
   kernel built by pxx: done (ticket 0050, tools/rump-pxx-build.sh; wm,
   pcn, re pass, in regress); rumpnic.c's glue and librumpuser still gcc.
   Open: vioif (three local changes to NetBSD's rump tree, for a
   card Rainyday drives itself: docs/rump-nic.md; re took its place in the
   check).
4. **USB network** for real-hardware test boxes (any box with USB gets a
   network): rump components for `cdce` (CDC-ECM) and `ure`
   (RTL8152/8153). QEMU's `usb-net` checks CDC.
   *Done for CDC-ECM, differently:* usbhid already holds every USB
   controller with its own stack (not rump), so ECM went there, written
   from the CDC 1.2 and ECM 1.2 specifications: drivers/usbhid/ether.c,
   an interface per adapter (a TAP nbdkeeper makes, with the adapter's
   MAC: `ip link set X address` and SIOCSIFHWADDR are new in the kernel,
   as is TUNSETCARRIER for its link). Receiving needs a bulk-IN endpoint
   always read, which xHCI has now (usbdev_bulk_in_stream); EHCI, OHCI
   and UHCI not yet. A device's configuration is now its first one that
   is neither vendor-specific nor RNDIS (QEMU's usb-net lists RNDIS
   first; RTL8153 adapters their vendor one, then ECM). tools/usbnettest.sh:
   DHCP, ping, fetch and unplug, as uid 150 under seccomp, gcc and pxx;
   in regress. In the live image rc.netlate now keeps watching, so an
   adapter plugged in later gets DHCP too. Open: `ure` in its vendor
   mode, NCM and RNDIS adapters, the other three controllers. EHCI's
   stream is written (four chained 2 KiB qTDs, a short packet going on
   to the next) but cannot be checked in QEMU: its usb-net is full speed
   only, and its hub too, so nothing high-speed and CDC sits on an EHCI
   port. It waits, untested and uncommitted, as
   ~/rainyday-payload/patches/ehci-bulk-in-stream-untested.patch, for the
   test box and a real USB 2.0 adapter.
5. **The test box's own NIC**, from its `rainyday-hwreport`: most likely
   `re` (Realtek) or `igc` (I225/I226), both in NetBSD.

## What NetBSD has (overview, 2026-11-15)

Ready-made rump components (checked in NetBSD-current's
`sys/rump/dev/lib`): `wm`, `pcn`, `vioif`, `iwn` with `net80211`,
`usbhc` (xHCI/EHCI/OHCI/UHCI), `umass`, `ucom`, `ulpt`, `ubt`, `hdaudio`,
`auich`, `eap`, `scsipi`, virtio `ld`/`vioscsi`. In NetBSD's kernel but
with no rump component yet (each needs a small one, as the HID one in
0011's spike: about 60 lines): `re`, `rge`, `igc`, `bge`, `alc`, `msk`,
`nfe`, `vr`, `vmx`, `fxp`, `tlp`; USB `cdce`, `ure`, `axe`/`axen`,
`urndis`; Wi-Fi `iwm`, `athn`, `run`, `urtwn`, `bwfm`; `ahcisata`,
`nvme`. Not checked in the source yet: `igc`, `rge` (believed in NetBSD
10). Not in NetBSD: Intel AX200/AX210/BE200 Wi-Fi, Realtek PCIe Wi-Fi,
Qualcomm ath10k/11k, MediaTek mt76.

## Log

- 2026-11-18: moved into the ticket folders (status was the State line above).
- 2026-11-20: step 3: the rump kernel built by pxx (0050 done).
- 2026-11-21: rumpnic all by pxx (the pxx session, 2026-11-21, scratch): the 471 rump objects, librumpuser's 12 files and rumpnic.c/vfiodev.c/confine.c all compile with pxx; pxx --link's link_set sections and -fcommon symbols fixed in 87caca74ef (not yet pushed). Left: ELF TLS (lwproc.o's __thread curlwp, GOTTPOFF): pxx --link has no PT_TLS and its threads set up no fs TLS, a pxx runtime decision (their backlog-decide/feature-a-pxx-link-has-no-elf-tls). Until then rumpnic is linked by gcc, its rump kernel compiled by pxx (tools/rump-pxx-build.sh).
- 2026-11-21: First real card, 2026-11-21: fordprefect's RTL8168 (10ec:8168 rev 0c) by NetBSD's re in rumpnic (gcc kernel, no IOMMU): link, DHCP, the job fetched and its report posted. Its MAC is the TAP's random one, so the box gets another lease each boot: rumpnic should give the TAP the card's MAC.
- 2026-11-26: open -> done. done-when met: wm (e1000, igb; IOMMU), pcn (pcnet; IOMMU, gated after boot), re (rtl8139) and now vioif (virtio-net 1.0) each drive QEMU's card as a process, as uid 150 under seccomp, through Rainyday's stack (DHCP, ping, a 300 KB fetch); rumpnic by gcc and all by pxx; in regress. The TAP takes the card's MAC (one DHCP lease on a real box; rumpnictest checks it). rumpnic -v shows the rump kernel's autoconf messages.
