#!/usr/bin/env bash
# rainyday-gpud (ticket 0065) in QEMU, booted through GRUB (an ISO: the
# firmware's framebuffer, as on a real machine) with QEMU's standard VGA,
# which Linux's bochs driver takes (drivers/gpu's drmhost). Six boots:
#   auto   gpud gates the card, drmhost serves it as card0 (as drv-gpu),
#          the kernel's console moves to the driver's buffer
#   safe   rainyday.graphics=safe: nothing gated, the firmware's screen
#   fail   the table names a driver that fails at once: the card given
#          back untouched, the console back on the firmware's screen
#   held   a driver ends leaving a child that maps the card: the card stays
#          held, gpud names the child, and gives it back when it exits (0053)
#   late   the driver is not there at boot (0174): the firmware's screen, the
#          card in /run/gpu/wanted; put in place, gpud takes the card
#   fw     the driver lacks two firmware files, one after the other: the card
#          waits, rainyday-gpu-firmware asks and fetches them (from a server
#          in the guest), a wrong file is refused, and gpud takes the card
# The table is drivers/gpu/pci-ids.txt, and DRMHOST's own must be in it.
# Each boot's screen is dumped and must show text (lit pixels).
#   tools/gpudtest.sh KERNEL.elf BUSYBOX [DRMHOST]
#   KEEP=1  keep the work directory
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 dh=${3:-$here/../drivers/gpu/build/drmhost}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-gpud.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "gpudtest: kept $work" || rm -rf -- "$work"' EXIT
[[ -x $dh ]] || { echo "gpudtest: no $dh"; exit 1; }
# the table, as mklive has it
cp "$here/../drivers/gpu/pci-ids.txt" "$work/ids"
"$dh" --ids 2>/dev/null | grep -E '^([0-9a-f]{4} ){4}([0-9a-f]{6} ){2}' | awk '{ $7 = "drmhost-radeon"; print }' > "$work/own"
grep ' drmhost-radeon$' "$work/ids" | cmp -s - "$work/own" || { echo "gpudtest: pci-ids.txt is not this drmhost's table (drivers/gpu/mkids.sh)"; exit 1; }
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
  *gpudtest=held*) cp /usr/share/rainyday/gpu/ids-holder /usr/share/rainyday/gpu/ids ;;
esac
case $(cat /proc/cmdline) in
  *gpudtest=held*)
    # the driver gone, its child still mapping the card: held (gpud says by
    # whom) until the child lets go (0053)
    GPUD_WAIT=30 /usr/sbin/rainyday-gpud
    sleep 2
    echo "gpu: held $(grep -c 'card held by pid' /run/gpu/gpud.log) $(grep -c 'card given back' /run/gpu/gpud.log)"
    i=0; while [ $i -lt 30 ] && ! grep -q 'card given back' /run/gpu/gpud.log; do sleep 1; i=$((i + 1)); done   # (whole seconds: busybox's sleep)
    echo "gpu: let go $(grep -c 'card given back' /run/gpu/gpud.log)" ;;
  *gpudtest=late*)
    b=/usr/libexec/rainyday; mv $b/drmhost-radeon /root-dh
    GPUD_WAIT=30 /usr/sbin/rainyday-gpud &
    i=0; while [ $i -lt 20 ] && [ ! -s /run/gpu/wanted ]; do sleep 1; i=$((i + 1)); done
    echo "gpu: wanted $(cat /run/gpu/wanted)"
    echo "gpu: late, before: $(ls /dev/dri 2>/dev/null | wc -w) cards"
    cp /root-dh $b/.new && mv $b/.new $b/drmhost-radeon
    wait $!; echo "gpu: late, wanted $(wc -l < /run/gpu/wanted)" ;;
  *gpudtest=fw*)
    b=/usr/libexec/rainyday; mv $b/drmhost-radeon /root-dh; cp /usr/share/fwdriver $b/drmhost-radeon
    ifconfig lo 127.0.0.1 up; httpd -p 127.0.0.1:80 -h /usr/share/fw
    export FW_URL=http://127.0.0.1 FW_TABLE=/usr/share/fw/table
    GPUD_WAIT=30 /usr/sbin/rainyday-gpud &
    i=0; while [ $i -lt 20 ] && [ ! -s /run/gpu/firmware-wanted ]; do sleep 1; i=$((i + 1)); done
    echo "gpu: fw: wanted $(cat /run/gpu/firmware-wanted)"
    echo no | rainyday-gpu-firmware | sed 's/^/gpu: fw: no: /'
    echo "gpu: fw: after a no: $(ls /lib/firmware/radeon 2>/dev/null | wc -w) files"
    mv /usr/share/fw/radeon/test_me.bin /me; echo other > /usr/share/fw/radeon/test_me.bin
    echo yes | rainyday-gpu-firmware | sed 's/^/gpu: fw: bad: /'
    mv /me /usr/share/fw/radeon/test_me.bin
    echo yes | rainyday-gpu-firmware > /fw.out; echo "gpu: fw: fetched, exit $?"; sed 's/^/gpu: fw: /' /fw.out
    wait
    echo "gpu: fw: $(ls /lib/firmware/radeon | tr '\n' ' ')" ;;
  *) GPUD_WAIT=30 /usr/sbin/rainyday-gpud ;;
esac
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
# a driver that maps the card's BAR 0, says it serves it, and exits leaving
# a child that keeps the mapping 12 s
awk '{ $7 = "drmhost-holder"; print }' "$work/ids" > "$work/ids-holder"
cat > "$work/holder.c" <<'EOF2'
#include <fcntl.h>
#include <linux/vfio.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
int main(void)
{
    int c = open("/dev/vfio/vfio", O_RDWR), g = open(getenv("GPU_VFIO_GROUP"), O_RDWR);
    if (c < 0 || g < 0 || ioctl(g, VFIO_GROUP_SET_CONTAINER, &c) < 0 || ioctl(c, VFIO_SET_IOMMU, VFIO_NOIOMMU_IOMMU) < 0)
        return printf("drmhost: no device\n"), 3;
    int d = ioctl(g, VFIO_GROUP_GET_DEVICE_FD, "0000:00:01.0");
    struct vfio_region_info b0 = { .argsz = sizeof b0, .index = 0 };
    void *m = d < 0 || ioctl(d, VFIO_DEVICE_GET_REGION_INFO, &b0) < 0 ? MAP_FAILED
            : mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, d, (off_t)b0.offset);
    if (m == MAP_FAILED)
        return printf("drmhost: no mapping\n"), 3;
    printf("drmhost: dri/card0 served as /dev/dri/card0\n");
    fflush(stdout);
    if (fork() == 0) {                  /* (the mapping, held: the descriptors closed) */
        close(d), close(g), close(c);
        sleep(12);
        _exit(0);
    }
    sleep(1);
    return 5;
}
EOF2
gcc -O2 -static -I "$here/../include/uapi" -o "$work/holder" "$work/holder.c" || { echo "gpudtest: no holder"; exit 1; }
# a driver that needs test_pfp.bin, then other_1_0_x.bin, and then is the real one
cat > "$work/fwdriver" <<'EOF3'
#!/bin/sh
for f in radeon/test_pfp.bin radeon/other_1_0_x.bin; do
  [ -s /lib/firmware/$f ] || { echo "drmhost: firmware missing: $f"; echo "drmhost: no device: no firmware"; exit 4; }
done
exec /root-dh
EOF3
chmod 755 "$work/fwdriver"
mkdir -p "$work/fw/radeon"
echo "a licence for a test" > "$work/fw/LICENSE.test"
for f in test_pfp test_me other_1_0_x other_1_1_x; do head -c 3000 /dev/urandom > "$work/fw/radeon/$f.bin"; done
{ echo "tag test"; echo "LICENSE.test $(git hash-object "$work/fw/LICENSE.test") -"
  for f in test_me test_pfp other_1_0_x other_1_1_x; do echo "radeon/$f.bin $(git hash-object "$work/fw/radeon/$f.bin") LICENSE.test"; done; } > "$work/fw/table"
fwfiles=(); for f in table LICENSE.test radeon/{test_pfp,test_me,other_1_0_x,other_1_1_x}.bin; do fwfiles+=("usr/share/fw/$f=$work/fw/$f"); done
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" \
  "usr/sbin/rainyday-gpud=$here/live/rainyday-gpud" "usr/libexec/rainyday/drmhost-radeon=$dh" \
  "usr/libexec/rainyday/drmhost-broken=$work/broken" "usr/share/fwdriver=$work/fwdriver" "${fwfiles[@]}" \
  "usr/sbin/rainyday-gpu-firmware=$here/live/rainyday-gpu-firmware" \
  "usr/share/rainyday/gpu/ids=$work/ids" "usr/share/rainyday/gpu/ids-broken=$work/ids-broken" \
  "usr/libexec/rainyday/drmhost-holder=$work/holder" "usr/share/rainyday/gpu/ids-holder=$work/ids-holder" >/dev/null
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
need fail 'rainyday-gpud: 0000:00:01.0: drmhost-broken ended (exit 3)'
need fail 'rainyday-gpud: 0000:00:01.0: the card given back'
need fail 'vfio: 0000:00:01.0 given back (no driver had it: as it was)'
need fail 'screen: back from the device gate'
need fail '^gpu: fb0 yes'

boot held "gpudtest=held"
need held 'rainyday-gpud: 0000:00:01.0: drmhost-holder ended (exit 5)'
need held 'rainyday-gpud: 0000:00:01.0: card held by pid [0-9]* (drmhost-holder)'
need held '^gpu: held 1 0$'
need held '^gpu: let go 1$'
need held 'screen: back from the device gate'

boot fw "gpudtest=fw"
need fw '^gpu: fw: wanted 0000:00:01.0 1234:1111 drmhost-radeon radeon/test_pfp.bin'
need fw '^gpu: fw: no: Why you are asked: firmware is a program'
need fw '^gpu: fw: no: .*not fetched'
need fw '^gpu: fw: after a no: 0 files'
need fw '^gpu: fw: bad: .*test_me.bin: not the file the table describes'
need fw '^gpu: fw: fetched, exit 0'
need fw '^gpu: fw: other_1_0_x.bin test_me.bin test_pfp.bin $'    # (not other_1_1_x: another chip)
need fw 'rainyday-gpud: 0000:00:01.0: dri/card0 served as /dev/dri/card0'
need fw '^gpu: card0 .*card0'

boot late "gpudtest=late"
need late 'rainyday-gpud: 0000:00:01.0 (1234:1111): drmhost-radeon is not here (yet)'
need late '^gpu: wanted 0000:00:01.0 1234:1111 drmhost-radeon'
need late '^gpu: late, before: 0 cards'
need late 'rainyday-gpud: 0000:00:01.0: dri/card0 served as /dev/dri/card0'
need late '^gpu: late, wanted 0'
need late 'screen: on the display driver.s buffer'
need late '^gpu: card0 .*card0'

[[ $ok == 1 ]] && echo "gpudtest: PASS" || { echo "gpudtest: FAIL"; exit 1; }
