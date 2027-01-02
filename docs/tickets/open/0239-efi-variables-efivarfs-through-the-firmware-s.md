---
id: 0239
type: feature
area: boot
prio: 40
parent: 
blocked-by:
owner:
created: 2027-01-02
summary: efibootmgr and bootctl cannot read or change boot entries: no efivarfs, the runtime services are never called
---

# 0239 EFI variables: efivarfs through the firmware's runtime services

Booted by UEFI, Rainyday shows /sys/firmware/efi (838254c7: fw_platform_size,
an empty efivars/) but no efivarfs: the kernel never calls the firmware
once boot services end. So efibootmgr, bootctl, grub-install's NVRAM
step and systemd's boot-loader interface (LoaderTimeInitUSec and the
like) cannot read or set EFI variables. Debian's installer path and
kernel upgrades that add a boot entry need it (open list K13).

What it takes:
- efi.c keeps the system table's RuntimeServices pointer and the memory
  map's EFI_MEMORY_RUNTIME ranges (e820_type puts them in "reserved"
  today; they stay so).
- The runtime ranges mapped in a page table of their own, 1:1 or through
  SetVirtualAddressMap (Linux maps them at fixed addresses high up and
  calls SetVirtualAddressMap once; 1:1 is simpler and what many
  firmwares cope with best). Calls run on that table with interrupts
  off, under a lock of their own, through efi_call (the MS x64 ABI),
  with the FPU state saved. A firmware fault must not take the kernel
  down: trap it, log it, turn runtime services off (Linux's
  efi_crash_gracefully_on_page_fault).
- GetVariable, GetNextVariableName, SetVariable,
  QueryVariableInfo, and GetTime/ResetSystem if wanted (reboot through
  the firmware for boxes whose ACPI reset does not work).
- efivarfs as Linux: one file a variable, NAME-GUID, the 4-byte
  attributes in front of the data; a write sets, an unlink deletes
  (with the immutable flag on all but the known boot variables, as
  Linux's efivarfs, so rm -rf cannot brick a box); root only.
- Off by default on a box where a call once failed; efi=noruntime on the
  command line.

Risk: firmware bugs are real (writes that fill NVRAM, machines that
brick). Test on QEMU with OVMF first (its variable store is a file),
then on ford only with the owner's OK (boot entries on its own NVRAM).

Done when: efibootmgr -v lists the entries under OVMF, a new entry made
by efibootmgr -c survives a reboot in the OVMF variable file, bootctl
status reads the loader's variables, and a test (efivartest) covers
read, write, delete and the immutable flag.

## Log

- 2027-01-02: opened.
