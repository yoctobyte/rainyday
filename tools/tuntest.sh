#!/usr/bin/env bash
# /dev/net/tun: a TAP and a TUN interface made by a process (user/tapecho,
# which plays the host behind each), on a machine with no network card.
# ping through each (also one full-size frame), the interfaces' type and
# counters in netlink and sysfs; a new MAC (ip link set X address); a rename (refused while up or to a name
# taken; lan%d: the lowest free), the address and sysfs following it;
# then the interfaces go when their process ends, and a new TAP gets the
# free name again.
#   tools/tuntest.sh KERNEL.elf BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-tun.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
${TAPCC:-gcc -O2 -Wall -static -o} "$work/tapecho" "$here/../user/tapecho.c" >/dev/null || exit 1
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
ip link set lo up
# start KIND PEER LOG: tapecho in the background, once its interface is there
start() {
  tapecho "$1" "$2" > "$3" 2>&1 &
  i=0; while ! grep -q ready "$3" && [ $i -lt 50 ]; do usleep 100000; i=$((i+1)); done
  sed 's/^/tun: /' "$3"
}
start tap 10.0.9.2 /tmp/tap.log; tap=$!
ip addr add 10.0.9.1/24 dev tap0 && ip link set tap0 up
ping -c 3 -W 2 10.0.9.2 | grep -q ' 0% packet loss' && echo "tun: ping tap ok"
ping -c 2 -W 2 -s 1472 10.0.9.2 | grep -q ' 0% packet loss' && echo "tun: ping tap 1500 ok"
kill -USR1 $tap; usleep 200000           # (tapecho: TUNSETCARRIER off)
echo "tun: carrier off: $(cat /sys/class/net/tap0/carrier) $(cat /sys/class/net/tap0/operstate) $(ip -o link show tap0 | grep -o 'NO-CARRIER')"
ping -c 1 -W 1 10.0.9.2 2>/dev/null | grep -q ' 1 packets received' || echo "tun: carrier off: ping gets nothing"
kill -USR1 $tap; usleep 200000
ping -c 2 -W 2 10.0.9.2 | grep -q ' 0% packet loss' && echo "tun: carrier on: $(cat /sys/class/net/tap0/carrier), ping ok"
start tun 10.0.10.2 /tmp/tun.log; tun=$!
ip addr add 10.0.10.1/24 dev tun0 && ip link set tun0 up
ping -c 3 -W 2 10.0.10.2 | grep -q ' 0% packet loss' && echo "tun: ping tun ok"
ip -o link | grep 'tap0\|tun0' | sed 's/^[0-9]*: /tun: link /'
echo "tun: sys tap0 type $(cat /sys/class/net/tap0/type) rx $(cat /sys/class/net/tap0/statistics/rx_packets) tx $(cat /sys/class/net/tap0/statistics/tx_packets)"
echo "tun: sys tun0 type $(cat /sys/class/net/tun0/type) rx $(cat /sys/class/net/tun0/statistics/rx_packets) tx $(cat /sys/class/net/tun0/statistics/tx_packets)"
ip link set tap0 name lan0 2>/dev/null && echo "tun: renamed while up" || echo "tun: rename while up refused"
ip link set tap0 down
ip link set tap0 name tun0 2>/dev/null && echo "tun: renamed to a name taken" || echo "tun: rename to tun0 refused"
ip link set tap0 name 'lan%d' && ip link set lan0 up
ping -c 2 -W 2 10.0.9.2 | grep -q ' 0% packet loss' && echo "tun: ping lan0 ok"
ip link set lan0 address 02:12:34:56:78:9a && ip -o link show lan0 | grep -q 'link/ether 02:12:34:56:78:9a' &&
  [ "$(cat /sys/class/net/lan0/address)" = 02:12:34:56:78:9a ] &&
  ping -c 2 -W 2 10.0.9.2 | grep -q ' 0% packet loss' && echo "tun: lan0 address set, ping ok"
ip link set lan0 address 01:00:5e:00:00:01 2>/dev/null && echo "tun: multicast address taken" || echo "tun: multicast address refused"
ip link set tun0 address 02:00:00:00:00:01 2>/dev/null && echo "tun: tun0 took an address" || echo "tun: tun0 address refused"
echo "tun: renamed links $(ip -o link | cut -d: -f2 | tr -d ' ' | tr '\n' ' ')sys $(ls /sys/class/net | sort | tr '\n' ' ')rx $(cat /sys/class/net/lan0/statistics/rx_packets)"
kill $tap $tun; wait $tap $tun 2>/dev/null
echo "tun: after links $(ip -o link | cut -d: -f2 | tr -d ' ' | tr '\n' ' ')sys $(ls /sys/class/net | tr '\n' ' ')"
start tap 10.0.9.2 /tmp/tap2.log
echo TUN-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/tapecho=$work/tapecho" >/dev/null
timeout 120 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 256M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot -nic none \
  </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^tun:' "$c"
ok=1
need() { grep -aq "$1" "$c" || { echo "tuntest: missing: $1"; ok=0; }; }
need '^tun: tapecho: tap0 ready$'
need '^tun: tapecho: tun0 ready$'
need '^tun: ping tap ok$'
need '^tun: ping tap 1500 ok$'
need '^tun: carrier off: 0 down NO-CARRIER$'
need '^tun: carrier off: ping gets nothing$'
need '^tun: carrier on: 1, ping ok$'
need '^tun: ping tun ok$'
need '^tun: link tap0: <BROADCAST,MULTICAST,UP,LOWER_UP>.* link/ether [0-9a-f][26ae]:'   # (a random local unicast MAC)
need '^tun: link tun0: <POINTOPOINT,MULTICAST,NOARP,UP,LOWER_UP>.* link/\(none\|\[65534\]\)'   # (ARPHRD_NONE: busybox has no name for it)
need '^tun: sys tap0 type 1 rx [1-9][0-9]* tx [1-9]'
need '^tun: sys tun0 type 65534 rx 3 tx 3$'
need '^tun: rename while up refused$'
need '^tun: rename to tun0 refused$'
need '^tun: ping lan0 ok$'
need '^tun: lan0 address set, ping ok$'
need '^tun: multicast address refused$'
need '^tun: tun0 address refused$'
need '^tun: renamed links lo lan0 tun0 sys lan0 lo tun0 rx [1-9]'
need '^tun: after links lo sys lo $'
need '^tun: tapecho: tap0 ready$'
grep -aq '^TUN-DONE' "$c" || { echo "tuntest: did not finish"; ok=0; }
if [[ $ok == 1 ]]; then echo "tuntest: PASS"; else echo "tuntest: FAIL"; exit 1; fi
