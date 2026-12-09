#!/usr/bin/env bash
# NetBSD's driver for a network card, as a process: drivers/rumpnic (a rump
# kernel with wm, igc, re, rge or pcn) takes QEMU's card through the device gate and
# bridges it to a TAP, which it names eth0. Rainyday then configures it by DHCP, pings
# QEMU's gateway and fetches a file from the host through it.
#   tools/rumpnictest.sh KERNEL.elf BUSYBOX [RUMPNIC]
#   NIC=e1000 (8086:100e, default) | e1000e (8086:10d3) | igb (8086:10c9) | pcnet (1022:2000)
#         | rtl8139 (10ec:8139, the 8139C+: NetBSD's re) | virtio (1af4:1041, virtio 1.0 only: NetBSD's vioif;
#         legacy virtio's BAR0 is I/O space, which rump's PCI does not map; not with IOMMU=1: QEMU's virtio
#         bypasses a vIOMMU (the driver's bus addresses wrong for it) unless iommu_platform=on, and NetBSD's
#         virtio does not negotiate VIRTIO_F_ACCESS_PLATFORM: "feature negotiation failed")
#   IOMMU=1   q35 with an Intel IOMMU: the driver confined to its own memory
#   CMDLINE=...  more for the kernel's command line (e.g. invariants=20)
#   DRIVER_ARGS=...  more for rumpnic (e.g. -u 150: as uid 150, under seccomp)
#   HOLD=SECS  the card's group held open that long as rumpnic starts (as
#             another driver looking at it does); with DRIVER_ARGS=-w rumpnic
#             must wait and take it, not give up
#   BIND=1    the card gated after boot (rainyday-gate-nics: driver_override and
#             drivers_probe, as the live image does), not by vfio-pci.ids=;
#             only for a card no kernel driver takes (NIC=pcnet, rtl8139)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 rn=${3:-$here/../drivers/build/rumpnic}
nic=${NIC:-e1000}
case $nic in
  e1000) id=8086:100e ;; e1000e) id=8086:10d3 ;; igb) id=8086:10c9 ;; pcnet) id=1022:2000 ;; rtl8139) id=10ec:8139 ;;
  virtio) id=1af4:1041 ;;
  *) echo "rumpnictest: no such NIC $nic" >&2; exit 2 ;;
esac
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-rnic.XXXXXX")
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
    ip addr add "$ip/${mask:-24}" dev "$interface" && echo "rnic: $interface got $ip/${mask:-24}"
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
true # GATE-NICS
echo "rnic: gate \$(ls /dev/vfio | tr '\n' ' ')"
true # HOLD
/bin/rumpnic -v ${DRIVER_ARGS:-} > /tmp/rn.log 2>&1 &
i=0; while ! grep -q 'bridged to' /tmp/rn.log && [ \$i -lt 300 ] && kill -0 \$! 2>/dev/null; do usleep 100000; i=\$((i+1)); done
sed 's/^/rnic: /' /tmp/rn.log | grep -v '^rnic: *\$' | tail -n 40
grep -q 'bridged to' /tmp/rn.log || { echo t > /proc/sysrq-trigger; for t in /proc/[0-9]*/task/*; do echo "rnic: task \$t \$(cat \$t/comm) \$(cut -d' ' -f3 \$t/stat) \$(cat \$t/syscall 2>/dev/null)"; done 2>/dev/null | grep -i rump; dmesg | grep -i 'vt-d\|dmar\|fault\|iommu\|vfio' | tail -n 20 | sed 's/^/rnic: dmesg: /'; }   # (stuck: where its threads wait)
ifc=\$(sed -n 's/.* bridged to \([a-z0-9]*\).*/\1/p' /tmp/rn.log)
ip link set \$ifc up
udhcpc -i \$ifc -n -q -t 8 -s /bin/dhcp.sh 2>&1 | grep -v "^udhcpc: \(started\|broadcasting\|sending\|selecting\|lease\)"
ping -c 3 -W 2 10.0.2.2 | grep -q ' 0% packet loss' && echo "rnic: ping ok"
wget -q -O /tmp/b http://10.0.2.2:$port/blob && echo "rnic: fetched \$(md5sum < /tmp/b | cut -d' ' -f1)"
ip -o link | sed "s/^/rnic: link /"
grep "\$ifc:" /proc/net/dev | sed "s/^ */rnic: dev /"
sed "s/^/rnic: late: /" /tmp/rn.log | tail -n 15
echo RNIC-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh" "$work/dhcp.sh"
append="vfio-pci.ids=$id"
if [[ -n ${HOLD:-} ]]; then
  sed -i "s|^true # HOLD|for g in /dev/vfio/*; do [ \$g != /dev/vfio/vfio ] \&\& break; done; (exec 3<>\$g; echo \"rnic: holding \$g\"; sleep $HOLD) \& usleep 300000|" "$work/run.sh"
fi
if [[ -n ${BIND:-} ]]; then
  append=
  sed -i 's|^true # GATE-NICS|/bin/rainyday-gate-nics \| sed "s/^/rnic: /"|' "$work/run.sh"
fi
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/dhcp.sh=$work/dhcp.sh" "bin/rumpnic=$rn" \
  "bin/rainyday-gate-nics=$here/live/rainyday-gate-nics" >/dev/null
machine=(-machine q35)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host "${machine[@]}" -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -netdev user,id=n0 -device "${nic/#virtio/virtio-net-pci,disable-legacy=on},netdev=n0" -append "$append ${CMDLINE:-}" </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^rnic:' "$c"
ok=1
need() { grep -aq "$1" "$c" || { echo "rumpnictest: missing: $1"; ok=0; }; }
need '^rnic: rumpnic: [a-z]*0 (.*) bridged to eth0\(, as .*\)\?$'
need '^rnic: rumpnic: eth0 has [a-z]*0.s address 52:54:00:12:34:56$'   # (QEMU's default MAC: the card's, on the TAP)
need '^rnic: eth0 got 10\.0\.2\.'
need '^rnic: ping ok$'
need "^rnic: fetched $sum\$"
grep -aq '^RNIC-DONE' "$c" || { echo "rumpnictest: did not finish"; ok=0; }
if [[ $ok == 1 ]]; then echo "rumpnictest: PASS"; else echo "rumpnictest: FAIL"; exit 1; fi
