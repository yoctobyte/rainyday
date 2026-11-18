#!/usr/bin/env bash
# Network boot (tools/mknetboot.sh, docs/netboot.md) in QEMU, whose user
# network has a TFTP server: the firmware's PXE loads GRUB, GRUB the
# kernel and a small initrd, which prints its command line. Then a
# boot/grub/mac-MAC.cfg for the machine's MAC gives it another command
# line and another initrd, and a machine with another MAC is not told.
#   tools/netboottest.sh KERNEL.elf BUSYBOX
#   FW=bios (default) | uefi (OVMF)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-netboot.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
mk() {                                  # mk NAME: an initrd that says NAME and its command line
  cat > "$work/run.sh" <<EOF
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc
mount -t proc proc /proc
echo "nb: $1 up, cmdline \$(cat /proc/cmdline)"
poweroff -f
EOF
  chmod 755 "$work/run.sh"
  "$here/mkroot-busybox.sh" "$work/$1.cpio" "$bb" "$work/run.sh" >/dev/null
}
mk first
mk second
"$here/mknetboot.sh" "$kernel" "$work/first.cpio" "$work/tftp" "nbtest=plain" >/dev/null || exit 1
cp "$work/second.cpio" "$work/tftp/boot/second.cpio"
fw=()
boot=boot/grub/i386-pc/core.0
if [[ ${FW:-bios} == uefi ]]; then
  cp /usr/share/OVMF/OVMF_VARS_4M.fd "$work/vars.fd"
  fw=(-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd
      -drive "if=pflash,format=raw,file=$work/vars.fd")
  boot=boot/grub/x86_64-efi/core.efi
fi
run() {                                 # run MAC: boot once, the serial line's nb: lines
  timeout 120 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 256M "${fw[@]}" -display none \
    -no-reboot -serial "file:$work/console" -boot n \
    -netdev "user,id=n0,tftp=$work/tftp,bootfile=$boot" -device "e1000,netdev=n0,mac=$1" </dev/null >/dev/null 2>&1
  tr -d '\r' < "$work/console" | grep -ao 'nb: .*'
}
out=$(run 52:54:00:12:34:56)
printf 'set rainyday_cmdline="nbtest=mac"\nset rainyday_initrd=/boot/second.cpio\n' > "$work/tftp/boot/grub/mac-52:54:00:12:34:56.cfg"
out="$out
$(run 52:54:00:12:34:56)
$(run 52:54:00:12:34:57)"
echo "$out"
ok=1
[[ $(sed -n 1p <<< "$out") == "nb: first up, cmdline nbtest=plain" ]] || { echo "netboottest: the plain boot"; ok=0; }
[[ $(sed -n 2p <<< "$out") == "nb: second up, cmdline nbtest=mac" ]] || { echo "netboottest: the MAC's own boot"; ok=0; }
[[ $(sed -n 3p <<< "$out") == "nb: first up, cmdline nbtest=plain" ]] || { echo "netboottest: another MAC's boot"; ok=0; }
if [[ $ok == 1 ]]; then echo "netboottest: PASS"; else echo "netboottest: FAIL"; exit 1; fi
