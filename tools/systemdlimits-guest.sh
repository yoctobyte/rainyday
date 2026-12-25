#!/bin/bash
# Rainyday: what systemd enforces with cgroups (tickets 0070, 0208, 0204,
# 0206), run by root in a systemd distribution on Rainyday:
#   tools/sdrun.sh KERNEL.elf "echo $(gzip -9c tools/systemdlimits-guest.sh | base64 -w0) | base64 -d | gunzip > /tmp/s; bash /tmp/s"
# Each line "SL ok" or "SL FAIL", then SL-DONE. The network: QEMU's user one.
c() { local n=$1; shift; if "$@" > /tmp/o 2>&1; then echo "SL ok $n"; else echo "SL FAIL $n: $(tail -c 300 /tmp/o | tr '\n' '|')"; fi; }
r() { systemd-run --quiet --wait --collect "$@"; }
n() { ! "$@"; }
kmsg="dd if=/dev/kmsg bs=8192 count=1 of=/dev/null" gw="ping -c1 -W2 10.0.2.2"

cat > /tmp/hog <<'X'
a=x; while [ ${#a} -lt 300000000 ]; do a=$a$a; done
X
systemd-run --quiet --wait -p MemoryMax=40M -p MemorySwapMax=0 --unit=hog bash /tmp/hog
c "MemoryMax: oom-kill" test "$(systemctl show -P Result hog)" = oom-kill
systemctl reset-failed
systemd-run --quiet --unit=spin -p CPUQuota=20% sh -c 'while :; do :; done'; sleep 1
a=$(systemctl show -P CPUUsageNSec spin); sleep 5; b=$(systemctl show -P CPUUsageNSec spin); systemctl stop spin
c "CPUQuota 20%: $(( (b - a) / 50000000 ))%" test $(( (b - a) / 50000000 )) -le 25
r -p TasksMax=5 -p StandardError=file:/tmp/tm bash -c 'for i in 1 2 3 4 5 6 7 8; do sleep 2 & done'
c "TasksMax" grep -q 'Resource temporarily' /tmp/tm

c "kmsg read" r $kmsg
c "DevicePolicy=closed: no kmsg" n r -p DevicePolicy=closed $kmsg
c "... null is there" r -p DevicePolicy=closed sh -c ': > /dev/null'
c "DeviceAllow=/dev/kmsg r" r -p DevicePolicy=closed -p 'DeviceAllow=/dev/kmsg r' $kmsg
c "... no writing" r -p DevicePolicy=closed -p 'DeviceAllow=/dev/kmsg r' sh -c '! echo x > /dev/kmsg'
# (char-NAME is looked up in /proc/devices: a major served and not named there is a device refused)
c "every major in /sys/dev is in /proc/devices" sh -c 'cd /sys/dev; for t in char block; do ls $t | cut -d: -f1 | sort -u |
  while read m; do awk -v m=$m -v t=$t "/^Char/ { s = \"char\" } /^Block/ { s = \"block\" } s == t && \$1 == m { f = 1 } END { exit !f }" /proc/devices || echo $t $m; done; done > /tmp/m; cat /tmp/m; test ! -s /tmp/m'
mknod /dev/sl-drm c 226 99
c "DeviceAllow=char-drm (no such minor, and not refused)" r -p DevicePolicy=closed -p 'DeviceAllow=char-drm rw' \
  sh -c 'cat /dev/sl-drm 2>&1 | grep -v "not permitted"'
c "... another major: refused" r -p DevicePolicy=closed -p 'DeviceAllow=char-rtc rw' sh -c 'cat /dev/sl-drm 2>&1 | grep "not permitted"'
rm /dev/sl-drm

c "ping" r $gw
c "IPAddressDeny=any" n r -p IPAddressDeny=any $gw
c "... IPAddressAllow= its network" r -p IPAddressDeny=any -p IPAddressAllow=10.0.2.0/24 $gw
c "... another network" n r -p IPAddressDeny=any -p IPAddressAllow=10.0.3.0/24 $gw
c "... localhost, IPv6" r -p IPAddressDeny=any -p IPAddressAllow=localhost ping -c1 -W2 ::1
c "IPv6 denied" n r -p IPAddressDeny=any ping -c1 -W2 ::1
systemd-run --quiet --unit=acct -p IPAccounting=yes sh -c 'ping -c3 -i0.2 10.0.2.2; sleep 4'; sleep 2
c "IPAccounting: 3 packets each way" test "$(systemctl show acct -P IPIngressPackets) $(systemctl show acct -P IPEgressPackets)" = "3 3"

c "PrivateNetwork" n r -p PrivateNetwork=yes $gw
c "DynamicUser" r -p DynamicUser=yes sh -c 'test $(id -u) -gt 60000'
c "ProtectSystem=strict" r -p ProtectSystem=strict sh -c '! touch /etc/x'
c "a hardened unit" r -p ProtectKernelTunables=yes -p ProtectControlGroups=yes -p PrivateTmp=yes -p ProtectHome=yes \
  -p NoNewPrivileges=yes -p RestrictNamespaces=yes -p SystemCallFilter=@system-service -p MemoryDenyWriteExecute=yes \
  -p LockPersonality=yes -p RestrictRealtime=yes -p ProtectClock=yes -p ProtectProc=invisible -p RestrictSUIDSGID=yes true
echo SL-DONE
