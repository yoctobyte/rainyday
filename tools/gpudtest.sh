#!/usr/bin/env bash
# rainyday-gpud (ticket 0065) in QEMU, booted through GRUB (an ISO: the
# firmware's framebuffer, as on a real machine) with QEMU's standard VGA,
# which Linux's bochs driver takes (drivers/gpu's drmhost). Three boots:
#   auto   gpud gates the card, drmhost serves it as card0 (as drv-gpu),
#          the kernel's console moves to the driver's buffer
#   safe   rainyday.graphics=safe: nothing gated, the firmware's screen
#   fail   the table names a driver that fails at once: the card given
#          back untouched, the console back on the firmware's screen
# Each boot's screen is dumped and must show text (lit pixels).
#   tools/gpudtest.sh KERNEL.elf BUSYBOX [DRMHOST]
#   KEEP=1  keep the work directory
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 dh=${3:-$here/../drivers/gpu/build/drmhost}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-gpud.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "gpudtest: kept $work" || rm -rf -- "$work"' EXIT
[[ -x $dh ]] || { echo "gpudtest: no $dh"; exit 1; }
# the table, as mklive makes it
"$dh" --ids 2>/dev/null | grep -E '^[0-9a-f]{4} [0-9a-f]{4} [0-9a-f]{4} [0-9a-f]{4} [0-9a-f]{6} [0-9a-f]{6} ' |
  awk '{ $7 = "drmhost-radeon"; print }' > "$work/ids"
grep -q '^1234 1111 ffff ffff' "$work/ids" || { echo "gpudtest: bochs not in drmhost's table"; exit 1; }
awk '{ $7 = "drmhost-broken"; print }' "$work/ids" > "$work/ids-broken"
printf '#!/bin/sh\necho "drmhost: no device: made to fail"\nexit 3\n' > "$work/broken"
chmod 755 "$work/broken"
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run /usr/share/rainyday/gpu
mount -t proc proc /proc
mount -t sysfs sys /sys
echo 'drv-gpu:x:152:152:display driver:/:/bin/false' >> /etc/passwd
echo 'drv-gpu:x:152:' >> /etc/group
case $(cat /proc/cmdline) in
  *gpudtest=fail*) cp /usr/share/rainyday/gpu/ids-broken /usr/share/rainyday/gpu/ids ;;
esac
GPUD_WAIT=30 /usr/sbin/rainyday-gpud
p=$(cat /run/gpu/*.pid 2>/dev/null)
[ -n "$p" ] && [ -d /proc/$p ] && echo "gpu: drmhost uid $(awk '/^Uid:/ { print $2 }' /proc/$p/status)"
echo "gpu: card0 $(ls /dev/dri 2>/dev/null | tr '\n' ' ')"
grep -a '^drmhost' /run/gpu/*.log 2>/dev/null | sed 's/^[^:]*:/gpu: log: /'
echo "gpu: fb0 $([ -e /dev/fb0 ] && cat /dev/fb0 > /dev/null 2>&1 && echo yes || echo no)"
i=0; while [ $i -lt 30 ]; do echo "gpu: a line of text on the console, $i"; i=$((i + 1)); done
echo GPU-SHOWN
sleep 4
echo GPU-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" \
  "usr/sbin/rainyday-gpud=$here/live/rainyday-gpud" "usr/libexec/rainyday/drmhost-radeon=$dh" \
  "usr/libexec/rainyday/drmhost-broken=$work/broken" \
  "usr/share/rainyday/gpu/ids=$work/ids" "usr/share/rainyday/gpu/ids-broken=$work/ids-broken" >/dev/null
ok=1
boot() {   # NAME CMDLINE
  local n=$1 out=$work/$1
  "$here/mkiso.sh" "$kernel" "$work/root.cpio" "$work/$n.iso" "$2" >/dev/null || { echo "gpudtest: no iso"; ok=0; return; }
  local mon=$work/$n.mon
  timeout 240 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 768M -cdrom "$work/$n.iso" \
    -serial "file:$out.console" -display none -no-reboot -vga std -monitor "unix:$mon,server,nowait" \
    </dev/null >/dev/null 2>&1 &
  local q=$!
  for _ in $(seq 1 2000); do
    grep -aq '^GPU-SHOWN' "$out.console" 2>/dev/null && break
    kill -0 $q 2>/dev/null || break
    sleep 0.1
  done
  if grep -aq '^GPU-SHOWN' "$out.console"; then
    sleep 1
    python3 -I - "$mon" "$out.ppm" <<'PY'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(5)
time.sleep(0.2); s.recv(4096)
s.sendall(("screendump %s\n" % sys.argv[2]).encode()); time.sleep(1); s.recv(4096)
PY
  fi
  wait $q
  tr -d '\r' < "$out.console" > "$out.out"
  echo "== $n"
  grep -a '^\(rainyday-gpud\|gpu: [cdflu]\)\|screen:\|vfio: .*\(kept\|given back\|ROM\)' "$out.out" | grep -v 'a line of text'
  lit=0
  [[ -s $out.ppm ]] && lit=$(python3 -I - "$out.ppm" <<'PY'
import sys
d = open(sys.argv[1], 'rb').read()
f = d.split(maxsplit=4)
w, h = int(f[1]), int(f[2]); px = f[4]
print(sum(1 for i in range(0, w * h * 3, 3) if px[i] | px[i + 1] | px[i + 2]))
PY
)
  echo "gpudtest: $n: $lit pixels lit"
  [[ $lit -gt 2000 ]] || { echo "gpudtest: $n: the screen shows nothing"; ok=0; }
  grep -aq '^GPU-DONE' "$out.out" || { echo "gpudtest: $n: did not finish"; ok=0; }
}
need() { grep -aq "$2" "$work/$1.out" || { echo "gpudtest: $1: missing: $2"; ok=0; }; }
none() { ! grep -aq "$2" "$work/$1.out" || { echo "gpudtest: $1: should not be there: $2"; ok=0; }; }

boot auto ""
need auto 'rainyday-gpud: 0000:00:01.0 (1234:1111): drmhost-radeon, as card0'
need auto 'rainyday-gpud: 0000:00:01.0: dri/card0 served as /dev/dri/card0'
need auto 'screen: on the display driver.s buffer'
need auto '^gpu: drmhost uid 152$'
need auto 'vfio: 0000:00:01.0: its ROM ([0-9]* KiB) from'      # (the VGA BIOS, through the gate's ROM region)
need auto '^gpu: card0 .*card0'

boot safe "rainyday.graphics=safe"
need safe 'rainyday-gpud: safe graphics'
none safe 'vfio: .* kept for a userland driver'
need safe '^gpu: fb0 yes'

boot fail "gpudtest=fail"
need fail 'rainyday-gpud: 0000:00:01.0: drmhost-broken ended (exit 3): the card given back'
need fail 'vfio: 0000:00:01.0 given back (no driver had it: as it was)'
need fail 'screen: back from the device gate'
need fail '^gpu: fb0 yes'

[[ $ok == 1 ]] && echo "gpudtest: PASS" || { echo "gpudtest: FAIL"; exit 1; }
