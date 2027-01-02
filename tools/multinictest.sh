#!/usr/bin/env bash
# Several network interfaces: three cards on three QEMU user-mode networks,
# virtio-net (eth0, 10.0.2.0/24, by ip=), e1000e
# (eth1, 10.0.3.0/24) and igb (eth2, 10.0.4.0/24), those two configured by
# DHCP (busybox udhcpc: a packet socket on that interface). Then a file is
# fetched from the host through each interface's own gateway (.2 on each),
# and each interface's counters must have moved.
#   tools/multinictest.sh KERNEL.elf BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-mnic.XXXXXX")
mkdir -p "$work/www"
head -c 300000 /dev/urandom > "$work/www/blob"
sum=$(md5sum < "$work/www/blob" | cut -d' ' -f1)
port=$((20000 + RANDOM % 20000))
python3 -m http.server "$port" --bind 127.0.0.1 --directory "$work/www" > "$work/http.log" 2>&1 &
http=$!
trap 'kill $http 2>/dev/null; [[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/dhcp.sh" <<'EOF'
#!/bin/sh
# udhcpc's script: the address it got, on its interface
case $1 in
  bound|renew) ip addr add "$ip/${mask:-24}" dev "$interface" && echo "mnic: $interface got $ip/${mask:-24}" ;;
esac
EOF
cat > "$work/run.sh" <<EOF
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
ip link set lo up
echo "mnic: links \$(ip -o link | cut -d: -f2 | tr -d ' ' | tr '\n' ' ')"
for i in eth1 eth2; do
  ip link set \$i up
  udhcpc -i \$i -n -q -t 5 -s /bin/dhcp.sh 2>&1 | grep -v "^udhcpc: \(started\|broadcasting\|sending\|selecting\|lease\)"
done
ip -o -4 addr | sed 's/^/mnic: addr /'
for gw in 10.0.2.2 10.0.3.2 10.0.4.2; do
  wget -q -O /tmp/b http://\$gw:$port/blob && echo "mnic: via \$gw \$(md5sum < /tmp/b | cut -d' ' -f1)"
  rm -f /tmp/b
done
sed -n '3,\$p' /proc/net/dev | sed 's/^/mnic: dev /'
echo MNIC-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh" "$work/dhcp.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/dhcp.sh=$work/dhcp.sh" >/dev/null
timeout 120 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 512M -kernel "$kernel" -append "ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0 \
  -netdev user,id=n1,net=10.0.3.0/24 -device e1000e,netdev=n1 \
  -netdev user,id=n2,net=10.0.4.0/24 -device igb,netdev=n2 </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^mnic:\|^rainyday: eth\|^rainyday: net' "$c"
ok=1
grep -aq '^mnic: links lo eth0 eth1 eth2 ' "$c" || { echo "multinictest: not lo, eth0, eth1, eth2"; ok=0; }
for i in eth1 eth2; do
  grep -aq "^mnic: $i got " "$c" || { echo "multinictest: no DHCP address on $i"; ok=0; }
done
for gw in 10.0.2.2 10.0.3.2 10.0.4.2; do
  grep -aq "^mnic: via $gw $sum\$" "$c" || { echo "multinictest: no good fetch via $gw"; ok=0; }
done
for i in eth0 eth1 eth2; do   # (each moved over 300 KB: its receive bytes)
  rx=$(grep -a "^mnic: dev *$i:" "$c" | sed 's/.*: *//' | awk '{print $1}')
  [[ -n $rx && $rx -gt 300000 ]] || { echo "multinictest: $i received ${rx:-nothing}"; ok=0; }
done
if [[ $ok == 1 ]]; then echo "multinictest: PASS"; else echo "multinictest: FAIL"; exit 1; fi
