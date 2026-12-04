---
id: 0074
type: bug
area: boot
prio: 70
parent: 
blocked-by:
owner:
created: 2026-12-04
summary: Limine (UEFI) refused the kernel: fixed at 1 MiB, which OVMF holds; now a relocatable Multiboot2 image
---

# 0074 Limine under UEFI: 'no viable load address': the kernel relocatable (Multiboot2 tag 10)

Reported by pixx-cc (2026-12-04): nodisx installs Rainyday beside Linux
with Limine (9.x, Alpine 3.24) as the loader for every kernel. Under OVMF
Limine stopped: 'multiboot2: Could not find viable load address for
executable'. The image was fixed at physical 1 MiB (its PT_LOADs up to
~28 MiB), which the firmware holds; GRUB's relocator copes, Limine has
none.

Done when: nodisx's disk boots Rainyday through Limine under OVMF, and
the other loaders (QEMU -kernel, GRUB BIOS and UEFI, PVH) as before.

Done when: 

## Log

- 2026-12-04: opened.
- 2026-12-04: Fixed: the Multiboot2 header has the relocatable tag (type 10: 1 MiB up, ending below 1 GiB for the identity map, 4 KiB aligned, lowest first). boot.S finds the delta (where the image is less where linked): start32 by a call with the Multiboot2 information's reserved word as a 4-byte stack (Multiboot 1 and PVH: 0), efi_start64 RIP-relative; every physical address in the boot path is V2P + the delta (the GDT pointer's base patched, the jump to 64-bit mode a far return). The kernel window is now 4 KiB pages (32 PTs, 64 MiB of image: the delta need not be 2 MiB aligned since the image is linked at 1 MiB), at phys delta up; the identity and direct maps as before. C: kernel_delta (image_phys, vm.c's boot PML4, smp.c's trampoline tables, pmm_init from the image's real end: RAM below a moved image left unused); a panic if the image outgrows 64 MiB; hibernation only from an image at its linked place (the resume stub maps the window at 0; resuming from a moved kernel is fine). Tried: pixx's nodisx disk (a copy) with our kernel through Limine under OVMF: moved to 0x900000, boots to the login prompt, gcc and pxx; QEMU -kernel -smp 2 (threads, scmtest) gcc and pxx; GRUB BIOS (units ISO=1); GRUB UEFI with boot services (screentest: ok). Not tried: PVH (microvm), S3/S4 with a moved image.
- 2026-12-04: PVH tried too: QEMU microvm and cloud-hypervisor boot Alpine with 2 CPUs (gcc), delta 0 as before. Left untried: S3 with a moved image (the trampoline's tables come from image_phys, so it should hold).
- 2026-12-04: open -> done. Limine under OVMF loads Rainyday moved (0x900000) and it runs (the ssh check of 0070 booted that way); PVH unchanged. S3 with a moved image untried (should hold: the trampoline's tables come from image_phys).
