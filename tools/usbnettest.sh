#!/usr/bin/env bash
# A USB network adapter (CDC-ECM: QEMU's usb-net) on QEMU's xHCI, driven
# by usbhid (drivers/usbhid/ether.c) as a plain user under seccomp: the
# adapter becomes eth0 with the adapter's own MAC, and Rainyday's stack
# does DHCP, a ping and a fetch from the host through it; the interface
# goes when the adapter is unplugged (QMP device_del).
#   tools/usbnettest.sh KERNEL.elf BUSYBOX [USBHID]
#   DRIVER_ARGS=...  for usbhid (default: -u 150)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 drv=${3:-$here/../drivers/build/usbhid}
[[ -x $drv ]] || { echo "usbnettest: no $drv (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-usbnet.XXXXXX")
mkdir -p "$work/www"
head -c 300000 /dev/urandom > "$work/www/blob"
sum=$(md5sum < "$work/www/blob" | cut -d' ' -f1)
port=$((20000 + RANDOM % 20000))
python3 -m http.server "$port" --bind 127.0.0.1 --directory "$work/www" > "$work/http.log" 2>&1 &
http=$!
trap 'kill $http 2>/dev/null; [[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/dhcp.sh" <<'EOF'
#!/bin/sh
case $1 in
  bound|renew)
    ip addr add "$ip/${mask:-24}" dev "$interface" && echo "unet: $interface got $ip/${mask:-24}"
    [ -n "$router" ] && ip route add default via "${router%% *}" dev "$interface" ;;
esac
EOF
cat > "$work/run.sh" <<EOF
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
ip link set lo up
/bin/usbhid ${DRIVER_ARGS:--u 150} > /tmp/u.log 2>&1 &
i=0; while ! grep -q 'network adapter' /tmp/u.log && [ \$i -lt 200 ] && kill -0 \$! 2>/dev/null; do usleep 100000; i=\$((i+1)); done
sed 's/^/unet: /' /tmp/u.log
ifc=\$(sed -n 's/.*network adapter (CDC-ECM) .*, \([a-z0-9]*\)\$/\1/p' /tmp/u.log)
echo "unet: link \$(ip -o link show \$ifc | sed 's/.*link\/ether \([0-9a-f:]*\).*/\1/')"
ip link set \$ifc up
udhcpc -i \$ifc -n -q -t 8 -s /bin/dhcp.sh 2>&1 | grep -v "^udhcpc: \(started\|broadcasting\|sending\|selecting\|lease\)"
ping -c 3 -W 2 10.0.2.2 | grep -q ' 0% packet loss' && echo "unet: ping ok"
wget -q -O /tmp/b http://10.0.2.2:$port/blob && echo "unet: fetched \$(md5sum < /tmp/b | cut -d' ' -f1)"
grep "\$ifc:" /proc/net/dev | sed "s/^ */unet: dev /"
echo "unet: UNPLUG"
i=0; while [ -e /sys/class/net/\$ifc ] && [ \$i -lt 100 ]; do usleep 100000; i=\$((i+1)); done
[ -e /sys/class/net/\$ifc ] || echo "unet: \$ifc gone"
sed "s/^/unet: late: /" /tmp/u.log | tail -n 5
echo UNET-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh" "$work/dhcp.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/dhcp.sh=$work/dhcp.sh" "bin/usbhid=$drv" >/dev/null
qmp=$work/qmp.sock
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -device qemu-xhci,id=xhci -netdev user,id=n0 -device usb-net,netdev=n0,bus=xhci.0,id=unet,mac=52:54:00:aa:bb:01 \
  -append "vfio-pci.ids=1b36:000d" -qmp "unix:$qmp,server=on,wait=off" </dev/null >/dev/null 2>&1 &
vm=$!
python3 - "$qmp" "$work/console" <<'EOF'
import json, socket, sys, time
qmp, con = sys.argv[1], sys.argv[2]
s = socket.socket(socket.AF_UNIX)
for _ in range(100):
    try:
        s.connect(qmp)
        break
    except OSError:
        time.sleep(0.1)
s.settimeout(1)
def cmd(c):
    s.send(json.dumps(c).encode())
    time.sleep(0.2)
    try:
        s.recv(65536)
    except OSError:
        pass
cmd({"execute": "qmp_capabilities"})
end = time.time() + 150
while time.time() < end:
    try:
        if "unet: UNPLUG" in open(con, errors="replace").read():
            break
    except OSError:
        pass
    time.sleep(0.2)
cmd({"execute": "device_del", "arguments": {"id": "unet"}})
EOF
wait $vm
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^unet:' "$c" | grep -v UNPLUG
ok=1
need() { grep -aq "$1" "$c" || { echo "usbnettest: missing: $1"; ok=0; }; }
need '^unet: usbhid: .*running (xHCI'
need '^unet: usbhid: port [0-9]*: network adapter (CDC-ECM) .*, eth0$'
need '^unet: eth0 got 10\.0\.2\.'
need '^unet: ping ok$'
need "^unet: fetched $sum\$"
need '^unet: eth0 gone$'
grep -aq '^UNET-DONE' "$c" || { echo "usbnettest: did not finish"; ok=0; }
if [[ $ok == 1 ]]; then echo "usbnettest: PASS"; else echo "usbnettest: FAIL"; exit 1; fi
