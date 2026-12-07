# USB as a process: NetBSD rump kernels and the alternatives

Research report for ticket 0009 (`docs/tickets/done/`) (recommendation for `0011`).
Written 2026-11-14 (what came of it: the outcomes at the end of section 7).
No code was changed. Sources are linked inline. Every
fact is marked **verified** (checked in source or a primary record on
2026-11-14), **reported** (from a secondary source, not checked), or
**unverified** (my inference, or something I could not confirm).

Checked locally (downloads in `/tmp/claude-1000/rumpres/`, treated as data,
nothing built): a sparse clone of NetBSD `src` (GitHub mirror, HEAD
2026-11-14 02:43 UTC), `rumpkernel/pci-userspace`, Debian's
`hurd-team/rumpkernel` packaging (patches, rules, changelog), coreboot's
`payloads/libpayload/drivers/usb`, and FreeBSD's `stand/usb` and
`stand/kshim`.

---

## Short answer

- **Rump is alive, rumprun is not.** `src/sys/rump` is maintained in
  NetBSD-current (commits through 2026-11-06) and shipped in NetBSD 11.0
  (2026-07-30). buildrump.sh (last commit 2017) and rumprun (2020) are
  dormant. The active user outside NetBSD is **GNU Hurd/Debian**, whose
  rump package was last patched on 2026-10-27.
- **Rump's xHCI has run as a userspace process against real PCI.** GNU
  Hurd's `rumpusbdisk` (July 2023) runs NetBSD's `usb` + `xhci` + `umass`
  in rump in an ordinary process, tested on QEMU `qemu-xhci`. It is the
  closest prior art to ticket 0011. There is no rump component for HID
  (`uhidev`/`ukbd`/`ums`) in the current tree, so that part has to be
  written (small: a Makefile and an ioconf).
- **What Rainyday has to provide:** pthreads, mutexes and condvars, clocks,
  anonymous memory, and random bytes, all of which musl already provides
  over syscalls Rainyday has. On top of that it needs nine small PCI
  hypercalls that map one-to-one onto a VFIO-style gate. The only gate
  features rump needs are config-space read/write, BAR mmap, contiguous
  DMA memory with its bus address, and one interrupt delivered as an fd.
- **Licences are fine for MIT Rainyday (Apache-2.0 when this was written).** Most of the code is BSD-2.
  About ten files carry old 4-clause advertising clauses (Hannum,
  Demetriou, Wasabi, TNF), which oblige an acknowledgement but do not
  block use. No GPL code is compiled.
- **Size:** about 130–150k lines of NetBSD C for a USB-HID server, or about
  175–195k if the HID events are read through rump's VFS. Rainyday would
  write about 1–1.5k lines itself.
- **The biggest risk is the toolchain, not the code.** Rump expects
  NetBSD's build machinery: bmake, `config(1)`-generated ioconf, generated
  headers, `nm`+`objcopy --redefine-syms` to give every kernel symbol the
  `rumpns_` prefix, GNU-ld link sets (`__start_`/`__stop_`), `.S` files
  for atomics and string functions on x86-64, and `__thread`. All of that
  has to work with pxx.
- **Recommendation for 0011:** use rump. First run a short spike that
  gets the rump USB-HID server working on **Linux** over **VFIO** in QEMU,
  which is the ABI the Rainyday gate copies, then move it to Rainyday. If the
  spike fails on toolchain grounds, fall back to a small own driver,
  either written from the spec or derived from coreboot's BSD-3
  libpayload xHCI (about 4–6k lines). Details are in section 7.

---

## 1. Is rump / the anykernel alive in 2026?

| Piece | State | Last meaningful activity | Source |
|---|---|---|---|
| `src/sys/rump` (NetBSD-current) | Maintained, mostly by riastradh and christos. Changes track the real kernel (uvm_wait, atomics, `-ftrivial-auto-var-init`). | 2026-11-06 "rump: Copy struct proc::p_pgrp explicitly"; 2026-10-02; 2026-09-18 (verified) | [GitHub mirror, sys/rump history](https://github.com/NetBSD/src/commits/trunk/sys/rump) |
| `src/lib/librumpuser` (host layer) | Maintained, low churn | 2025-10-27; 2025-04-02 (`RUMPUSER_DEBUG`); 2024-10-16 (`preadv`) (verified) | [history](https://github.com/NetBSD/src/commits/trunk/lib/librumpuser) |
| `sys/rump/dev/lib/libpci` | Stable, rarely touched | 2022-03-31 (verified) | same mirror |
| `sys/rump/dev/lib/libpci_usbhc` (o/u/e/**x**hci) | xHCI added 2020-11-06 (PR 55789, Ruslan Nikolaev, for rumprun-smp) | 2020-11-06 (verified) | [PR 55789](https://gnats.netbsd.org/55789) |
| `sys/dev/usb/xhci.c` (real driver, shared with rump) | Actively fixed | 2026-06-17 (port power), 2025-10, 2025-08 (verified) | mirror |
| NetBSD release | 11.0 released 2026-07-30 with `src/sys/rump` | (reported) | [NetBSD 11.0 announcement](https://www.netbsd.org/releases/formal-11/NetBSD-11.0.html) |
| buildrump.sh | Dormant. Last commit 2017-09-10, last push 2018-05. BSD-2. | 2017 (verified via GitHub API) | [rumpkernel/buildrump.sh](https://github.com/rumpkernel/buildrump.sh) |
| rumprun (unikernel) | Dormant | 2020-05-11 (verified) | [rumpkernel/rumprun](https://github.com/rumpkernel/rumprun) |
| pci-userspace (Linux UIO / Hurd PCI hypercalls) | Dormant upstream, carried and patched by Debian/Hurd | 2019-11-26 upstream (verified) | [rumpkernel/pci-userspace](https://github.com/rumpkernel/pci-userspace) |
| rumprun-smp (Virginia Tech, LibrettOS) | Dormant | 2021-01-04 (verified) | [ssrg-vt/rumprun-smp](https://github.com/ssrg-vt/rumprun-smp) |
| **Debian/Hurd `rumpkernel` package** | **Active.** NetBSD snapshot `0~20250111`, about 34 patches: shared-IRQ fixes for `[eoux]hci`, DMA bounce buffers (2026-09), NVMe (2026-10), PAE, contiguous-alloc alignment. Built with NetBSD's own `build.sh -V TOOLS_BUILDRUMP=yes`, gcc, `-DNO_PCI_MSI_MSIX=yes -DNUSB_DMA=1`. | 2026-10-27 (verified) | [salsa hurd-team/rumpkernel](https://salsa.debian.org/hurd-team/rumpkernel) |
| GNU Hurd use | `rumpdisk` (AHCI/IDE as a process, since about 2020) and `rumpusbdisk` (xHCI/EHCI + umass as a process, 2023-07-03) | 2023–2026 | [rumpusbdisk patch v3](https://lists.gnu.org/archive/html/bug-hurd/2023-07/msg00025.html); [bug-hurd 2025-01 rump upgrade to 10.99.12](https://lists.libreplanet.org/archive/html/bug-hurd/2025-01/msg00054.html) |
| Genode | `repos/dde_rump` still exists but is file systems only (`vfs_rump`), pinned to an old fork (`ssumpf/rump`). Genode's USB comes from `dde_linux` (GPL). | Recipe-hash bumps to 2026-05; "convert to HID" 2026-02-25 (verified) | [genode repos/dde_rump](https://github.com/genodelabs/genode/tree/master/repos/dde_rump) |
| seL4 / Data61 | Rumprun on seL4 (Kent McLeod thesis, about 2016–17). e1000 tested; "USB comparatively easy" (reported). Not maintained (unverified). | about 2017 | [seL4 devel thread](https://lists.sel4.systems/hyperkitty/list/devel@sel4.systems/thread/ADTORDWZUVEAWJIOT5VMKK72YJDZ7ZDU/) |
| Unikraft | No maintained rump integration found (unverified; not searched exhaustively). | n/a | n/a |

**Conclusion:** the anykernel itself (sources plus librumpuser) is healthy,
because NetBSD keeps it compiling and passing ATF tests and ships it in
11.0. The *external* tooling (buildrump.sh, rumprun) is dead. The one
living downstream that runs rump against real PCI hardware is Hurd/Debian,
which builds with NetBSD's own `build.sh` (verified in `debian/rules`), not
with buildrump.sh's driver script. Expect the same for Rainyday: use the
NetBSD tree directly and either drive its build or replace it (section 5).

## 2. Can rump's USB stack drive real PCI hardware from a userspace process?

**Yes, and it has been done.**

What the tree has (verified, `sys/rump/dev/lib`):

- `libpci`: the PCI bus in rump (`pci.c`, `pci_map.c`, `pci_subr.c`, …)
  plus `rumpdev_pci.c`, `rumpdev_bus_space.c` and `rumpdev_bus_dma.c`.
  These turn `pci(9)`, `bus_space(9)` and `bus_dma(9)` into the
  `rumpcomp_pci_*` hypercalls in `pci_user.h` (listed in section 3). The
  host side is not in NetBSD; it comes from `pci-userspace` or your own
  code.
- `libpci_usbhc`: `ohci`, `uhci`, `ehci` and **`xhci`** at `pci?`, plus
  `usb_pci.c`.
- `libusb`: `usb.c usbdi.c usbdi_util.c usb_mem.c usb_subr.c usb_quirks.c
  uhub.c usbroothub.c usb_verbose.c`, with `usb* at xhci?` and `uhub* at
  usb?`. It builds only for i386/amd64 (`MACHINE` check in its Makefile).
- `libumass` + `libscsipi` (+ `libdisk`): mass storage.
- `libwscons`: `wsevent wskbd wskbdutil wsmouse`. Its ioconf declares
  `ukbd*`/`ums*` as pseudo-roots but does **not** compile them.
- **Missing: HID.** No component builds `uhidev.c`, `ukbd.c`, `ums.c` or
  `sys/dev/hid/{hid,hidms,hidkbdmap}.c`. The 2010 example
  `share/examples/rump/ukbd_read` links `-lrumpdev_ukbd`, which no longer
  exists. When it was removed is unverified (cvsweb was down, and the
  GitHub mirror shows no history for that path). A new component is about
  50 lines of Makefile and ioconf: `uhidev* at uhub?`, `ukbd* at uhidev?`,
  `ums* at uhidev?`, `wskbd* at ukbd?`, `wsmouse* at ums?`, plus
  `tpcalib.c`. NetBSD's `hidms.c` supports absolute pointers
  (`HIDMS_ABS`, verified), which QEMU's `usb-tablet` needs.

Interrupts: rump's `pci_intr_map` (`rumpdev_pci.c`) plus the generic
`pci_stub.c` give **INTx only**. `xhci_pci.c` calls `pci_intr_alloc(...,
PCI_INTR_TYPE_MSIX)`, and the stub falls back to `pci_intx_alloc`
(verified). Debian also builds with `-DNO_PCI_MSI_MSIX`. For Rainyday this
does not matter: the hypercall only has to call a handler when the device
interrupts, so the gate can use MSI/MSI-X behind the eventfd while rump
believes it has a line interrupt (VFIO does the same). If the gate offers
real INTx instead, it has to mask and unmask the line the way VFIO does.
The UIO backend re-enables the line by clearing `PCI_COMMAND_INT_DISABLE`
on each loop (verified).

Prior art:

| Work | What ran | Host mechanism | Status |
|---|---|---|---|
| ugenhc (Kantee, 2009–10) | umass, ucom, ukbd, ums **in a NetBSD process**, but the host controller stayed in the **host kernel**: rump spoke USB through the host's `/dev/ugen` | NetBSD-only | Kantee called it "not entirely successful" and later advised using it only for USB driver debugging ([blog 2013-09-18](https://blog.netbsd.org/tnf/entry/pci_driver_support_for_rump)). Irrelevant for Rainyday, which has no host USB stack. |
| rump PCI on Xen (Kantee, 2013-09) | 2 PCI NICs | Mini-OS hypercalls | Proved the `pci/bus_space/bus_dma/intr` hypercall split ([blog](https://blog.netbsd.org/tnf/entry/pci_driver_support_for_rump)) |
| `pci-userspace/src-linux-uio` (2014–15) | NetBSD PCI drivers (examples: `if_wm`, `if_iwn`) in a **Linux process** | `uio_pci_generic`; BARs through `/sys/class/uio/uioN/device/resourceN`; DMA from `MAP_HUGETLB` + `mlockall`; physical address from `/proc/self/pagemap`; `iopl(3)` for I/O ports | 370 lines (verified). No xHCI example. Bus 0 / function 0 only. Assumes no IOMMU. |
| rumprun-smp (2020) | Added xHCI glue to NetBSD (PR 55789) | rumprun hw/Xen | The PR records no testing (verified); the README demos hdaudio |
| **Hurd `rumpusbdisk` (Damien Zammit, applied by Samuel Thibault, 2023-07-03)** | `rumpdev_usb rumpdev_pci_usbhc rumpdev_umass` **in an ordinary Hurd process** | pci-arbiter + libpciaccess + Mach IRQ helper; `pci-userspace/src-gnu` | Tested with `-device qemu-xhci -device usb-storage`. Known issue: shared IRQ with the NIC. Later fix `hci_shared_intr` for `[eoux]hci` (2025, [netbsd-bugs](https://mail-index.netbsd.org/netbsd-bugs/2025/07/02/msg089425.html)). DMA bounce buffers added 2026-09. ([patch thread](https://lists.gnu.org/archive/html/bug-hurd/2023-07/msg00025.html)) |

So **xHCI under rump in a userspace process works**, at least on QEMU's
`qemu-xhci`, and Hurd ships it. Unverified: HID devices under rump+xHCI
(nobody has published that; the HID component is missing), xHCI on
VirtualBox or real chipsets under rump, and any Linux-hosted rump+xHCI
run (no record found).

What the Hurd experience teaches (from the patch list, verified):

1. Interrupt handlers can run before attach finishes on shared lines, so
   the `sc_intr_lock` initialisation has to move earlier. Rainyday avoids
   this by giving each gated device its own vector.
2. 32-bit DMA limits need bounce buffers or allocation below 4 GiB
   (`dma_bounce_buffers.diff`, `vm_allocate_contiguous_align`). xHCI with
   AC64 is unaffected; EHCI/OHCI are affected.
3. `rumpcomp_pci_dmalloc` has "XXX: needs work: support
   boundary-restricted allocations" (`pci_user.h`, verified). xHCI rings
   must not cross 64 KiB, so the gate's allocator should hand out
   naturally aligned power-of-two chunks.

## 3. What the host layer needs from Rainyday

Rump has two host-facing interfaces.

### 3a. `rumpuser(3)`: generic hypercalls, `RUMPUSER_VERSION 17` (verified, `sys/rump/include/rump/rumpuser.h`)

NetBSD's `lib/librumpuser` implements all of these over POSIX/pthreads.
For a Linux-ABI host with musl, use it unchanged.

| Group | Calls | What it uses on the host |
|---|---|---|
| init/params | `rumpuser_init`, `rumpuser_getparam` (`_RUMPUSER_NCPU`, `_RUMPUSER_HOSTNAME`, env vars) | `getenv`, `sysconf` |
| memory | `rumpuser_malloc`, `rumpuser_free`, `rumpuser_anonmmap`, `rumpuser_unmap`, `rumpuser_getpagesize` | `posix_memalign`, `mmap`, `munmap` |
| files and block I/O | `rumpuser_open/close/getfileinfo/bio/iovread/iovwrite/syncfd` | `open`, `preadv`, `pwritev`, `fsync`. **Not needed for USB-HID**, needed for umass→NBD only if rump does the I/O |
| clocks | `rumpuser_clock_gettime`, `rumpuser_clock_sleep` | `clock_gettime`, `clock_nanosleep` (both in Rainyday, verified in `kernel/syscall.c`) |
| threads | `rumpuser_thread_create/exit/join`, `rumpuser_curlwpop`, `rumpuser_curlwp` | `pthread_create` and friends. curlwp is either `__thread` or, with `RUMP_CURLWP=hypercall`, `pthread_getspecific` |
| locks | `rumpuser_mutex_*` (8), `rumpuser_rw_*` (8), `rumpuser_cv_*` (8, incl. `timedwait`) | pthread mutex/rwlock/cond → futex |
| misc | `rumpuser_getrandom`, `rumpuser_putchar`, `rumpuser_dprintf`, `rumpuser_seterrno`, `rumpuser_kill`, `rumpuser_exit` | `getrandom` (Rainyday has it), `write`, `raise`/`exit` |
| optional | `rumpuser_dl_bootstrap` (`dl_iterate_phdr`), `rumpuser_daemonize_*`, `rumpuser_sp_*` (remote syscalls, sockets) | Not needed; a static build gets components from link sets |

Plus `rumpuser_component.h` for host-side component code:
`rumpuser_component_schedule/unschedule/kthread/curlwp/switchlwp/errtrans`.
The interrupt thread uses these to enter the rump kernel.

**On Rainyday:** musl's pthreads (clone with `CLONE_THREAD|CLONE_SETTLS`,
futex, `set_tid_address`), `clock_gettime`, `clock_nanosleep`, `mmap`,
`mlock` and `getrandom` already exist (verified: `kernel/futex.c`,
`kernel/proc.c`, `kernel/syscall.c`, test programs `user/threads.c` and
`user/futextest.c`). **Nothing more is needed for rumpuser.** Unverified:
librumpuser's `configure` on musl/Alpine today (buildrump.sh supported
musl around 2015 from memory). The `configure` step can be skipped by
hand-writing `rumpuser_config.h`.

### 3b. `rumpcomp_pci_*`: the PCI hypercalls (verified, `sys/rump/dev/lib/libpci/pci_user.h`)

| Hypercall | Meaning | Device-gate (VFIO-style) mapping |
|---|---|---|
| `rumpcomp_pci_confread(bus,dev,fun,reg,*v)` / `confwrite` | 32-bit config access; rump probes bus 0 dev 0..31 | Config region pread/pwrite (`VFIO_PCI_CONFIG_REGION_INDEX`). Present the one gated device as bus 0 dev 0 and answer `0xffffffff` elsewhere. The gate must filter writes to BARs, MSI, and command bits it owns, as VFIO does. |
| `rumpcomp_pci_map(paddr,len)` | Map a BAR by its *physical address* (the value rump read from the BAR) | Look up which BAR has that address and mmap its region. The UIO backend does exactly this. |
| `rumpcomp_pci_irq_map(bus,dev,fun,line,cookie)` / `rumpcomp_pci_irq_establish(cookie,handler,arg)` | Bind the interrupt and start delivery | `VFIO_DEVICE_SET_IRQS` with an eventfd (MSI-X, MSI or INTx). A host thread loops on `read(eventfd)`, then `rumpuser_component_schedule(); handler(arg); unschedule();` and unmasks if INTx. |
| `rumpcomp_pci_dmalloc(size,align,*pa,*va)` / `dmafree` | Physically contiguous DMA memory and its bus address | Gate allocation of pinned contiguous memory that returns (va, bus address). With an IOMMU the bus address is an IOVA (`VFIO_IOMMU_MAP_DMA`). Must honour `align` and ideally a 64 KiB boundary. |
| `rumpcomp_pci_dmamem_map(segs,n,len,*va)` | Map DMA segments into the VA space | Trivial if every allocation is a single segment, as in UIO |
| `rumpcomp_pci_virt_to_mach(va)` | VA → bus address | Gate lookup table. Do not copy UIO's `/proc/self/pagemap` trick. |
| `rumpcomp_pci_iospace_init()` (optional) | x86 port I/O (`iopl`) | Not needed for xHCI (MMIO only). Leave `RUMPCOMP_USERFEATURE_PCI_IOSPACE` off. |

**Rainyday needs beyond the 0008 gate as specified: nothing structural.**
0008 already lists BAR mmap, DMA memory with bus addresses, interrupts as
an eventfd, and reset on release. Two small additions are worth writing
into 0008:

1. A contiguous allocation with alignment and 64 KiB-boundary guarantees
   that returns the bus address (VFIO proper leaves this to user space
   plus the IOMMU; without an IOMMU, Rainyday must return physical
   addresses).
2. Config-space access through the gate fd.

For 0011's "restart works": the next instance's `xhci_init` resets the
controller (HCRST), but the gate should still disable bus mastering and
free or quarantine DMA pages on release, so a dying driver's in-flight
DMA cannot land in reused memory. This matters most without an IOMMU.

Feeding results back: rump's kernel-side events would go out through a
small host component calling `uinput` (ticket 0007, still open). There
are two ways to get events out of rump:

- **(a) Use the existing interfaces.** Add `rumpvfs` (about 40k lines)
  and `rump_sys_open("/dev/wskbd")`/`"/dev/wsmouse"`, read `struct
  wscons_event`, and translate it to `EV_KEY`/`EV_REL`/`EV_ABS`.
  `ukbd`'s wskbd values are HID usage codes, which map one-to-one to a
  Linux keycode table. `share/examples/rump/ukbd_read` does the reading
  part.
- **(b) Skip VFS.** A small in-rump component (a consumer attached where
  `wsdisplay` would be, or a hook in `wsevent`) calls a hypercall that
  writes to uinput. This is smaller but means writing rump-side kernel
  glue (about 200–400 lines, unverified estimate).

## 4. Licences

| Piece | Licence | Notes |
|---|---|---|
| NetBSD `sys/dev/usb/*` (usb, usbdi, uhub, xhci, uhidev, ukbd, ums, umass) | BSD-2 (TNF) mostly; none of the scanned USB files has an advertising clause (verified for the files listed in section 2) | |
| `sys/dev/hid/*` | BSD-2 (verified, no advertising clause found) | |
| `sys/dev/pci/{pci.c, pci_subr.c}` | **4-clause** ("developed by Charles M. Hannum") | Advertising clause plus no-endorsement |
| `sys/dev/pci/pci_quirks.c`, `sys/dev/wscons/{wskbd,wsmouse,wsevent}.c` | **4-clause** (Christopher G. Demetriou for the NetBSD Project; also UC/LBL) | |
| `sys/dev/pci/pci_usrreq.c` | **4-clause** (Wasabi Systems) | |
| `sys/kern/{kern_malloc,subr_autoconf,subr_copy,subr_evcnt}.c` (in librump) | 4-clause from UC (rescinded by UC in 1999), plus "for the NetBSD Project" clauses in autoconf/evcnt | Only a partial scan: I checked rumpkern's `sys/kern` list and the device files above, not all of uvm/libkern. A full scan is a follow-up. |
| `sys/rump/**`, `lib/librumpuser` | BSD-2 (Antti Kantee et al.) | `build-aux/` autoconf helpers are GPL-with-exception build scripts, not compiled in |
| `pci-userspace` | BSD-2 (Kantee). Hurd backend has a note that a Zheng Da piece is "under the same terms" | Rainyday writes its own backend anyway |
| buildrump.sh, rumprun | BSD-2 ([LICENSE](https://github.com/rumpkernel/buildrump.sh/blob/master/LICENSE)) | Probably not used |
| NetBSD `src/external/*` | Mixed (CDDL, GPL, …) | **Not needed** for USB/HID. Keep it out of the vendored set. |
| coreboot libpayload USB (alternative) | BSD-3 for `xhci*`, `usb*`, `usbhid`, `usbhub`, `generic_hub`, `usbmsc`, `ehci`, `ohci`, `uhci`; **GPL for `dwc2*`** (verified per file) | Leave out dwc2 |
| FreeBSD `sys/dev/usb`, `stand/kshim`, `stand/usb` (alternative) | BSD-2 (Hans Petter Selasky) | |
| TinyUSB (alternative) | MIT | No xHCI |
| Haiku USB (alternative) | MIT | C++ |

**Effect on Rainyday (MIT):** all of these are permissive and may be
combined into distributed Rainyday binaries. The 4-clause files require that
advertising which mentions the software's features carries the listed
acknowledgements. That is not a GPL-style restriction, but list the
acknowledgements in `PROVENANCE.md`/`NOTICE` for the vendored directory
(rule 3), together with all copyright notices. The UC clause-3 is void by
UC's 1999 rescission; individual holders' clauses are not.

## 5. Size of a rump USB-HID server

Line counts of the sources each component's Makefile lists, from
NetBSD-current on 2026-11-14 (`wc -l`, comments included). The rumpkern
count includes both branches of some conditionals, so it is slightly high.

| Part | Lines | Needed? |
|---|---|---|
| `librump` (rumpkern: rump glue + about 70 `sys/kern` files + uvm subset + secmodel + crypto RNG) | about 94k (120 files) | yes |
| libkern C sources (`Makefile.libkern`) | about 15k (81 files; on amd64 some become `.S`) | yes |
| `librumpdev` | 1.4k | yes |
| `libpci` (incl. 5.2k `pci_subr.c`; `pcidevs_data.h` is 25k lines of generated tables, needed only with PCIVERBOSE) | 9k | yes |
| xHCI only (`xhci.c` 5.0k, `xhci_pci.c`, `usb_pci.c`, headers) | 6.3k (the full `libpci_usbhc` with o/u/ehci is 19k) | yes |
| `libusb` (core, hub, roothub, quirks) + `usbdevs.h` 3.8k (+ `usbdevs_data.h` 8k if verbose) | 8.8k + 3.8k | yes |
| HID: `uhidev`, `ukbd`, `ums`, `hid`, `hidms`, `hidkbdmap`, `tpcalib` | about 5k | yes (new component) |
| `libwscons` (wskbd, wsmouse, wsevent, wskbdutil) | 4k | yes if `ukbd`/`ums` are used as they are |
| `librumpvfs` (for `/dev/wskbd` access, option 3a) | about 40–50k | optional |
| `librumpuser` (pth, mem, component, core; no sp/dl/fiber) | about 1.5–2.5k (all files: 6.8k) | yes |
| umass + scsipi + disk (for later mass storage) | 3.2k + 12.7k + 2.9k | later |
| **Rainyday-written:** PCI hypercalls over the gate (UIO's are 370 lines; VFIO about 400–600), uinput bridge (about 300), main/config (about 200), HID component Makefile/ioconf (about 50), generated-file manifest | **about 1–1.5k** | yes |

**Totals (estimates):** about 140k lines compiled without VFS, about 185k
with VFS. About 1–1.5k lines are Rainyday's own. Binary size is not measured
(unverified guess: 1.5–3 MB static, unstripped).

Build requirements beyond "a C compiler" (verified in
`sys/rump/Makefile.rump` and `Makefile.rumpkern`). Each one is a pxx/Rainyday
toolchain question to settle in the spike:

- Generated sources: `ioconf.c`/`locators.h` from each `.ioconf`
  (NetBSD `config -b` / `nbconfig`), `opt_*.h`, `usbdevs.h`/`pcidevs.h`
  (awk), and rump's `rumpkern_if_wrappers.c`/`rumpdefs.h` (`makerumpif.sh`,
  `makerumpdefs.sh`). Genode and Hurd show that these can be generated
  once and vendored, so the Rainyday build would need only C files.
- **Symbol renaming:** every kernel object is post-processed with `nm -go`
  + `objcopy --redefine-syms` to add `rumpns_` to all non-`rump*`/`__*`
  globals. This is needed because the kernel's `malloc`, `printf`,
  `memcpy` and so on would otherwise collide with musl's. pxx needs an
  equivalent: an objcopy, a small ELF renamer, or a compiler option for a
  symbol prefix.
- **Link sets:** `__attribute__((section("link_set_*")))` plus
  `__start_`/`__stop_` symbols (`ldscript.rump`).
- `-nostdinc -ffreestanding`, NetBSD's own headers, `__thread` (or
  `RUMP_CURLWP=hypercall`), x86 inline asm in `rump_x86_*.c`
  (rdtsc and friends), and **`.S` files** on amd64
  (`common/lib/libc/arch/x86_64/atomic/atomic.S`, the string `.S` files,
  `libkern/arch/x86_64/*.S`). These need either an assembler in the pxx
  path or C replacements; NetBSD has C fallbacks for the string functions
  but not for the x86-64 atomics. Building with `MACHINE_ARCH`-generic
  settings is unverified.
- pxx note (from `devdocs/dev/known-issues-beta-0.1-pascal-c.md`): an
  *initialised* `__thread` reads 0 in non-first threads. Rump's
  `curlwp_storage` is uninitialised, so it is probably unaffected
  (unverified).

## 6. Alternatives

| Option | Licence | Language | Size to build | xHCI | HID | Fit for a Rainyday process | Verdict |
|---|---|---|---|---|---|---|---|
| **NetBSD rump** (above) | BSD-2 (+4-clause files) | C | about 140k (+ about 1–1.5k own) | yes; Hurd-proven on qemu-xhci | yes (`ukbd`/`ums` incl. absolute pointers); component missing | Designed for it; threads, interrupts and DMA all hypercalls | **First choice**, if the toolchain spike passes |
| **coreboot libpayload USB** ([tree](https://review.coreboot.org/plugins/gitiles/coreboot/+/refs/heads/main/payloads/libpayload/drivers/usb)) | BSD-3 (except GPL dwc2) | C | xHCI 2.9k (`xhci*.c/h`), core 0.7k, hubs 0.6k, HID 0.5k, msc 0.7k ≈ **5.7k** + about 300-line libpayload shim (`dma_malloc`, `virt_to_phys`, `pci_read_config32`, `udelay`/`mdelay`) | yes; used by depthcharge on real Chromebooks (reported) | **keyboard only**: boot protocol, emits PC scancodes. `"USB mice are not supported"` (verified); no report parser, so no `usb-tablet` | Single-threaded, **polling**; weak hot-unplug ("TODO: handle disconnect", verified) | **Best fallback.** Small, plain C, BSD. Needs mouse/tablet and event-driven work (about 1k lines) |
| **Own xHCI + HID** from the xHCI 1.2 spec and HID 1.11 | Rainyday (MIT) | C | Estimate: xHCI (one interrupter; control + interrupt-in; address/configure; root ports; no streams/isoch) 1.5–2.5k; hubs 0.4–0.6k; HID boot keyboard 0.3k; **report-descriptor parser** for `usb-tablet` (QEMU's tablet has `bInterfaceProtocol 0`, no boot protocol, verified in QEMU `hw/usb/dev-hid.c`) 0.4–0.6k; uinput 0.3k ⇒ **3–4.5k** | yes | as written | Exactly as Rainyday wants | Viable. Fine for QEMU and VirtualBox. Real-chipset quirks (Intel port routing, Renesas firmware, link-state oddities) are where reuse pays. Mass storage would be another 1–2k + SCSI. |
| **FreeBSD `stand/usb` + `stand/kshim`** | BSD-2 | C | USB core + xhci ≈ 24k + kshim 2.2k (`bsd_kernel.c/h`); a userland test program exists (`stand/usb/test`) | yes (`HAVE_XHCI`) | HID **parser only**; no ukbd/ums (FreeBSD's need kbd/evdev) | Cooperative, single-threaded shim; PCI probe hard-wired (`USB_PCI_PROBE_LIST`) | Interesting, but lightly kept ("Quiet warnings so this builds again", 2025-01-11) and untested on real xHCI in this mode (unverified). Not better than rump. |
| FreeBSD USB in the kernel via a shim (as Haiku does for NICs) | BSD-2 | C | Large shim (busdma, newbus, taskqueues, callouts) | yes | ukbd/ums need kbd/evdev | Kernel-side, not a process | No. Haiku's FreeBSD compat layer covers network/Wi-Fi only (from memory; Haiku's USB stack is its own) |
| Haiku USB stack | MIT | **C++** | xHCI about 3.5k (from memory) + bus manager | yes | yes | C++ is not in pxx's "plain C" scope | No |
| OpenBSD USB | ISC/BSD | C | xhci about 3.4k + usb core (from memory) | yes | yes | Kernel-only; no rump-like harness, so you would write rump's job yourself | No |
| TinyUSB host | MIT | C | small | **no xHCI** (only EHCI/OHCI/vendor HCDs; [issue "xHCI controller support" open since 2023-07-21](https://github.com/hathach/tinyusb/issues?q=xhci), verified via the `src/portable` listing) | yes (host HID class) | Embedded-oriented | No (no xHCI) |
| libusb | LGPL | C | n/a | needs a kernel USB stack | n/a | n/a | Not applicable |
| SeaBIOS, U-Boot, iPXE, Linux | LGPL/GPL | C | n/a | yes | yes | GPL | Excluded |
| EDK2 `XhciDxe`/`UsbKbDxe` | BSD-2-Clause-Patent | C | about 5k (from memory) | yes | yes | UEFI driver model, heavy glue | Possible, but worse than libpayload (unverified) |

## 7. Recommendation for ticket 0011

**Use NetBSD rump for the USB stack, after a time-boxed spike on Linux.
If the spike fails, write a small driver of our own, based on libpayload.**

Steps:

1. **Spike (on Linux, before the Rainyday gate exists).** Vendor a pinned
   NetBSD-current snapshot of only the needed directories into
   `third_party/netbsd-rump/` with its licence and acknowledgement list.
   Generate the ioconf, opt, and devs headers once with NetBSD's tools and
   vendor them. Build `librump`, `rumpdev`, `pci`, `pci_usbhc` (xhci
   only), `usb`, a new `uhid` component (uhidev/ukbd/ums/hid), `wscons`
   and `librumpuser` with **gcc** on Alpine (musl), as a static program.
   Write the `rumpcomp_pci_*` hypercalls against **Linux VFIO** (no-IOMMU
   mode in a QEMU guest with `-device qemu-xhci -device usb-kbd -device
   usb-tablet`, xHCI bound to `vfio-pci`). Because Rainyday's gate copies the
   VFIO ABI (0008), this hypercall file and the uinput bridge carry over
   unchanged. *Done when:* key presses and tablet motion reach a Linux
   `/dev/input/eventN` through uinput.
2. **pxx pass.** Rebuild the same tree with pxx: the `.S` atomics and
   strings, `rumpns_` renaming, link sets, `__thread`/hypercall curlwp,
   inline asm. Following the "lockstep, no workarounds" rule, gaps go to
   pxx as tickets and are not patched around in NetBSD sources.
3. **On Rainyday:** run the same binary over the 0008 gate as user
   `drv-usb`, with a seccomp filter. Add the two gate requirements from
   section 3b to 0008 (contiguous, aligned, 64 KiB-boundary DMA that
   returns the bus address; config-space access). Test kill and restart.
4. **Later:** add `umass` + `scsipi` and export disks through NBD (or
   FUSE). Hurd's `rumpusbdisk` is the model.

Reasons:

- It matches the design (reuse unmodified BSD drivers, drivers as
  processes) and covers the whole roadmap with one stack: HID now, then
  mass storage, hubs, EHCI/OHCI for older machines, and NetBSD's quirk
  tables and real-chipset fixes (`xhci.c` is still being fixed in 2025–26).
- The exact shape (rump xHCI as a user process over a PCI gate, in QEMU)
  is proven by Hurd and kept working by an active downstream whose patches
  Rainyday can read and reuse (BSD-licensed patches against BSD code).
- The host contract is small and almost entirely provided by musl. The
  PCI part is nine functions that are a direct fit for a VFIO-style gate.
- Licensing is clean for an MIT distributed image.

Biggest risks, roughly in order:

1. **Toolchain and build integration** (high). The rump build relies on
   NetBSD's make and config, `objcopy` symbol renaming, link sets, and
   x86-64 `.S` files. Building with pxx alone may need several pxx
   features (an assembler path, a symbol prefix or renamer, section start
   and stop symbols). This is the most likely reason to fall back. The
   spike's step 2 measures it.
2. **Size and debuggability** (medium). About 140k lines of someone else's
   kernel in a 35k-line project. Bugs at the hypercall boundary (locking
   and scheduling of rump virtual CPUs from interrupt threads, curlwp)
   are hard to debug. Hurd needed several rounds of IRQ and DMA fixes.
3. **Missing HID component and an untested path** (medium). Nobody has
   published rump + xHCI + HID. The ukbd/ums glue, wscons, and the event
   extraction (VFS or a custom hook) are new combinations, and ukbd's
   wskbd keymap and console assumptions may need configuration
   (`opt_ukbd_layout.h`, `wskbd ... console ?`).
4. **Interrupt and DMA semantics** (medium). rump is INTx-only by design.
   The gate must provide either a clean MSI/MSI-X → eventfd path or
   correct INTx masking. DMA allocations must be contiguous, aligned and
   boundary-safe, and returned to rump with bus addresses. Without an
   IOMMU, a buggy or killed driver can still corrupt memory.
5. **Upstream drift** (low to medium). Pin a snapshot; rebasing is
   manual (Debian's patch set shows the effort involved). buildrump.sh
   cannot be relied on.
6. **VirtualBox's xHCI** (low, unverified). Untested under rump. The
   0011 "done" line names it, so test it early.

**Fallback (if step 1 or 2 fails):** a small driver from the public xHCI
1.2 and HID 1.11 specs, optionally starting from **coreboot libpayload's
BSD-3 xHCI/hub/HID** (about 5.7k lines, plain C, polling, used in shipping
firmware). It would need event-driven interrupts, hot-unplug, a HID
report-descriptor parser (required for QEMU `usb-tablet`, which has no
boot protocol), and a uinput bridge, for about 4–6k lines total.
Mass storage would then be our own work too, which is the main argument
for attempting rump first.

**Outcome (2026-11-14, ticket 0011):** both were tried.
- **Rump.** Step 1 passed up to the hardware: the libraries build, `rump_init()`
  boots, and `xhci_pci` attaches to a stub bus.
- **The fallback.** It was written alongside rump and finished first, in
  about 1.1k lines rather than 4-6k. It has no hubs yet, and it doesn't
  use libpayload. It now drives keyboards and pointers (`drivers/usbhid`).
- **What's next.** Rump remains the route for mass storage and the rest.
  The next step there is the vfiodev-backed PCI hypercalls.

**Outcome (2026-12-06, ticket 0080): rump's USB stack runs.**
`drivers/rumpusb` is NetBSD's `usb`, `uhub` and its xHCI, EHCI, OHCI and
UHCI drivers in a rump kernel, a process over the device gate, with the
PCI hypercalls rumpnic already had (now shared as
`drivers/lib/rumphost.c`; `docs/rump-nic.md`). Two fixes to the build:
`NUSB_DMA=1` for rump's libusb, and a `bus_dmatag_subregion` stub.
Instead of HID (usbhid keeps keyboards, mice and storage), a small
NetBSD-side driver of ours, `rdusb.c`, takes every device nothing else
does, as ugen would, and serves it to programs two ways:

- **Route A:** a libusb-1.0 backend (`drivers/libusb`) that talks to
  rumpusb over a socket.
- **Route B:** Linux's usbfs in the kernel (`kernel/dev/usbfs.c`,
  `/dev/bus/usb` and sysfs), served by rumpusb through `/dev/usb-host`,
  so Linux's own libusb runs unchanged. The kernel copies programs' data;
  rumpusb never reaches their memory.

On an Intel NUC's xHCI an SDR receiver (high-speed, isochronous IN, 3 x
1024 bytes a microframe) streamed at its exact rate for 60 s with nothing
lost, by either route, at 8-11% of four CPUs (Linux: about 3%; the
difference is copies and wakeups). NetBSD's xHCI did isochronous
high-bandwidth transfers as it is; no patch to NetBSD was needed. Left
(ticket 0082): per-transfer cost, shared buffers, reset, cancelling one
transfer alone.

---

### Sources

- NetBSD src (GitHub mirror): <https://github.com/NetBSD/src> (sparse clone 2026-11-14; commit history through the GitHub API)
- NetBSD PR 55789 (xHCI rump glue, 2020-11-06): <https://gnats.netbsd.org/55789>
- NetBSD 11.0 release: <https://www.netbsd.org/releases/formal-11/NetBSD-11.0.html>
- Kantee, "PCI driver support for rump kernels on Xen", 2013-09-18: <https://blog.netbsd.org/tnf/entry/pci_driver_support_for_rump>
- rumpkernel/buildrump.sh, rumprun, pci-userspace: <https://github.com/rumpkernel>
- ssrg-vt/rumprun-smp: <https://github.com/ssrg-vt/rumprun-smp>
- Hurd rumpusbdisk patch v3 (2023-07-03): <https://lists.gnu.org/archive/html/bug-hurd/2023-07/msg00025.html>
- Hurd USB FAQ: <https://www.gnu.org/software/hurd/faq/usb.html>
- Debian hurd-team rumpkernel packaging: <https://salsa.debian.org/hurd-team/rumpkernel>
- netbsd-bugs, HCI interrupt-lock ordering (2025-07-02): <https://mail-index.netbsd.org/netbsd-bugs/2025/07/02/msg089425.html>
- Genode dde_rump: <https://github.com/genodelabs/genode/tree/master/repos/dde_rump>
- seL4 rump thread: <https://lists.sel4.systems/hyperkitty/list/devel@sel4.systems/thread/ADTORDWZUVEAWJIOT5VMKK72YJDZ7ZDU/>
- coreboot libpayload USB: <https://review.coreboot.org/plugins/gitiles/coreboot/+/refs/heads/main/payloads/libpayload/drivers/usb>
- FreeBSD stand/usb and stand/kshim: <https://github.com/freebsd/freebsd-src/tree/main/stand/usb>
- TinyUSB: <https://github.com/hathach/tinyusb>
- QEMU USB HID descriptors: <https://github.com/qemu/qemu/blob/master/hw/usb/dev-hid.c>
