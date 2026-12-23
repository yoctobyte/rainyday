#!/usr/bin/env bash
# A display driver built on the machine and then used (ticket 0174), in QEMU with
# its virtio-gpu behind an IOMMU: the guest has busybox, pxx, a recipe of pxx's
# tools/nodisx/gpu (record.sh made it: the compile list and exactly the source it
# opens) and rainyday-gpud with drivers/gpu/pci-ids.txt, but no driver. gpud leaves
# the card and says which it wants; rainyday-gpu-driver says why it asks, builds
# nothing after a no, and after a yes the recipe builds drmhost-virtio with pxx
# alone; put in place, gpud takes the card, and kmstest draws on it.
#   tools/gpuonsitetest.sh KERNEL.elf BUSYBOX RECIPES PXX-DIR
# RECIPES: NODISX_WORK, with recipe/gpu-virtio/ and dl/gpu-virtio-src.tar.xz.
# PXX-DIR: pxx's compiler/ and lib/ (default ~/pxx-frozen/latest).
#   SMP=4  JOBS=N (default: rainyday-gpu-driver's choice)  KEEP=1  the work directory kept   OUT=FILE  the console's log
# Slow: pxx takes about 6 s of CPU for each of the 208 compiles (TIMEOUT=2400).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: gpuonsitetest.sh KERNEL BUSYBOX RECIPES [PXX-DIR]} bb=${2:?} rec=${3:?} pxx=${4:-$HOME/pxx-frozen/latest}
[[ -f $rec/recipe/gpu-virtio/units && -f $rec/dl/gpu-virtio-src.tar.xz ]] || { echo "gpuonsitetest: no gpu-virtio recipe in $rec"; exit 1; }
[[ -x $pxx/compiler/pascal26 ]] || { echo "gpuonsitetest: no pxx in $pxx"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-gpuos.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "gpuonsitetest: kept $work" || rm -rf -- "$work"' EXIT
gcc -O2 -Wall -static -idirafter "$here/../include/uapi" -o "$work/kmstest" "$here/../user/kmstest.c" || exit 1
cat > "$work/run.sh" <<EOF
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run /usr/libexec/rainyday
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t tmpfs tmpfs /tmp
echo 'drv-gpu:x:152:152:display driver:/:/bin/false' >> /etc/passwd
echo 'drv-gpu:x:152:' >> /etc/group
/usr/sbin/rainyday-gpud &
g=\$!
i=0; while [ \$i -lt 20 ] && [ ! -s /run/gpu/wanted ]; do sleep 1; i=\$((i + 1)); done
echo "gos: wanted \$(cat /run/gpu/wanted)"
which gcc cc ld make python3 bash && echo "gos: a build tool is here"
s=\$(date +%s)
b=/usr/libexec/rainyday
echo no | rainyday-gpu-driver | sed 's/^/gos: no: /'
[ -e \$b/drmhost-virtio ] || echo "gos: nothing built after a no"
echo yes | JOBS=${JOBS:-} rainyday-gpu-driver > /tmp/drv.out; r=\$?
sed 's/^/gos: yes: /' /tmp/drv.out
echo "gos: built rc=\$r in \$((\$(date +%s) - s)) s"
[ \$r = 0 ] || { echo GOS-DONE; poweroff -f; }
wait \$g
echo "gos: \$(ls -l \$b/drmhost-virtio)"
echo "gos: cards \$(ls /dev/dri | tr '\n' ' ')"
echo "gos: uid \$(awk '/^Uid:/ { print \$2 }' /proc/\$(cat /run/gpu/*.pid)/status)"
/bin/kmstest
echo "gos: kmstest rc=\$?"
grep -a '^drmhost' /run/gpu/*.log
echo GOS-DONE
poweroff -f
EOF
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/kmstest=$work/kmstest" \
  "usr/sbin/rainyday-gpu-driver=$here/live/rainyday-gpu-driver" "usr/sbin/rainyday-gpud=$here/live/rainyday-gpud" "usr/share/rainyday/gpu/ids=$here/../drivers/gpu/pci-ids.txt" \
  "iso/recipe/gpu-virtio=$rec/recipe/gpu-virtio/" "iso/dl/gpu-virtio-src.tar.xz=$rec/dl/gpu-virtio-src.tar.xz" \
  "iso/pxx/compiler=$pxx/compiler/" "iso/pxx/lib=$pxx/lib/" > /dev/null || exit 1
timeout "${TIMEOUT:-2400}" qemu-system-x86_64 -enable-kvm -cpu host -smp "${SMP:-4}" -m "${MEM:-4G}" \
  -machine q35,kernel-irqchip=split -device intel-iommu,intremap=on -kernel "$kernel" -initrd "$work/root.cpio" \
  -serial "file:$work/console" -display none -no-reboot -vga none \
  -device virtio-gpu-pci,disable-legacy=on,iommu_platform=on < /dev/null > /dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
[[ -n ${OUT:-} ]] && cp "$work/out" "$OUT"
grep -a '^gos: \|^rainyday-gpud\|^onsite\|^kms\|^drmhost\|panic' "$work/out" | cut -c1-200 | tail -60
ok=1
need() { grep -aqE "$1" "$work/out" || { echo "gpuonsitetest: missing: $1"; ok=0; }; }
need '^gos: wanted 0000:[0-9a-f:.]+ 1af4:1050 drmhost-virtio'
need '^gos: no: Why you are asked: this driver is GPL-2.0'
need '^gos: no: .*not built'
need '^gos: nothing built after a no'
need '^gos: built rc=0'
need '^rainyday-gpud: .* served as /dev/dri/card0'
need '^gos: uid 152'
need '^gos: kmstest rc=0'
need '^GOS-DONE'
grep -aq '^gos: a build tool' "$work/out" && { echo "gpuonsitetest: a build tool in the guest"; ok=0; }
[[ $ok == 1 ]] && echo "gpuonsitetest: PASS" || { echo "gpuonsitetest: FAIL"; exit 1; }
