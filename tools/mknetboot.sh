#!/bin/sh
# mknetboot.sh KERNEL INITRD DIR [CMDLINE]
# A network boot (PXE): DIR becomes the root of a TFTP server, holding
# GRUB's network images (grub-mknetdir) and the kernel and initrd, with
# the same menu as mkiso.sh's ISO. The DHCP server names the image by
# firmware:
#   BIOS (PXE):  boot/grub/i386-pc/core.0
#   UEFI:        boot/grub/x86_64-efi/core.efi
# GRUB then loads boot/grub/grub.cfg and the rest from the same server.
# Read after the menu's settings, when they are there: boot/grub/local.cfg
# (for every machine), then boot/grub/mac-MAC.cfg (for the machine whose
# booting card has that MAC: lower case, colons; GRUB's net_default_mac).
# They may set rainyday_cmdline (the kernel's command line), rainyday_extra
# (more for it: e.g. the live system's rainyday.run=URL), rainyday_initrd
# (another initrd, e.g. a test's), or anything else of GRUB's: what a test
# box should do this time. See docs/netboot.md.
set -e
K=$1 I=$2 D=$3 CMDLINE=${4:-}
[ -f "$K" ] && [ -f "$I" ] && [ -n "$D" ] || { echo "usage: mknetboot.sh KERNEL INITRD DIR [CMDLINE]" >&2; exit 2; }
mkdir -p "$D/boot/grub"
grub-mknetdir --net-directory="$D" --subdir=boot/grub -d /usr/lib/grub/i386-pc > /dev/null
grub-mknetdir --net-directory="$D" --subdir=boot/grub -d /usr/lib/grub/x86_64-efi > /dev/null
cp "$K" "$D/boot/rainyday.elf"
cp "$I" "$D/boot/initrd"
cat > "$D/boot/grub/grub.cfg" <<CFG
# the firmware's video only (UEFI's GOP, the BIOS's VBE): GRUB's own
# drivers for emulators' cards would set modes behind the firmware's back
if [ "\$grub_platform" = efi ]; then insmod efi_gop; else insmod vbe; fi
serial --unit=0 --speed=115200
terminal_input console serial
terminal_output console serial
set timeout=1
set default=0
set rainyday_cmdline="$CMDLINE"
set rainyday_initrd=/boot/initrd
set rainyday_extra=
set rainyday_screen=
source \$prefix/local.cfg
source \$prefix/mac-\$net_default_mac.cfg
# (a file from before the renames sets gibux_* (Gibux, until 2026-11-17)
# or nilix_* (Nilix, until 2026-11-18))
if [ -n "\$gibux_cmdline" ]; then set rainyday_cmdline="\$gibux_cmdline"; fi
if [ -n "\$gibux_extra" ]; then set rainyday_extra="\$gibux_extra"; fi
if [ -n "\$gibux_initrd" ]; then set rainyday_initrd="\$gibux_initrd"; fi
if [ -n "\$nilix_cmdline" ]; then set rainyday_cmdline="\$nilix_cmdline"; fi
if [ -n "\$nilix_extra" ]; then set rainyday_extra="\$nilix_extra"; fi
if [ -n "\$nilix_initrd" ]; then set rainyday_initrd="\$nilix_initrd"; fi
menuentry "Rainyday (network)" {
    echo "loading the kernel and the initrd from \$root"
    multiboot2 /boot/rainyday.elf \$rainyday_cmdline \$rainyday_extra
    if [ -n "\$rainyday_screen" ]; then set gfxpayload="\$rainyday_screen"; fi
    module2 \$rainyday_initrd initrd
    boot
}
# no display driver: the firmware's screen only (rainyday-gpud leaves the cards alone)
menuentry "Rainyday (network), safe graphics" {
    multiboot2 /boot/rainyday.elf \$rainyday_cmdline \$rainyday_extra rainyday.graphics=safe
    if [ -n "\$rainyday_screen" ]; then set gfxpayload="\$rainyday_screen"; fi
    module2 \$rainyday_initrd initrd
    boot
}
CFG
echo "$D: BIOS boot/grub/i386-pc/core.0, UEFI boot/grub/x86_64-efi/core.efi"
