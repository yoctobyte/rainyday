#!/usr/bin/env bash
# Linux's DRM driver served to other processes: drivers/gpu's drmhost (the
# kernel side with Linux's bochs) takes QEMU's bochs-display through the
# device gate and serves /dev/dri/card0 (/dev/dri-host); user/kmstest, an
# ordinary Linux program, opens it, maps a dumb buffer of its own, sets a
# mode showing four bars (red, green, blue, white), flips with an event.
# QEMU's screendump must show the bars.
#   tools/drmtest.sh KERNEL.elf BUSYBOX [DRMHOST]
#   IOMMU=1   q35 with an Intel IOMMU
#   GPU=virtio  QEMU's virtio-gpu (modern only: 1af4:1050) and drmhost-virtio
#             (Linux's virtio-gpu on Linux's virtio core) instead of bochs
#   CMDLINE=...  more for the kernel's command line
#   KEEP=1    keep the work directory (the console, the screen dump)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 gt=${3:-$here/../drivers/gpu/build/drmhost$([[ ${GPU:-} == virtio ]] && echo -virtio)}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-drm.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "drmtest: kept $work" || rm -rf -- "$work"' EXIT
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
echo "gpu: gate $(ls /dev/vfio | tr '\n' ' ')"
GPU_VERBOSE=1 /bin/drmhost > /tmp/drmhost.log 2>&1 &
KMS_HOLD=8 /bin/kmstest
echo "gpu: exit $?"
FB_FILL=30a050 FB_HOLD=8 /bin/fbtest
kill %1 2>/dev/null
grep -a "^drmhost" /tmp/drmhost.log
tail -n 60 /tmp/drmhost.log | sed 's/^/dlog: /'     # (the whole log's end, for KEEP=1)
echo GPU-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
gcc -O2 -Wall -static -idirafter "$here/../include/uapi" -o "$work/kmstest" "$here/../user/kmstest.c" || exit 1
gcc -O2 -Wall -static -o "$work/fbtest" "$here/../user/fbtest.c" || exit 1
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/drmhost=$gt" "bin/kmstest=$work/kmstest" \
  "bin/fbtest=$work/fbtest" >/dev/null
machine=(-machine q35)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
mon=$work/mon
gpudev=bochs-display gpuids=1234:1111 gpudrv=bochs-drm
if [[ ${GPU:-} == virtio ]]; then
  # (with an IOMMU the device says so: VIRTIO_F_ACCESS_PLATFORM)
  gpudev=virtio-gpu-pci,disable-legacy=on${IOMMU:+,iommu_platform=on} gpuids=1af4:1050 gpudrv=virtio_gpu
fi
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host "${machine[@]}" -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -vga none -device "$gpudev" -monitor "unix:$mon,server,nowait" \
  -append "vfio-pci.ids=$gpuids ${CMDLINE:-}" </dev/null >/dev/null 2>&1 &
q=$!
# the picture up: dump the screen (while gputest holds it)
for _ in $(seq 1 1500); do
  grep -aq '^\(kms: shown\|gpu: exit\)' "$work/console" 2>/dev/null && break
  kill -0 $q 2>/dev/null || break
  sleep 0.1
done
if grep -aq '^kms: shown' "$work/console"; then
  sleep 1
  python3 -I - "$mon" "$work/screen.ppm" <<'EOF'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(5)
time.sleep(0.2); s.recv(4096)
s.sendall(("screendump %s\n" % sys.argv[2]).encode()); time.sleep(1); s.recv(4096)
EOF
fi
# then /dev/fb0, the driver's console buffer, painted by fbtest: shown
for _ in $(seq 1 300); do
  grep -aq '^\(fbtest: filled\|fbtest: FAIL\|GPU-DONE\)' "$work/console" 2>/dev/null && break
  kill -0 $q 2>/dev/null || break
  sleep 0.1
done
if grep -aq '^fbtest: filled' "$work/console"; then
  sleep 2                               # (drmhost shows a buffer in memory 25 times a second)
  python3 -I - "$mon" "$work/fb.ppm" <<'EOF'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(5)
time.sleep(0.2); s.recv(4096)
s.sendall(("screendump %s\n" % sys.argv[2]).encode()); time.sleep(1); s.recv(4096)
EOF
fi
wait $q
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^\(gpu\|kms\|fbtest\|drmhost\):' "$c"
ok=1
need() { grep -aq "$1" "$c" || { echo "drmtest: missing: $1"; ok=0; }; }
need "^kms: /dev/dri/card0: driver $gpudrv"
need '^kms: shown [0-9]*x[0-9]*$'
need '^kms: flipped'
need '^kms: prime: buffer 0 exported'
need '^kms: fences: an out-fence'
need '^kms: syncobj: its fd imported by another open'
need '^drmhost: object [0-9]*: its last descriptor closed, dropped'
need '^drmhost: buffer [0-9]*: its last descriptor closed, its export dropped'
need '^kms: ok$'
# the flip's event comes through the server's wakeup (DRM's selwakeup), not its once-a-second look
ms=$(grep -ao '^kms: flipped (event: frame [0-9]*, after [0-9]* ms' "$c" | grep -o '[0-9]* ms' | grep -o '[0-9]*')
[[ -n $ms && $ms -lt 100 ]] || { echo "drmtest: the flip's event took ${ms:-?} ms"; ok=0; }
grep -aq '^GPU-DONE' "$c" || { echo "drmtest: did not finish"; ok=0; }
need '^fbtest: ok (1280x800, 32 bits)'
if [[ -s $work/fb.ppm ]]; then
  px=$(python3 -I -c "
import sys
d = open(sys.argv[1], 'rb').read(); f = d.split(maxsplit=4); w, h = int(f[1]), int(f[2])
o = ((h // 3) * w + w // 3) * 3
print('%02x%02x%02x' % tuple(f[4][o:o + 3]))" "$work/fb.ppm")
  echo "drmtest: /dev/fb0 painted, the screen shows $px"
  [[ $px == 30a050 ]] || { echo "drmtest: /dev/fb0's picture not shown"; ok=0; }
else
  echo "drmtest: no screen dump of /dev/fb0"; ok=0
fi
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
  echo "drmtest: screen $bars"
  [[ $bars == *" ff0000 00ff00 0000ff ffffff" ]] || { echo "drmtest: the screen does not show the bars"; ok=0; }
else
  echo "drmtest: no screen dump"; ok=0
fi
if [[ $ok == 1 ]]; then echo "drmtest: PASS"; else echo "drmtest: FAIL"; exit 1; fi
