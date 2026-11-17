#!/bin/sh
# mkiso.sh KERNEL INITRD OUT.iso [CMDLINE]
# A bootable image: GRUB for both BIOS and UEFI (one hybrid ISO, which also
# boots written to a USB stick or attached as a disk), loading the kernel
# with Multiboot2 and the initrd as its module.
set -e
K=$1 I=$2 OUT=$3 CMDLINE=${4:-}
[ -f "$K" ] && [ -f "$I" ] && [ -n "$OUT" ] || { echo "usage: mkiso.sh KERNEL INITRD OUT.iso [CMDLINE]" >&2; exit 2; }
T=$(mktemp -d "${TMPDIR:-/tmp}/nilix-iso.XXXXXX")
mkdir -p "$T/boot/grub"
cp "$K" "$T/boot/nilix.elf"
cp "$I" "$T/boot/initrd"
cat > "$T/boot/grub/grub.cfg" <<CFG
insmod all_video
serial --unit=0 --speed=115200
terminal_input console serial
terminal_output console serial
set timeout=1
set default=0
menuentry "Nilix" {
    multiboot2 /boot/nilix.elf $CMDLINE
    module2 /boot/initrd initrd
    boot
}
CFG
grub-mkrescue -o "$OUT" "$T" 2>/dev/null
echo "$OUT"
