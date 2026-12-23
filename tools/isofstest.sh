#!/usr/bin/env bash
# tools/isofstest.sh [KERNEL.elf]: drivers/isofs, the ISO 9660 reader (ticket
# 0173). Here first: images made by xorriso (Rock Ridge and Joliet; Joliet
# alone; neither; a file over 4 GB) read whole by isofs -t, each file's
# CRC-32 against the tree's. Then with KERNEL in QEMU: the Rock Ridge image as
# a virtio disk found by its label, mounted and compared (sums, links, modes,
# 3000 files in one directory, a tree 12 deep), refused writes, the process
# confined, gone after umount; the Joliet one from a file; the big one's end.
#   MEDIA=sr0  the disc in a SATA CD drive (/dev/sr0); MEDIA=usb: on a USB stick,
#              which drivers/build/usbhid (USBHID=...) serves as /dev/nbd0
#   ISOFS=...  the program (default drivers/build/isofs; build-pxx/isofs: pxx's)
#   BUSYBOX=... static, for the guest    BIG=0  without the 4 GB file (needs
#   10 GB under TMPDIR, sparse)    KEEP=1
# Needs xorriso, python3. Prints "isofstest: PASS" or what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
isofs=$(realpath "${ISOFS:-$here/../drivers/build/isofs}")
[[ -x $isofs ]] || { echo "isofstest: no $isofs (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-isofs.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || { chmod -R u+rwX "$work"; rm -rf -- "${work:?}"; }' EXIT
fail=0
bad() { echo "isofstest: $*"; fail=1; }
t=$work/tree
mkdir -p "$t/sub/deeper" "$t/many" "$t/d1/d2/d3/d4/d5/d6/d7/d8/d9/d10/d11/d12"
echo "from the host" > "$t/hello.txt"
echo deep > "$t/sub/deeper/deep.txt"
echo bottom > "$t/d1/d2/d3/d4/d5/d6/d7/d8/d9/d10/d11/d12/bottom.txt"
echo spaced > "$t/A long name with spaces.txt"
echo unicode > "$t/päivää ünïcode €.txt"
: > "$t/empty"
head -c 3000000 /dev/urandom > "$t/big.bin"
head -c 2048 /dev/urandom > "$t/one-sector"
for ((i = 0; i < 3000; i++)); do echo $i > "$t/many/file-number-$i.txt"; done
cp -a "$t" "$work/rr"
long=$(printf 'n%.0s' {1..240})
echo long > "$work/rr/$long"
echo '#!/bin/sh' > "$work/rr/run.sh"; chmod 4751 "$work/rr/run.sh"
ln -s hello.txt "$work/rr/link"
ln -s "../sub/./$(printf 'x%.0s' {1..200})/$(printf 'y%.0s' {1..250})/end" "$work/rr/longlink"
ln -s /sub/deeper "$work/rr/abs"
mk() { xorriso -as mkisofs -quiet "$@" 2>/dev/null || { echo "isofstest: xorriso failed: $*"; exit 1; }; }
mk -R -J -joliet-long -V "RD RR" -o "$work/rr.iso" "$work/rr"
mk --norock -J -joliet-long -V RDJ -o "$work/j.iso" "$t"
mkdir -p "$work/p/SUB"; echo plain > "$work/p/HELLO.TXT"; echo noext > "$work/p/SUB/README"
mk --norock -V RDP -o "$work/p.iso" "$work/p"
# what isofs -t prints, from the tree itself (LOWER: as names without extensions come)
cat > "$work/sums.py" <<'EOF'
import os, sys, zlib
top, lower = sys.argv[1], len(sys.argv) > 2
for d, ds, fs in os.walk(top):
    for f in fs + [x for x in ds if os.path.islink(os.path.join(d, x))]:
        p = os.path.join(d, f); r = os.path.relpath(p, top)
        r = r.lower() if lower else r
        if os.path.islink(p): print("link", r, os.readlink(p)); continue
        c = 0
        with open(p, "rb") as h:
            while (b := h.read(1 << 20)): c = zlib.crc32(b, c)
        print("%08x %d %s" % (c, os.path.getsize(p), r))
EOF
compare() { # NAME IMAGE TREE [OPTS...] (LOWER=1)
  local n=$1 i=$2 tr=$3; shift 3
  python3 "$work/sums.py" "$tr" ${LOWER:+lower} | LC_ALL=C sort > "$work/$n.want"
  "$isofs" -t "$@" "$i" 2> "$work/$n.err" | LC_ALL=C sort > "$work/$n.got"
  if [[ -s $work/$n.want ]] && cmp -s "$work/$n.want" "$work/$n.got" && [[ ! -s $work/$n.err ]]; then
    echo "isofstest: $n: $(wc -l < "$work/$n.got") files the same"
  else bad "$n differs"; diff "$work/$n.want" "$work/$n.got" | head -6; head -3 "$work/$n.err"; fi
}
compare rock "$work/rr.iso" "$work/rr"
compare joliet "$work/j.iso" "$t"
LOWER=1 compare plain "$work/p.iso" "$work/p"
[[ $("$isofs" -L "$work/rr.iso") == "RD RR" ]] || bad "the label"
head -c 1500000 "$work/rr.iso" > "$work/cut.iso"
"$isofs" -t "$work/cut.iso" > /dev/null 2>&1 && bad "a cut image passed"
head -c 100000 /dev/urandom > "$work/noise"
"$isofs" -t "$work/noise" > /dev/null 2>&1 && bad "noise passed"
if [[ ${BIG:-1} == 1 ]]; then
  mkdir "$work/b"; truncate -s 4500000001 "$work/b/huge"
  python3 -c "
f=open('$work/b/huge','r+b')
for at in (0,2147483000,4294965000,4294967290,4499999989): f.seek(at); f.write(b'mark%08x'%(at&0xffffffff))"
  mk -R -iso-level 3 -V RDBIG -o "$work/b.iso" "$work/b"
  compare huge "$work/b.iso" "$work/b"
  hugesum=$(dd if="$work/b/huge" bs=1M skip=4100 2>/dev/null | md5sum | cut -d' ' -f1)
  rm "$work/b/huge"
fi
[[ $# -gt 0 ]] || { [[ $fail == 0 ]] && echo "isofstest: PASS (no kernel given: not mounted)" || echo "isofstest: FAIL"; exit $fail; }

kernel=$(realpath "$1")
(cd "$work/rr" && find . -type f -print0 | xargs -0 md5sum | LC_ALL=C sort) > "$work/sums"
(cd "$t" && find . -type f ! -path './many/*' -print0 | xargs -0 md5sum | LC_ALL=C sort) > "$work/jsums"
cat > "$work/run.sh" <<'EOF'
#!/bin/ash
mount -t proc proc /proc 2>/dev/null; mkdir -p /sys /tmp; mount -t sysfs sys /sys 2>/dev/null; mount -t tmpfs tmpfs /tmp
mkdir -p /tmp/i /tmp/j /tmp/b; cd /root
if [ -x /bin/usbhid ]; then for i in 1 2; do usbhid -w & done; fi
sums() { (cd "$1" && find . -type f -print0 | xargs -0 md5sum | LC_ALL=C sort); }
isofs -d -w 20 "LABEL=RD RR" /tmp/i; echo "it: mounted $?"
grep ' /tmp/i ' /proc/mounts | sed 's/^/it: mount /'
echo "it: many $(ls -l /tmp/i/many | grep -c file-number)"
sums /tmp/i > /tmp/s; cmp /tmp/s /root/sums && echo "it: rock sums same" || diff /root/sums /tmp/s | head -5
echo "it: link $(readlink /tmp/i/link) $(cat /tmp/i/link) abs $(readlink /tmp/i/abs) $(readlink /tmp/i/longlink | wc -c)"
echo "it: mode $(stat -c '%a %s' /tmp/i/run.sh)"
echo "it: write $(touch /tmp/i/new 2>&1 | grep -c 'Read-only')$(rm -f /tmp/i/hello.txt 2>&1 </dev/null | grep -c 'Read-only')"
echo "it: nofile $(cat /tmp/i/nothere 2>&1 | grep -c 'No such')"
pid=$(pidof isofs); echo "it: confined $(awk '/^Uid/ {u=$2} /^Seccomp:/ {s=$2} END {print u, s}' /proc/$pid/status)"
umount /tmp/i; sleep 1; echo "it: gone $(pidof isofs | wc -w)"
isofs -d /root/j.iso /tmp/j; echo "it: joliet mounted $?"; (sums /tmp/j | grep -v ' ./many/') > /tmp/s; cmp /tmp/s /root/jsums && echo "it: joliet sums same"
umount /tmp/j
isofs -d LABEL=NOSUCH /tmp/j 2>&1 | sed 's/^/it: nolabel /'
if isofs -d -w 5 LABEL=RDBIG /tmp/b 2>/dev/null; then echo "it: huge $(stat -c %s /tmp/b/huge) $(dd if=/tmp/b/huge bs=1M skip=4100 2>/tmp/dd | md5sum | cut -d' ' -f1)"; echo "it: speed $(tail -n 1 /tmp/dd)"; umount /tmp/b; fi
echo "it: done"
EOF
more=() dev=vda
[[ ${MEDIA:-} == usb ]] && more=("bin/usbhid=${USBHID:-$here/../drivers/build/usbhid}")
bb=${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx53fd}
"$here/mkroot-busybox.sh" "$work/u.cpio" "$bb" "$work/run.sh" "bin/isofs=$isofs" "root/j.iso=$work/j.iso" \
  "root/sums=$work/sums" "root/jsums=$work/jsums" "${more[@]}" > /dev/null || exit 1
discs=("$work/rr.iso"); [[ ${BIG:-1} == 1 ]] && discs+=("$work/b.iso")
drives=() append="kmalloc.poison=1" n=0
case ${MEDIA:-} in
  sr0) dev=sr0; drives=(-machine q35) ;;
  usb) dev=nbd0; drives=(-device qemu-xhci,id=hc); append+=" vfio-pci.ids=1b36:000d" ;;
esac
for d in "${discs[@]}"; do
  case ${MEDIA:-} in
    sr0) drives+=(-drive "if=none,id=d$n,media=cdrom,format=raw,readonly=on,file=$d" -device "ide-cd,drive=d$n,bus=ide.$n") ;;
    usb) drives+=(-drive "if=none,id=d$n,format=raw,readonly=on,file=$d" -device "usb-storage,bus=hc.0,drive=d$n") ;;
    *) drives+=(-drive "file=$d,format=raw,if=virtio,readonly=on") ;;
  esac
  n=$((n + 1))
done
timeout "${TIMEOUT:-300}" nice qemu-system-x86_64 ${QEMU_CPU:--enable-kvm -cpu host} -smp 2 -m 1G \
  -serial file:"$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  "${drives[@]}" \
  -kernel "$kernel" -initrd "$work/u.cpio" -append "$append" < /dev/null > /dev/null 2>&1
grep -a '^it: \|isofs:\|panic' "$work/console" | tr -d '\r'
need() { grep -aqE "$1" "$work/console" || bad "missing: $1"; }
need '^it: mounted 0'
[[ $dev == nbd0 ]] && dev='nbd[01]'       # (whichever stick came first)
need '^it: mount /dev/'"$dev"' /tmp/i fuse(.isofs)? ro,nosuid,nodev'
need '^it: many 3000'
need '^it: rock sums same'
need '^it: link hello.txt from the host abs /sub/deeper 465'
need '^it: mode 4751 10'
need '^it: write 11'
need '^it: nofile 1'
need '^it: confined 65534 2'
need '^it: gone 0'
need '^it: joliet sums same'
need '^it: nolabel isofs: no disc labelled NOSUCH'
[[ ${BIG:-1} == 1 ]] && need "^it: huge 4500000001 $hugesum"
need '^it: done'
[[ $fail == 0 ]] && echo "isofstest: PASS" || echo "isofstest: FAIL"
exit $fail
