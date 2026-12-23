# Network cards through NetBSD's drivers: drivers/rumpnic

Ticket 0013, step 3. `rumpnic` is a process that drives one PCI network
card with NetBSD's own driver for it, in a rump kernel, over the device
gate. Checked: `wm` (Intel 8254x/8257x/82580/I21x: QEMU's e1000, e1000e and
igb), `pcn` (AMD PCnet), `re` (QEMU's RealTek 8139C+; the same driver takes
the 8168/8111 of most boards) and `vioif` (virtio-net 1.0); `rge` and `igc`
are linked in, untested.

## How it fits together

    Rainyday stack ── eth0 (a TAP) ── /dev/net/tun ── rumpnic ─────────────────┐
                                                   │ rump kernel:            │
                                                   │ virt0 ─ bridge0 ─ wm0   │
                                                   └── PCI hypercalls ── vfiodev ── the card

- **The card's driver** is NetBSD's, unchanged. rump's PCI layer finds the
  card through `rumpcomp_pci_confread` (the gated card is bus 0, device
  0, function 0; everything else reads as absent).
- **Its frames** leave the rump kernel through rump's `virtif`, an
  interface whose host side is a TAP that virtif makes with Linux's
  `TUNSETIFF` on `/dev/net/tun`. virtif always asks for `tun0`; rumpnic
  then renames it `eth0` (`eth%d`, the lowest number free, as Rainyday's own
  drivers name theirs; `-n NAME` for another), with Linux's
  `SIOCSIFNAME`. In the
  rump kernel, `virt0` and the card's interface are members of one
  `bridge0`. That is NetBSD's own bridge, which puts the card in
  promiscuous mode. The TAP takes the card's own MAC (read with
  SIOCGLIFADDR on an AF_LINK socket, set with SIOCSIFHWADDR), so a box is
  the one it always was to the network: one DHCP lease. The card's
  interface in the rump kernel gets a random local address in its place
  (SIOCALIFADDR, active): the bridge keeps for the rump kernel's own
  stack a frame to a member's active address. Rainyday then uses `eth0` like any card: DHCP, addresses,
  routes. Nothing in the rump kernel is ours. The interfaces are set up
  with NetBSD's ioctls (SIOCIFCREATE, BRDGADD through SIOCSDRVSPEC,
  SIOCSIFFLAGS) on an AF_LOCAL socket in the rump kernel. Their structs
  and numbers are NetBSD's ABI, written out in rumpnic.c, because NetBSD's
  headers cannot be included on a Linux-ABI host.
- **The host side** that the card needs is ours, in
  `drivers/lib/rumphost.c` since rumpusb (`docs/rump-usb.md`, ticket 0080)
  shares it. The PCI
  hypercalls (`rumpcomp_pci_*`: configuration space, BARs by their
  address, the interrupt, DMA memory) go over vfiodev. So do **the rump
  kernel's memory hypercalls** (`rumpuser_malloc`, `rumpuser_free`, and
  `rumpuser_anonmmap`/`rumpuser_unmap`). rump's bus_dma gives the card the
  bus address of any kernel memory (an mbuf's, page by page:
  `rumpcomp_pci_virt_to_mach`), so all of the rump kernel's memory is the
  gate's DMA memory. Without an IOMMU that is huge pages with known
  physical addresses; with one, pieces mapped for the card. Linked before
  librumpuser, these replace its `rumpuser_mem.o`; the rest of rumpuser
  (threads, locks, clocks) is NetBSD's librumpuser.
- **The interrupt.** rump's PCI knows only one interrupt per card, set up
  as for its pin, so the gate is asked for one vector the card raises by
  itself: MSI, else the INTx pin, never MSI-X, whose table the driver
  would have to set up (`vfiodev_irq_single`). A thread waits on its
  eventfd and runs the driver's handler in the rump kernel
  (`rumpuser_component_schedule`).
- **Alignment.** rump's pool allocator checks that its pages are aligned
  in virtual memory, and the card that DMA addresses are aligned on the
  bus. vfiodev maps each 2 MiB piece at a 2 MiB-aligned address (a huge
  page without an IOMMU; with one, an aligned mapping at an aligned
  IOVA), so one alignment holds for both.
- **BAR sizing.** NetBSD sizes a BAR the usual way, by writing all ones
  and reading back. Rainyday's gate therefore gives its owner virtual BAR
  registers, as Linux's vfio-pci does. A write is kept and read back
  masked to the BAR's size, and the device stays where the kernel put it.
  Before, the gate dropped BAR writes, so the read-back was the address,
  and wm took 0xfeb80000's lowest bit for a 512 KiB BAR.
- **Memory limits.** vfiodev's DMA memory is up to 64 MiB in 2 MiB
  pieces, and rumpnic sets `RUMP_MEMLIMIT=40m` so that rump's page daemon
  keeps within it.
- **Giving up root** (`-u USER`, as usbhid has it, through the shared
  `drivers/lib/confine.c`). Once the card is bridged, rumpnic takes 56 MiB
  of DMA memory up front (finding its physical addresses without an IOMMU
  takes privilege), becomes USER and installs a seccomp filter: the calls
  a rump kernel makes (threads, futexes, clocks, poll, read and write,
  mmap). The filter is put on every thread (`SECCOMP_FILTER_FLAG_TSYNC`),
  since rump's threads are running by then. glibc changes ids in a
  threaded process by signalling each thread to change its own. That
  interrupts virtif's poll once per call (`virt0: poll error: 4`, EINTR),
  and virtif waits a second and goes on. It also found a Rainyday bug:
  tgkill's signal said `SI_USER`, glibc's handler ignores all but
  `SI_TKILL`, so setuid with threads hung. Fixed, with a check in
  user/threads.c.

## Building it

The rump components come from NetBSD-current, built by buildrump.sh with
gcc, and that build is then compiled again by pxx (below, "Built by
pxx"). In the
0011 spike: NetBSD 6e3f6e42f352 (a sparse clone: the rump tree, `sys/`,
the build tools), buildrump.sh 6cccd46. The libraries rumpnic needs, from
the obj directory:

    librump librumpdev librumpnet librumpvfs librumpuser
    sys/rump/dev/lib: libpci libpci_if_wm libpci_if_pcn libmiiphy
                      libpci_if_re libpci_if_rge libpci_if_igc (ours, below)
                      libpci_virtio libvirtio_if_vioif
    sys/rump/net/lib: libnet libnetinet libbridge libvirtif liblocal
    sys/rump/fs/lib:  libnofifovfs

Then `make -C drivers RUMP=OBJDIR rumpnic` (OBJDIR: buildrump.sh's `-o`).

`tools/rump-build.sh OUT` does all of this from the NetBSD tree and
buildrump.sh in `$RAINYDAY_PAYLOAD/netbsd-rump` (or SRC=, copied, not
written to; `tools/rump-fetch.sh DIR` fetches both) into OUT, with every compile in `OUT/cc-commands.log`; then
`RUMP=OUT/obj`. Besides what is below, it widens the copy's sparse
checkout by `docs/rump-pxx/harness/sparse.txt` (what build.sh's tools
need; the blobs come from GitHub), supplies `sys/evcnt.h` and
`rumpcomp_userfeatures_pci.h` (DMA free, no I/O space) in the tools'
`compat/include`, and gives `-fcommon` to `net_stub.c` only (librump's
`emul.c` does not assemble with it).

NetBSD has no rump component for `re`, `rge` or `igc`; ours are in
drivers/rumpnic/components (a Makefile and an ioconf each, as NetBSD's
own `libpci_if_wm`): copy them into the tree's `sys/rump/dev/lib` and
build them as the others (`brrumpmake obj dependall` with a SUBDIR of
the three). `rge` and `igc` are NetBSD modules that include their ioconf
themselves and register when rump starts its built-in modules, so their
components have no `RUMP_COMPONENT=ioconf` (with it, the ioconf's tables
are defined twice and a static link fails; upstream's `vioif` has both,
which only shared libraries allow).

Found while building:

- **`-fcommon`** (for `net_stub.c`: `COPTS.net_stub.c` in the tools' mk.conf):
  librumpnet's `net_stub.c` has tentative definitions (`ifnet_list`,
  `ifnet_pslist`, `ifnet_mtx`) that rumpnet_net's `if.c` defines again.
  NetBSD links the components as shared libraries, where the second one
  simply interposes; a static link needs them merged as commons, which gcc
  10 and later no longer do by default.
- **netinet is needed**, though the rump kernel holds no addresses. rump's
  `ether_input` is compiled with INET, so every IPv4 frame the bridge
  hands to its own interface goes to the IPv4 fast-forward path, whose
  lock only netinet's `ip_init` sets up. Without netinet the first DHCP
  broadcast from Rainyday dies on a NULL mutex
  (`ipflow_fastforward` → `mutex_enter`).
- **One second's pause after `-u`:** glibc's setuid signals every
  thread (SIGSETXID), and virtif's poll returns EINTR, which it reports
  (`virt0: poll error: 4`) and answers by sleeping a second. Once, and
  harmless; poll is never restarted after a signal, on Linux either.
- **virtio (vioif) does not build as it is** in this NetBSD-current tree:
  `dev/pci/virtio.c` and `if_vioif.c` use `PRIuBUSSIZE`, which rump's
  machine headers do not define; virtio.c calls `paravirt_membar_sync`,
  which only x86's own kernel has; and the components define their
  ioconf twice (module and component, as `rge` and `igc` would). It now
  builds with three small edits of the copy (see Status).

## Credit and licences

The drivers, the network stack around them and the rump kernel itself
are NetBSD's, unmodified: the rump ("anykernel") architecture is Antti
Kantee's work in the NetBSD Project, and it is what makes running them in
a Rainyday process possible at all. Rainyday wrote the host side (the PCI
and memory hypercalls over the device gate in drivers/lib/rumphost.c,
rumpnic.c's bridge to a TAP) and
the small component Makefiles for re, rge and igc.

The NetBSD code is BSD-licensed: mostly two-clause, some files four-clause
with an advertising clause. A rumpnic binary carries 464 NetBSD source
files; their notices, each distinct one once with its files, and the
acknowledgements the advertising clauses ask for are in
drivers/rumpnic/NOTICE.netbsd. The top-level NOTICE repeats the
acknowledgements, and the live image installs both in /usr/share/rainyday
whenever it carries rumpnic. When the set of libraries changes, remake
the file from the build's compile log:

    tools/rump-notices.py cc-commands.log OLDTREE NEWTREE LIBDIR... > drivers/rumpnic/NOTICE.netbsd

(LIBDIR: the obj-relative directories of the libraries above.)

## Built by pxx

`tools/rump-pxx-build.sh TREE OUT` (ticket 0050) takes a gcc tree from
`tools/rump-build.sh` and makes a rumpnic whose rump kernel pxx compiled:

1. every compile in TREE's `cc-commands.log` (471) is replayed through
   pxx (`tools/rump-pxx/pxxcc.py`), with the shims of
   `docs/rump-pxx/harness` (`gcc-predef.h`: gcc's predefined macros
   NetBSD's headers test; `layer-none.h`), kernel objects freestanding,
   the host-side `rumpcomp_user` objects against the C library's
   headers (`--system-libs`);
2. each archive rumpnic links is rebuilt from those objects in gcc's
   member order, renamed as NetBSD's build renames (every global of a
   kernel object to `rumpns_*`; a host-side object keeps its libc names)
   (`tools/rump-pxx/mkarch.py`);
3. `make -C drivers RUMP=OUT/obj RUMPNIC=OUT/rumpnic rumpnic` links it.

By default still gcc's: rumpnic.c with its vfiodev and confine glue, and
librumpuser (rump's threads, locks and clocks over the C library);
`ALLPXX=1` builds those with pxx too (Status). The method and the two
scripts came from a harness written on the pxx side (2026-11-18); getting
there took pxx ELF TLS in
objects, `-fcommon`, block-scope extern lists and initialised flexible
array members, among others (ticket 0050), and since latest-6cdc4bea7e
C initialisers in .data, so NetBSD's link sets are filled at load. With
latest-b2f076bcb7 all 471 compiled in about 26 minutes (three at a time,
on a busy host); latest-fdd0f61bb4 takes about 5 (front-end lookups
made cheap; the whole script 6 minutes) and the result passes tools/rumpnictest.sh with wm
(e1000, igb), pcn and re, also under the IOMMU as uid 150, on the gcc
and the pxx kernel. regress builds it (when the gcc tree is there) and
runs it with e1000, and with rtl8139 under the IOMMU as uid 150.

## Status

Works, built with gcc (18 MB, static), on the gcc and the pxx kernel.
tools/rumpnictest.sh gates QEMU's card with `vfio-pci.ids=`, gives eth0 its
address by DHCP, pings the gateway and fetches 300 KB from the host
through it. It passes with wm on e1000, e1000e and igb, with pcn on
pcnet, with re on QEMU's rtl8139 (an 8139C+, which NetBSD's re drives,
as it does the 8168/8111 on most boards), with vioif on virtio-net
1.0 (`NIC=virtio`: `disable-legacy=on`; legacy virtio's BAR0 is I/O
space, which rump's PCI layer does not map), and with wm under the IOMMU (the driver confined to its own
memory), as root or as a plain user under seccomp (`-u 150`). It is in
regress when drivers/build/rumpnic was built.

In the live image (docs/live.md) every network card no kernel driver
took goes to the gate at boot (rainyday-gate-nics, through sysfs:
`driver_override` and `drivers_probe`, as Linux binds vfio-pci) and init
runs rumpnic for it. rumpnictest's `BIND=1` checks that route.

`rge` (RealTek 8125/8126 2.5 GbE) and `igc` (Intel I225/I226) are
linked in but untested: QEMU emulates neither. They are for real boxes.

On real machines rumpnic has run on an Intel NUC (wm) and on an AMD
desktop test machine.

Also built by pxx (above), rumpnic.c and librumpuser too (`ALLPXX=1`).
Not yet: MSI-X and several queues (rump's PCI has one interrupt).

vioif needed three edits of the NetBSD copy (tools/rump-build.sh does
them): libpci_virtio's Makefile predates `virtio_pci.c`'s split from
`virtio.c` (the attachment lives there now); virtio.c, virtio_pci.c and
if_vioif.c each include their ioconf under `_MODULE`, which a rump
component already has (the module glue is off); and they print bus sizes
with `PRIuBUSSIZE`, which rump's `sys/bus.h` does not define (given on
the command line). `paravirt_membar_sync`, NetBSD's per-arch barrier for
virtio's rings, is a full barrier in rumpnic.c.
