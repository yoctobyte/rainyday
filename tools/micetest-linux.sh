#!/usr/bin/env bash
# user/micetest under Linux, to compare Rainyday's mousedev with (ticket 0047):
#   tools/micetest-linux.sh VMLINUZ MODULES [BUSYBOX]
# UNIT=speedtest (or another user/*.c) runs that instead (ticket 0060).
# MODULES: that kernel's lib/modules/VERSION (uinput, evdev, mousedev are
# loaded from it). Alpine's linux-lts (vmlinuz-lts and lib/modules from
# its linux-lts apk) is what it was checked with. Prints micetest's
# output; on Rainyday run it as a unit (tools/units.sh KERNEL micetest).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") mods=$2 bb=${3:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-394sh}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-mice.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
unit=${UNIT:-micetest}
gcc -O2 -Wall -static -o "$work/micetest" "$here/../user/$unit.c" || exit 1
extra=()
mkdir -p "$work/mod"
for m in drivers/input/misc/uinput drivers/input/evdev drivers/input/mousedev fs/fuse/fuse; do
  f=$(ls "$mods/kernel/$m".ko* 2>/dev/null | head -1)
  [[ -n $f ]] || continue               # (built in)
  case $f in *.gz) gzip -dc "$f" ;; *.zst) zstd -dcq "$f" ;; *.xz) xz -dc "$f" ;; *) cat "$f" ;; esac > "$work/mod/${m##*/}.ko"
  extra+=("mod/${m##*/}.ko=$work/mod/${m##*/}.ko")
done
cat > "$work/run.sh" <<'EOF'
#!/bin/ash
export PATH=/bin:/sbin
mkdir -p /dev /sys /proc
mount -t devtmpfs dev /dev
exec </dev/console >/dev/console 2>&1
mount -t proc proc /proc
mount -t sysfs sys /sys
for m in uinput evdev mousedev fuse; do [ -e /mod/$m.ko ] && insmod /mod/$m.ko; done
echo "micetest: Linux $(uname -r): $(ls /dev/uinput /dev/input 2>&1 | tr "\n" " ")"
/bin/micetest
echo MICE-DONE
poweroff -f
EOF
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/micetest=$work/micetest" "${extra[@]}" >/dev/null
timeout 120 nice qemu-system-x86_64 -enable-kvm -cpu host -machine pc,i8042=off -kernel "$kernel" -m 1G ${QEMU_EXTRA:-} \
  -serial "file:$work/console" -display none -no-reboot -initrd "$work/root.cpio" \
  -append "console=ttyS0 quiet" </dev/null >/dev/null 2>&1
grep -a "micetest\|insmod\|mousedev\|uinput\|$unit" "$work/console"
grep -aq "$unit: ok" "$work/console"
