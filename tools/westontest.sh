#!/usr/bin/env bash
# A Wayland desktop on Rainyday (ticket 0064, step 4): Alpine's own Weston
# (the DRM backend, the pixman renderer), seatd and eudev, unchanged, on
# /dev/dri/card0 served by drivers/gpu's drmhost (Linux's bochs through the
# device gate, QEMU's bochs-display). Boots Alpine's graphics root from
# disk (tools/gfxroot.sh builds it), lists the card with libdrm's modetest,
# starts udevd (its coldplug through sysfs and the uevent socket), seatd,
# then Weston; QEMU's screendump must show its desktop (a picture, not one
# colour, not the console). Then kmscube (GBM and EGL: Mesa's software
# rasteriser on a card with no 3D) draws 120 frames, page flips on
# the legacy interface.
#   tools/westontest.sh KERNEL.elf [DRMHOST]
#   GFXROOT=dir   the root (default ~/.cache/rainyday-gfx/root)
#   KEEP=1        keep the work directory (console, logs, the screen dumps)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") host=${2:-$here/../drivers/gpu/build/drmhost}
root=${GFXROOT:-$HOME/.cache/rainyday-gfx/root}
[[ -d $root/usr/bin && -x $root/usr/bin/weston ]] || { echo "westontest: no graphics root at $root (tools/gfxroot.sh)"; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-weston.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "westontest: kept $work" || rm -rf -- "$work"' EXIT
tree=$work/tree
cp -a "$root" "$tree"
install -m 755 "$host" "$tree/bin/drmhost"
echo "${GPU_VERBOSE:-1}" > "$tree/etc/gpu_verbose"
echo "DRMLOG=${DRMLOG:-5}" > "$tree/etc/drmlog"
cat > "$tree/sbin/gfxinit" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t tmpfs tmp /tmp
mount -t tmpfs run /run
mkdir -p /run/xdg && chmod 700 /run/xdg
export XDG_RUNTIME_DIR=/run/xdg
echo "gfx: first boot's triggers"
fc-cache -f >/dev/null 2>&1; glib-compile-schemas /usr/share/glib-2.0/schemas >/dev/null 2>&1
echo "gfx: gate $(ls /dev/vfio | tr '\n' ' ')"
GPU_VERBOSE=$(cat /etc/gpu_verbose) /bin/drmhost > /tmp/drmhost.log 2>&1 &
i=0; while [ ! -e /dev/dri/card0 ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
ls -l /dev/dri
modetest -c 2>&1 | head -8 | sed 's/^/modetest: /'
udevd --daemon 2>&1 | sed 's/^/udevd: /'
udevadm trigger --action=add 2>&1 | head -3
udevadm settle -t 10; echo "gfx: udev settled ($?)"
udevadm info /dev/dri/card0 2>&1 | grep -E 'DEVNAME|ID_PATH|TAGS' | sed 's/^/udev: /'
seatd -g video > /tmp/seatd.log 2>&1 &
sleep 1
export LIBSEAT_BACKEND=seatd
weston --backend=drm --renderer=pixman --continue-without-input --log=/tmp/weston.log &
w=$!
i=0; while ! grep -q 'launching\|Output .* enabled\|Loading module' /tmp/weston.log 2>/dev/null && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
sleep 6
if kill -0 $w 2>/dev/null; then echo "gfx: weston up"; else echo "gfx: weston gone"; fi
echo "gfx: screen please"
i=0; while [ ! -e /tmp/dumped ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
sleep 3
kill $w 2>/dev/null; sleep 1
sed 's/^/weston: /' /tmp/weston.log | tail -40
for m in ""; do                  # (legacy page flips: its atomic mode, -A, wants EGL's native fences, which llvmpipe has not)
  echo "gfx: kmscube starts at $(cut -d' ' -f1 /proc/uptime)"
  sleep 40 | kmscube $m -c 120 > /tmp/kmscube.log 2>&1 &     # (its stdin quiet: it quits when stdin is readable)
  k=$!; i=0
  while kill -0 $k 2>/dev/null && [ $i -lt 300 ]; do sleep 0.1; i=$((i + 1)); done
  if kill -0 $k 2>/dev/null; then       # (stuck: where each task waits, for the log)
    echo "gfx: kmscube stuck"; echo t > /proc/sysrq-trigger; sleep 1; kill -9 $k
  fi
  wait $k; echo "gfx: kmscube $m exit $? at $(cut -d' ' -f1 /proc/uptime)"
  grep -v extensions /tmp/kmscube.log | grep -v '^ \|^=\|^OpenGL' | tail -4 | sed 's/^/kmscube: /'
done
. /etc/drmlog; grep -a '^drmhost' /tmp/drmhost.log | tail -$DRMLOG
echo GFX-DONE
poweroff -f
EOF
chmod 755 "$tree/sbin/gfxinit"
size=$(( $(du -sm "$tree" | cut -f1) + 128 ))
mke2fs -q -t ext2 -O ^dir_index -d "$tree" "$work/disk.img" "${size}M"
(cd "$tree" && find . -mindepth 1 | sed 's|^\.||') |
  awk '{ printf "sif \"%s\" uid 0\nsif \"%s\" gid 0\n", $0, $0 }' > "$work/chown.dbg"
printf 'sif / uid 0\nsif / gid 0\n' >> "$work/chown.dbg"
debugfs -w -f "$work/chown.dbg" "$work/disk.img" > /dev/null 2>&1
rm -rf -- "$tree"
mon=$work/mon
timeout 300 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 1G -smp 2 -kernel "$kernel" \
  -drive file="$work/disk.img",format=raw,if=virtio -serial "file:$work/console" -display none -no-reboot \
  -vga none -device bochs-display -monitor "unix:$mon,server,nowait" -nic none \
  -append "root=/dev/vda init=/sbin/gfxinit vfio-pci.ids=1234:1111 ${CMDLINE:-}" </dev/null >/dev/null 2>&1 &
q=$!
for _ in $(seq 1 1800); do
  grep -aq '^gfx: screen please\|^GFX-DONE' "$work/console" 2>/dev/null && break
  kill -0 $q 2>/dev/null || break
  sleep 0.1
done
if grep -aq '^gfx: screen please' "$work/console"; then
  python3 -I - "$mon" "$work/screen.ppm" <<'EOP'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(5)
time.sleep(0.2); s.recv(4096)
s.sendall(("screendump %s\n" % sys.argv[2]).encode()); time.sleep(1); s.recv(4096)
EOP
  # (the guest goes on once the dump is taken: a file it cannot see; it waits 10 s at most)
fi
wait $q
tr -d '\r' < "$work/console" > "$work/out"
grep -a '^\(gfx\|modetest\|udev\|udevd\|weston\|kmscube\|drmhost\):\|panic\|trap' "$work/out" | head -120
ok=1
grep -aq '^gfx: weston up' "$work/out" || { echo "westontest: weston did not stay up"; ok=0; }
grep -aq 'abnormal' "$work/out" && { echo "westontest: weston's repaint timing off (the flip times' clock)"; ok=0; }
grep -aE '^kmscube: Rendered (1[01][0-9]|120) frames' "$work/out" | grep -qv ' 0 frames' || { echo "westontest: kmscube did not draw its frames"; ok=0; }
colours=$(python3 -I - "$work/screen.ppm" <<'EOP' 2>/dev/null
import sys
d = open(sys.argv[1], 'rb').read()
parts = d.split(b'\n', 3)                      # P6, w h, 255, pixels
w, h = map(int, parts[1].split()); px = parts[3]
seen = set()
for i in range(0, len(px) - 2, 3 * 97):
    seen.add(px[i:i + 3])
print(len(seen), w, h)
EOP
)
echo "westontest: screen: ${colours:-none} (colours seen, width, height)"
[[ -n $colours && ${colours%% *} -ge 8 ]] || { echo "westontest: no desktop on the screen"; ok=0; }
(( ok )) && echo "westontest: ok" || { echo "westontest: FAIL"; exit 1; }
