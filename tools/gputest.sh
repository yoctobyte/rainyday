#!/usr/bin/env bash
# Linux's DRM driver for a display, as a process: drivers/gpu's gputest (the
# kernel side, FreeBSD's LinuxKPI and drm-kmod's DRM core, with Linux's
# bochs) takes QEMU's bochs-display through the device gate, sets a mode and
# shows four bars (red, green, blue, white). QEMU's screendump must show
# them: the driver programmed the card and the buffer reached the screen.
#   tools/gputest.sh KERNEL.elf BUSYBOX [GPUTEST]
#   IOMMU=1   q35 with an Intel IOMMU
#   CMDLINE=...  more for the kernel's command line
#   KEEP=1    keep the work directory (the console, the screen dump)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 gt=${3:-$here/../drivers/gpu/build/gputest}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-gpu.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "gputest: kept $work" || rm -rf -- "$work"' EXIT
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
echo "gpu: gate $(ls /dev/vfio | tr '\n' ' ')"
GPU_HOLD=8 /bin/gputest
echo "gpu: exit $?"
echo GPU-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/gputest=$gt" >/dev/null
machine=(-machine q35)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
mon=$work/mon
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host "${machine[@]}" -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -vga none -device bochs-display -monitor "unix:$mon,server,nowait" \
  -append "vfio-pci.ids=1234:1111 ${CMDLINE:-}" </dev/null >/dev/null 2>&1 &
q=$!
# the picture up: dump the screen (while gputest holds it)
for _ in $(seq 1 1500); do
  grep -aq '^gpu: \(shown\|exit\)' "$work/console" 2>/dev/null && break
  kill -0 $q 2>/dev/null || break
  sleep 0.1
done
if grep -aq '^gpu: shown' "$work/console"; then
  sleep 1
  python3 -I - "$mon" "$work/screen.ppm" <<'EOF'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(5)
time.sleep(0.2); s.recv(4096)
s.sendall(("screendump %s\n" % sys.argv[2]).encode()); time.sleep(1); s.recv(4096)
EOF
fi
wait $q
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^gpu:' "$c"
ok=1
need() { grep -aq "$1" "$c" || { echo "gputest: missing: $1"; ok=0; }; }
need '^gpu: driver bochs-drm'
need '^gpu: shown [0-9]*x[0-9]*$'
need '^gpu: done$'
grep -aq '^GPU-DONE' "$c" || { echo "gputest: did not finish"; ok=0; }
# the bars: sampled across the middle row of the dump
if [[ -s $work/screen.ppm ]]; then
  bars=$(python3 -I - "$work/screen.ppm" <<'EOF'
import sys
d = open(sys.argv[1], 'rb').read()
f = d.split(maxsplit=4)        # P6 W H MAX data
w, h, data = int(f[1]), int(f[2]), f[4]
y = h // 2
out = []
for i in range(4):
    x = w * (2 * i + 1) // 8
    o = (y * w + x) * 3
    out.append('%02x%02x%02x' % tuple(data[o:o + 3]))
print('%dx%d %s' % (w, h, ' '.join(out)))
EOF
)
  echo "gputest: screen $bars"
  [[ $bars == *" ff0000 00ff00 0000ff ffffff" ]] || { echo "gputest: the screen does not show the bars"; ok=0; }
else
  echo "gputest: no screen dump"; ok=0
fi
if [[ $ok == 1 ]]; then echo "gputest: PASS"; else echo "gputest: FAIL"; exit 1; fi
