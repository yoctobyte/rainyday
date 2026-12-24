#!/usr/bin/env bash
# rainyday-gpu-driver on a machine of two display controllers (ticket 0174), in
# QEMU: its VGA (radeon's table takes it) and a virtio-gpu; only virtio's recipe
# is here, a stand-in that builds nothing real. Run as soon as gpud has written
# its first card: both cards told, the one whose source is here built, exit 0;
# with no source at all exit 1.
#   tools/gputwocardstest.sh KERNEL.elf BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: gputwocardstest.sh KERNEL BUSYBOX} bb=${2:?}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-gpu2.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/recipe"
echo stand-in > "$work/recipe/units"
cat > "$work/recipe/onsite.sh" <<'EOF'
mkdir -p "$2/sbin" && printf '#!/bin/sh\necho stand-in\n' > "$2/sbin/drmhost-virtio" && chmod 755 "$2/sbin/drmhost-virtio"
EOF
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run /usr/libexec/rainyday
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t tmpfs tmpfs /tmp
export PXX=/bin/busybox
rainyday-gpud -n | sed 's/^/g2: dry: /'
[ -e /run/gpu ] || echo "g2: dry: nothing written"
/usr/sbin/rainyday-gpud &
while [ ! -s /run/gpu/wanted ]; do usleep 20000; done
echo "g2: at first $(wc -l < /run/gpu/wanted) wanted"
rainyday-gpu-driver -y > /tmp/o; r=$?
sed 's/^/g2: /' /tmp/o
echo "g2: rc=$r"
[ -x /usr/libexec/rainyday/drmhost-virtio ] && echo "g2: virtio is there"
GPU_SRC=/tmp rainyday-gpu-driver -y > /dev/null; echo "g2: no source rc=$?"
echo G2-DONE
poweroff -f
EOF
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" \
  "usr/sbin/rainyday-gpu-driver=$here/live/rainyday-gpu-driver" "usr/sbin/rainyday-gpud=$here/live/rainyday-gpud" \
  "usr/share/rainyday/gpu/ids=$here/../drivers/gpu/pci-ids.txt" "iso/recipe/gpu-virtio=$work/recipe/" > /dev/null || exit 1
timeout "${TIMEOUT:-100}" qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -m 1G -machine q35 -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot -vga std \
  -device virtio-gpu-pci,disable-legacy=on < /dev/null > /dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
grep -a '^g2: \|^rainyday-gpud\|panic\|G2-DONE' "$work/out" | cut -c1-200
ok=1
need() { grep -aqE "$1" "$work/out" || { echo "gputwocardstest: missing: $1"; ok=0; }; }
need '^g2: dry: 0000:00:0[0-9a-f.]+ 1234:1111 drmhost-radeon'
need '^g2: dry: 0000:00:0[0-9a-f.]+ 1af4:1050 drmhost-virtio'
need '^g2: dry: nothing written'
need '^g2: Graphics card 1234:1111: .*radeon'
need '^g2: +Its source is not here'
need '^g2: Graphics card 1af4:1050: .*virtio'
need '^g2: drmhost-virtio built'
need '^g2: rc=0'
need '^g2: virtio is there'
need '^g2: no source rc=1'
need '^G2-DONE'
[[ $ok == 1 ]] && echo "gputwocardstest: ok"
[[ $ok == 1 ]]
