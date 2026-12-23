#!/bin/sh
# mkiso.sh KERNEL INITRD OUT.iso [CMDLINE]
# A bootable image: GRUB for both BIOS and UEFI (one hybrid ISO, which also
# boots written to a USB stick or attached as a disk), loading the kernel
# with Multiboot2 and the initrd as its module.
set -e
K=$1 I=$2 OUT=$3 CMDLINE=${4:-}
[ -f "$K" ] && [ -f "$I" ] && [ -n "$OUT" ] || { echo "usage: mkiso.sh KERNEL INITRD OUT.iso [CMDLINE]" >&2; exit 2; }
T=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-iso.XXXXXX")
mkdir -p "$T/boot/grub"
cp "$K" "$T/boot/rainyday.elf"
cp "$I" "$T/boot/initrd"
cat > "$T/boot/grub/grub.cfg" <<CFG
# the firmware's video only (UEFI's GOP, the BIOS's VBE): GRUB's own
# drivers for emulators' cards would set modes behind the firmware's back
if [ "\$grub_platform" = efi ]; then insmod efi_gop; else insmod vbe; fi
serial --unit=0 --speed=115200
terminal_input console serial
terminal_output console serial
set timeout=1
set default=0
menuentry "Rainyday" {
    multiboot2 /boot/rainyday.elf $CMDLINE
    module2 /boot/initrd initrd
    boot
}
# no display driver: the firmware's screen only (rainyday-gpud leaves the
# cards alone; for a card whose driver fails it)
menuentry "Rainyday, safe graphics" {
    multiboot2 /boot/rainyday.elf $CMDLINE rainyday.graphics=safe
    module2 /boot/initrd initrd
    boot
}
# another screen size, for this boot (one the firmware does not offer:
# its own instead); the entry above keeps the firmware's
submenu "Rainyday, another screen size" {
CFG
for s in 2560x1440 1920x1200 1920x1080 1680x1050 1600x900 1440x900 1366x768 1280x1024 1280x800 1024x768 800x600 640x480; do
    cat >> "$T/boot/grub/grub.cfg" <<CFG
    menuentry "$s" {
        multiboot2 /boot/rainyday.elf $CMDLINE
        set gfxpayload=$s
        module2 /boot/initrd initrd
        boot
    }
CFG
done
echo "}" >> "$T/boot/grub/grub.cfg"
# grub-mkrescue puts in what GRUB this machine has, and says nothing of what it has not
for p in "i386-pc BIOS grub-pc-bin biosdisk" "x86_64-efi UEFI grub-efi-amd64-bin efi_gop"; do
    set -- $p
    if [ -n "${GRUB_DIR:-}" ]; then     # (that directory's platform alone)
        [ -e "$GRUB_DIR/$4.mod" ] || echo "mkiso: WARNING: GRUB_DIR has no GRUB for $2: the image will not start by $2" >&2
        continue
    fi
    [ -e "/usr/lib/grub/$1/moddep.lst" ] || [ -e "/usr/share/grub/$1/moddep.lst" ] || [ -e "/usr/lib/grub2/$1/moddep.lst" ] ||
        echo "mkiso: WARNING: no GRUB for $2 here (/usr/lib/grub/$1; Debian's $3): the image will not start by $2" >&2
done
# GRUB_DIR=.../x86_64-efi: that platform's modules alone (a machine without
# them installed: failsafetest on seven)
grub-mkrescue ${GRUB_DIR:+-d "$GRUB_DIR"} -o "$OUT" "$T" 2>/dev/null
echo "$OUT"
