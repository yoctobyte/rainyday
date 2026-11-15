# 0013 Network drivers: several interfaces, TUN/TAP, NetBSD's drivers through rump

State: open (2026-11-15). Step 1 in progress.

Real machines mostly have NICs the kernel does not drive (Realtek
8111/8168 on most consumer boards, Intel I225/I226 on newer ones), and
QEMU and VirtualBox cannot emulate those. NetBSD has drivers for nearly
all of them. Through rump they can run as ordinary processes over the
device gate, as usbhid does, instead of each being written here.

Done when: in QEMU, rump's `wm`, `pcn` and `vioif` each drive a card as
a process, and the card's traffic goes through Gibux's own TCP/IP stack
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
2. **TUN/TAP** (Linux's `/dev/net/tun`, `TUNSETIFF`): a process makes
   an interface; frames the stack sends to it are read from the fd, and
   frames written to the fd are received. This is to network drivers
   what uinput is to usbhid and NBD to USB disks.
3. **The rump PCI glue over vfiodev** (about 400–600 lines, estimated in
   0011's spike), and a frame bridge from rump's ifnet to a TAP fd.
   First with `wm` (QEMU's e1000/e1000e/igb), `pcn` and `vioif`; built
   by gcc, then pxx (the toolchain is the main risk: docs/rump-usb.md).
4. **USB network** for real-hardware test boxes (any box with USB gets a
   network): rump components for `cdce` (CDC-ECM) and `ure`
   (RTL8152/8153). QEMU's `usb-net` checks CDC.
5. **The test box's own NIC**, from its `gibux-hwreport`: most likely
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
