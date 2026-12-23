#!/usr/bin/env bash
# AHCI drives' names (0172's regression): a disk is sda, sdb ... in the
# order found, whatever ports CD drives take before it; CD drives sr0, sr1.
# Two boots on q35 (its AHCI's ports are ide.0 ..):
#   a CD drive on port 0, the disk on port 1: sda and sr0
#   disk, CD, disk, CD on ports 0-3, and a disk on a second AHCI
#   controller: sda sdb sdc and sr0 sr1, with sda's minor 0, sdb's 16
#   tools/sdnametest.sh KERNEL.elf BUSYBOX
# Prints "sdnametest: PASS" last, or what differs and FAIL.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-sdn.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys
mount -t proc proc /proc
mount -t sysfs sys /sys
echo "sdn: block $(ls /sys/block | grep '^s[dr]' | tr '\n' ' ')"
for b in /sys/block/s[dr]*; do echo "sdn: $(basename $b) $(cat $b/dev)"; done
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" >/dev/null
for i in 0 1 2 3; do truncate -s 8M "$work/d$i.img"; done
ok=1
boot() {   # name, want, qemu args
  local name=$1 want=$2; shift 2
  timeout 60 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 256M -kernel "$kernel" \
    -initrd "$work/root.cpio" -serial "file:$work/$name.log" -display none -no-reboot "$@" </dev/null >/dev/null 2>&1
  tr -d '\r' < "$work/$name.log" | grep -a '^sdn:' | sed "s/^/$name: /"
  local got; got=$(tr -d '\r' < "$work/$name.log" | grep -a '^sdn: block ' | sed 's/^sdn: block //; s/ *$//')
  [[ $got == "$want" ]] || { echo "sdnametest: $name: $got, not $want"; ok=0; }
}
d() { echo "-drive if=none,id=$1,format=raw,file=$work/$1.img"; }
boot cd-first "sda sr0" -device ide-cd,bus=ide.0 $(d d0) -device ide-hd,drive=d0,bus=ide.1
boot mixed "sda sdb sdc sr0 sr1" \
  $(d d0) -device ide-hd,drive=d0,bus=ide.0 -device ide-cd,bus=ide.1 \
  $(d d1) -device ide-hd,drive=d1,bus=ide.2 -device ide-cd,bus=ide.3 \
  -device ahci,id=a2 $(d d2) -device ide-hd,drive=d2,bus=a2.0
grep -aq '^sdn: sda 8:0$' <(tr -d '\r' < "$work/mixed.log") && grep -aq '^sdn: sdb 8:16$' <(tr -d '\r' < "$work/mixed.log") ||
  { echo "sdnametest: sda, sdb not 8:0, 8:16"; ok=0; }
if [[ $ok == 1 ]]; then echo "sdnametest: PASS"; else echo "sdnametest: FAIL"; exit 1; fi
