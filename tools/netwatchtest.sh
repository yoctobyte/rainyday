#!/usr/bin/env bash
# rainyday-netwatch (tools/live): a box whose network dies reboots itself.
# The guest gets DHCP, starts netwatch with rainyday.netwatch=1:/dev/vda,
# then drops its default route; netwatch must save the state to the disk
# and reboot (QEMU -no-reboot: exits) within a minute and a half; netwatch-last.txt is written at 2 minutes.
#   tools/netwatchtest.sh KERNEL.elf BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-nw.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || { chmod -R u+rwX "$work"; rm -rf -- "$work"; }' EXIT
truncate -s 8M "$work/disk.img" && mkfs.ext2 -q -F "$work/disk.img"
cat > "$work/run.sh" <<'E2'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null
ip link set lo up
ip link set eth0 up
udhcpc -i eth0 -n -q -s /bin/dhcp.sh >/dev/null 2>&1
ip route | sed 's/^/nw: route /'
/bin/rainyday-netwatch &
sleep 130
echo "nw: gateway gone"
ip route del default
sleep 200
echo "nw: STILL-UP (no reboot)"
poweroff -f
E2
cat > "$work/dhcp.sh" <<'E2'
#!/bin/sh
case $1 in bound|renew) ip addr add "$ip/${mask:-24}" dev "$interface"; [ -n "$router" ] && ip route add default via "${router%% *}" dev "$interface" ;; esac
E2
chmod 755 "$work/run.sh" "$work/dhcp.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/dhcp.sh=$work/dhcp.sh" \
  "bin/rainyday-netwatch=$here/live/rainyday-netwatch" >/dev/null
timeout 400 qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -machine q35 -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0 -drive "file=$work/disk.img,format=raw,if=virtio" \
  -append "rainyday.netwatch=1:/dev/vda" </dev/null >/dev/null 2>&1
c=$work/out; tr -d '\r' < "$work/console" > "$c"
grep -a 'nw:\|netwatch' "$c"
ok=1
grep -aq 'rainyday-netwatch: no gateway' "$c" || { echo "netwatchtest: no reboot"; ok=0; }
grep -aq 'STILL-UP' "$c" && { echo "netwatchtest: stayed up"; ok=0; }
debugfs -R ls "$work/disk.img" 2>/dev/null | grep -q "netwatch-[0-9]" || { echo "netwatchtest: no state file"; ok=0; }
debugfs -R ls "$work/disk.img" 2>/dev/null | grep -q "netwatch-last.txt" || { echo "netwatchtest: no periodic state"; ok=0; }
if [[ $ok == 1 ]]; then echo "netwatchtest: PASS"; else echo "netwatchtest: FAIL"; exit 1; fi
