---
id: 0148
type: feature
area: dev
prio: 60
parent: 
blocked-by:
owner:
created: 2026-12-13
summary: Linux's ramoops idea: the log ring mirrored to a reserved RAM area; after a warm reset or the watchdog's, the next boot (Rainyday or Alpine) reads the last run's log; maybe an EFI variable for power cuts
---

# 0148 crash log kept in RAM across a reset (pstore/ramoops): the log ring in reserved memory, read after a warm reset or watchdog; an EFI variable copy for power cuts if cheap

Asked by the owner through poke (2026-12-13), "totally worth it": a hung
or crashed boot on ford or the NUC leaves nothing to read; after the
watchdog resets the box (0073) the next boot could show what happened.

Plan:
- A fixed area (default 1 MiB) the kernel mirrors its log ring into as it
  writes (a header: magic, boot id, sizes, a checksum; then the text). The
  address: one the firmware leaves alone across a warm reset, which differs
  per box. Try in order: an e820/EFI reserved or unusable range we may use
  (a boot option names it: rainyday.pstore=ADDR,SIZE, also Linux's
  ramoops.mem_address/mem_size so Alpine reads the same area), else the
  top of RAM below 4 GiB taken out of the allocator. Linux's ramoops format
  (its persistent_ram header, the dmesg zone) so Alpine's pstore shows it
  under /sys/fs/pstore without anything of ours.
- At boot: if the area holds a valid previous log, copy it out first
  (/sys/fs/pstore/dmesg-ramoops-0 as Linux's, or /proc/rainyday/lastlog),
  then start the new one.
- Survival: check per box that a warm reset (reboot, the TCO watchdog)
  keeps the contents (ford: AMD, the NUC: Intel); some firmware clears or
  trains memory over it. A cold power cut loses it: then, if cheap, at a
  panic or the watchdog's last pet, the log's tail into an EFI variable
  (Linux's efi-pstore), only where runtime services are there and the
  write is small; never on every line (flash wear).

Done when: on ford and the NUC, ktest=hang, the watchdog's reset, and the
next boot (Rainyday, and Alpine with ramoops options) shows the hung run's
log up to the hang; a normal reboot shows the previous run's end too.

## Log

- 2026-12-13: opened.
- 2026-12-13: first step: ramoops.mem_address=/mem_size=/console_size= (Linux's options): the area kept from the allocator (pmm_init, the early tables, pmm_release), this run's log mirrored into it in Linux's persistent_ram layout (sig DBGC, start, size, ring; console zone at the area's end, as Linux places it with ftrace/pmsg 0); the last run's log at /sys/fs/pstore/console-ramoops-0. tools/pstoretest.sh (QEMU: marker, reboot, found on the second boot) passes. Not yet: Alpine reading our area, ford/NUC warm-reset survival, the EFI-variable copy.
- 2026-12-13: ford (AMD), by hand: (1) a pattern written through /dev/mem into a memmap-reserved 1 MiB at 0x20000000 survived a warm reboot (Alpine to Alpine). (2) our kernel (ce5cfe9) with ramoops.mem_address=0x20000000 mem_size=console_size=0x100000 and ktest=hang: the TCO watchdog reset ford ~85 s after the kernel's fetch; the next boot, stock Alpine 3.24 linux-lts with the same ramoops options plus memmap=0x100000$0x20000000 pmsg_size=0 ftrace_size=0 record_size=0, showed our log as /sys/fs/pstore/console-ramoops-0 (Linux's ramoops reads our layout). Its last line was missing at first: the area is mapped write-back and a reset does not write caches back; now each line's bytes and the header are clflushed at its end, and the hung run's 'ktest: hang' line (10.63 s) arrives. Alpine's own console log is not kept (its kernel has no PSTORE_CONSOLE: the zone stays empty), so Alpine reads ours but writes none. Not yet: the NUC; the EFI-variable copy.
- 2026-12-14: ktest=hangN (N s, up to 3600) for a crash log of a boot that fails later: used on ford for 0086.
- 2026-12-16: 2026-12-16, the NUC (Intel), by hand: one-shot GRUB entries rainyday-pstore and alpine-pstore (ramoops at 0x40000000; `nuc boot rainyday-pstore|alpine-pstore`). A warm reboot keeps the area: the second Rainyday run had the first's log (4474 bytes). Reading it then panicked the kernel (a page fault in memcpy from 0xffffc00000000010). The box reset, and Alpine's ramoops showed that run's log up to the panic: the crash log caught its own bug. The cause: pstore_init ran before uvm_init; an old log over 2 KiB is copied into a vmalloc block, and vm_init then puts a new PDPT in the vmalloc slot, so the copy lost its mapping. Fixed: pstore_init after uvm_init. pstoretest now writes 8 KiB of lines more, so the copy is a large block (it panicked before the fix, passes after). QEMU had passed because its test log was 1.5 KiB.
- 2026-12-16: 2026-12-16, the NUC on bc07d1b (fresh full mklive): Rainyday → warm reboot → Rainyday read the run before's log (4641 bytes, the marker in it) with no panic; → alpine-pstore: Alpine's ramoops showed the second run's log (5295 bytes, its marker). With ford (12-13/14: the watchdog's reset after ktest=hang, Alpine reading it) and the NUC's panic reset above, done. Not done, and left: the EFI-variable copy for power cuts (the plan's 'if cheap'; a cold cut is rare on these boxes, and a write from a panicking kernel into firmware is the risky part); a ticket if it is wanted.
- 2026-12-16: open -> done.
