#!/usr/bin/env bash
# The screen's size on an installed system, by UEFI in QEMU (OVMF): a
# disk laid out as rainyday-install makes it, with its grub.cfg, grubenv and
# rc.rainyday (taken from tools/live/rainyday-install), a busybox root and
# rainyday-screen. Six boots; the root's /etc/rc.test (BOOT n: after
# rc.rainyday) prints the state and says what the next boot does:
#   the firmware's size (BOOT 1); rainyday-screen try 1024x768
#   the trial: 1024x768, asked; Enter, then yes, then nothing: the
#   machine restarts
#   the firmware's size again (BOOT 2); try 1024x768 again
#   the trial, answered keep (on the serial line): kept (BOOT 3)
#   1024x768 without a trial (BOOT 4); try 1234x567: refused, as the
#   firmware's sizes are known (UEFI stub); tried as without that list
#   the trial falls back to the firmware's size, nothing kept (BOOT 5);
#   back to the firmware's size (rainyday-screen firmware); power off
#   tools/screentest.sh KERNEL.elf      (BUSYBOX=..., default $RAINYDAY_PAYLOAD/busybox-pxx2829)
# Prints "screentest: ok" last, or what went wrong.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
bb=${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx2829}   # (a full one: pixx's, as tools/regress.sh)
ovmf=/usr/share/OVMF
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-screen.XXXXXX")
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
r=$work/root
mkdir -p "$r"/{bin,sbin,etc,root,tmp,proc,sys,dev,run,mnt,boot/grub,usr/sbin}
cp "$bb" "$r/bin/busybox"
for a in $("$bb" --list); do
  [[ $a == busybox ]] || ln -s busybox "$r/bin/$a"
done
# init: rc.rainyday, then the test (as busybox init's sysinit and once);
# reboot and poweroff ask init by a signal, as busybox init takes them
cat > "$r/sbin/init" <<'EOF'
#!/bin/sh
trap 'sync; reboot -f' TERM
trap 'sync; poweroff -f' USR2
/etc/rc.rainyday
/etc/rc.test
while :; do sleep 1; done
EOF
chmod 755 "$r/sbin/init"
printf 'root:x:0:0:root:/root:/bin/sh\n' > "$r/etc/passwd"
printf 'root:x:0:\n' > "$r/etc/group"
echo rainyday > "$r/etc/hostname"
install -m 755 "$here/live/rainyday-screen" "$r/usr/sbin/rainyday-screen"
cp "$kernel" "$r/boot/rainyday.elf"
cp -a /usr/lib/grub/x86_64-efi "$r/boot/grub/"

# rainyday-install's own text: grub.cfg (with its variables) and rc.rainyday
uuid=$(cat /proc/sys/kernel/random/uuid) gate= initrd=
root="root=UUID=$uuid"
g=$r/boot/grub
inst=$here/live/rainyday-install
eval "cat > \"\$g/grub.cfg\" <<EOF
$(sed -n '/^cat > "\$g\/grub.cfg" <<EOF$/,/^EOF$/p' "$inst" | sed '1d;$d')
EOF"
eval "$(sed -n '/^# GRUB.s environment block/,+1p' "$inst")"
sed -n "/^cat > \/mnt\/etc\/rc.rainyday <<'EOF'$/,/^EOF$/p" "$inst" | sed '1d;$d' > "$r/etc/rc.rainyday"
chmod 755 "$r/etc/rc.rainyday"
grep -q 'rainyday-screen confirm' "$r/etc/rc.rainyday" && grep -q load_env "$g/grub.cfg" ||
  { echo "screentest: FAIL could not take rainyday-install's grub.cfg and rc.rainyday"; exit 1; }
cat > "$r/etc/rc.test" <<'EOF'
#!/bin/sh
n=$(( $(cat /root/boot 2>/dev/null || echo 0) + 1 ))
echo $n > /root/boot
sync
echo "BOOT $n: $(rainyday-screen | tr '\n' ';')"
case $n in
1|2) rainyday-screen try 1024x768 > /dev/null; reboot ;;
3) reboot ;;
4) rainyday-screen try 1234x567 || RAINYDAY_FB=/none rainyday-screen try 1234x567 > /dev/null; reboot ;;
*) rainyday-screen firmware > /dev/null; echo "AFTER: $(rainyday-screen | tr '\n' ';')"; echo SCREEN-DONE; poweroff ;;
esac
EOF
chmod 755 "$r/etc/rc.test"

# the disk: GPT, an EFI system partition (GRUB as \EFI\BOOT\BOOTX64.EFI)
# and the ext4 root
img=$work/disk.img
truncate -s 160M "$img"
sfdisk -q --label gpt "$img" <<EOF
start=1MiB, size=32MiB, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B
type=0FC63DAF-8483-4772-8E79-3D69D8477DE4
EOF
printf 'search --no-floppy --fs-uuid --set=root %s\nset prefix=($root)/boot/grub\n' "$uuid" > "$work/early.cfg"
grub-mkimage -O x86_64-efi -o "$work/BOOTX64.EFI" -c "$work/early.cfg" -p /boot/grub \
  part_gpt ext2 search search_fs_uuid normal configfile || exit 1
mkfs.vfat -C -n EFI "$work/esp.img" 32768 > /dev/null || exit 1
mmd -i "$work/esp.img" ::/EFI ::/EFI/BOOT && mcopy -i "$work/esp.img" "$work/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI || exit 1
dd if="$work/esp.img" of="$img" bs=1M seek=1 conv=notrunc status=none
mke2fs -q -F -t ext4 -U "$uuid" -L rainyday -d "$r" "$work/root.img" 120M || exit 1
dd if="$work/root.img" of="$img" bs=1M seek=33 conv=notrunc status=none

[[ ${KEEP:-} == 1 ]] && cp "$img" "$work/disk0.img"     # (as made, for a look afterwards)
cp "$ovmf/OVMF_VARS_4M.fd" "$work/vars.fd"
nice qemu-system-x86_64 -enable-kvm -cpu host -M q35 -m 1G \
  -drive if=pflash,format=raw,readonly=on,file="$ovmf/OVMF_CODE_4M.fd" \
  -drive if=pflash,format=raw,file="$work/vars.fd" \
  -drive file="$img",format=raw,if=none,id=d -device ide-hd,drive=d,bus=ide.0 \
  -serial unix:"$work/ser",server=on,wait=off -display none </dev/null >/dev/null 2>&1 &
qemu=$!
# (the first trial gets answers that do not count; the second keep)
python3 "$here/serdrive.py" "$work/ser" 400 "Keep it?" '\r' "Type keep to" 'yes\r' "Type keep to" "" \
  "BOOT 2" "" "Keep it?" 'keep\r' \
  "SCREEN-DONE" "" > "$work/log" 2>&1   # (the last send meets a machine already off)
kill $qemu 2>/dev/null; wait $qemu 2>/dev/null
log=$(tr -d '\r' < "$work/log")
printf '%s\n' "$log" | grep -aE 'BOOT|AFTER|Keep it|kept|not kept|offer|rainyday: (screen|UEFI):|panic'
fail=
want() { grep -aqF -- "$1" <<< "$log" || { echo "screentest: missing: $1"; fail=1; }; }
want "BOOT 1: screen: 1280x800;setting: the firmware's own size;the monitor's EDID: not known;the firmware offers: 1280x800 640x480 "
want "The screen is now 1024x768. Keep it?"
want "not kept; restarting"
want "BOOT 2: screen: 1280x800;setting: the firmware's own size;"
want "kept: 1024x768"
want "BOOT 3: screen: 1024x768;setting: 1024x768;"
want "BOOT 4: screen: 1024x768;setting: 1024x768;"
want "the firmware does not offer 1234x567; it offers: "
want "1234x567 is not one the firmware offers"
want "BOOT 5: screen: 1280x800;setting: 1024x768;"
want "AFTER: screen: 1280x800;setting: the firmware's own size;"
[[ -z $fail ]] && echo "screentest: ok"
