#!/usr/bin/env bash
# The link of a card, as Linux shows it: the cable pulled (QEMU's set_link
# off) and put back while the system runs. The card's driver says so
# (e1000: its link interrupt) and Rainyday shows it as the carrier, apart
# from whether the interface is up: /sys/class/net/eth0/carrier and
# operstate, ip link's LOWER_UP and NO-CARRIER; nothing is sent without
# it, and all works again once it is back.
#   tools/carriertest.sh KERNEL.elf BUSYBOX
#   NIC=e1000 (default) | e1000e | igb   MACHINE=q35 (default) | pc
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-carrier.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
ip link set eth0 down
cat /sys/class/net/eth0/carrier > /dev/null 2>&1 || echo "cr: no carrier while down (EINVAL)"
ip link set eth0 up
c() { cat /sys/class/net/eth0/carrier; }
# (autonegotiation takes a moment after boot, on Linux too: wait for it)
i=0; while [ "$(c)" != 1 ] && [ $i -lt 100 ]; do usleep 100000; i=$((i+1)); done
ping -c 1 -W 2 10.0.2.2 | grep -q ' 1 packets received' && echo "cr: plugged: carrier $(c), ping ok"
echo "cr: PULL"
i=0; while [ "$(c)" = 1 ] && [ $i -lt 300 ]; do usleep 100000; i=$((i+1)); done
echo "cr: pulled: carrier $(c), $(cat /sys/class/net/eth0/operstate)"
ip -o link show eth0 | grep -q 'NO-CARRIER' && echo "cr: pulled: ip link NO-CARRIER"
ip -o link show eth0 | grep -q '[<,]UP[,>]' && echo "cr: pulled: still UP (administratively)"
ping -c 1 -W 1 10.0.2.2 2>/dev/null | grep -q ' 1 packets received' || echo "cr: pulled: ping gets nothing"
echo "cr: PLUG"
i=0; while [ "$(c)" = 0 ] && [ $i -lt 300 ]; do usleep 100000; i=$((i+1)); done
ping -c 2 -W 2 10.0.2.2 | grep -q ' 2 packets received' && echo "cr: back: carrier $(c), $(cat /sys/class/net/eth0/operstate), ping ok"
echo CARRIER-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" >/dev/null
qmp=$work/qmp.sock
timeout 120 qemu-system-x86_64 -enable-kvm -cpu host -machine "${MACHINE:-q35}" -m 256M -kernel "$kernel" -append "ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -netdev user,id=n0 -device "${NIC:-e1000},netdev=n0,id=nic0" -qmp "unix:$qmp,server=on,wait=off" \
  </dev/null >/dev/null 2>&1 &
vm=$!
# the link pulled when the guest says PULL, put back when it says PLUG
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
def seen(text):
    try:
        return text in open(con, errors="replace").read()
    except OSError:
        return False
cmd({"execute": "qmp_capabilities"})
end = time.time() + 100
for word, up in (("cr: PULL", False), ("cr: PLUG", True)):
    while not seen(word) and time.time() < end:
        time.sleep(0.2)
    cmd({"execute": "set_link", "arguments": {"name": "nic0", "up": up}})
EOF
wait $vm
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^cr:' "$c" | grep -v 'PULL\|PLUG'
ok=1
need() { grep -aq "$1" "$c" || { echo "carriertest: missing: $1"; ok=0; }; }
need '^cr: no carrier while down (EINVAL)$'
need '^cr: plugged: carrier 1, ping ok$'
need '^cr: pulled: carrier 0, down$'
need '^cr: pulled: ip link NO-CARRIER$'
need '^cr: pulled: still UP (administratively)$'
need '^cr: pulled: ping gets nothing$'
need '^cr: back: carrier 1, up, ping ok$'
grep -aq '^CARRIER-DONE' "$c" || { echo "carriertest: did not finish"; ok=0; }
if [[ $ok == 1 ]]; then echo "carriertest: PASS"; else echo "carriertest: FAIL"; exit 1; fi
