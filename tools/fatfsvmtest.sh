#!/usr/bin/env bash
# tools/fatfsvmtest.sh KERNEL.elf: drivers/fatfs (ticket 0181) under Rainyday
# in QEMU: a FAT32 disk made by the host's mkfs.fat is mounted, read, written
# (a tree of 300 files, a 40 MB file, renames, a file deleted while open, a
# program run from it), unmounted and mounted again; a FAT16 one read-only and
# with an owner; then the host looks at both: fsck.fat, and each file's sum.
#   USB=1  the FAT32 disk is a USB stick (usbhid, /dev/nbd0; USBHID=... default
#          drivers/build/usbhid), and a second stick is there for two more things:
#          an fsync of a file on it reaches the stick's own write cache (QEMU
#          counts its flushes), and it is pulled out while mounted: reads and
#          writes fail, umount works, fatfs ends, what was fsynced is on it
#   FATFS=... (default drivers/build/fatfs)
#   BUSYBOX=... static, for the guest, with find -type and touch -d (default: the host's)
# Needs mkfs.fat, fsck.fat, mtools. Prints "fatfsvmtest: PASS" or what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") fatfs=$(realpath "${FATFS:-$here/../drivers/build/fatfs}")
[[ -x $fatfs ]] || { echo "fatfsvmtest: no $fatfs (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-fatfsvm.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "${work:?}"' EXIT
fail=0
bad() { echo "fatfsvmtest: $*"; fail=1; }
bb=${BUSYBOX:-$(command -v busybox)}
export MTOOLS_SKIP_CHECK=1
mkfs.fat -F 32 -n STICK -C "$work/a.img" $((200 << 10)) > /dev/null || exit 1
mkfs.fat -F 16 -C "$work/b.img" $((32 << 10)) > /dev/null || exit 1
head -c 700000 /dev/urandom > "$work/r"
mmd -i "$work/a.img" ::/EFI ::/EFI/BOOT
mcopy -i "$work/a.img" "$work/r" "::/EFI/BOOT/From the host.bin"
mcopy -i "$work/b.img" "$work/r" ::/R.BIN
usb=${USB:-0} usbhid=${USBHID:-$here/../drivers/build/usbhid}
if [[ $usb == 1 ]]; then
  [[ -x $usbhid ]] || { echo "fatfsvmtest: no $usbhid (make -C drivers)"; exit 1; }
  mkfs.fat -F 32 -n PULLED -C "$work/c.img" $((64 << 10)) > /dev/null || exit 1
fi
cat > "$work/run.sh" <<'EOF'
#!/bin/ash
mount -t proc proc /proc 2>/dev/null; mkdir -p /sys /tmp; mount -t sysfs sys /sys 2>/dev/null; mount -t tmpfs tmpfs /tmp
mkdir -p /tmp/a /tmp/b; cd /root
A=/dev/vda B=/dev/vdb
full() { [ "$(cat /sys/block/$1/size 2>/dev/null || echo 0)" != 0 ]; }
if [ -x /bin/usbhid ]; then
  usbhid > /tmp/usbhid.log 2>&1 &
  i=0; until full nbd0 && full nbd1 || [ $i -ge 100 ]; do usleep 100000; i=$((i+1)); done
  A=/dev/nbd0 B=/dev/vda C=/dev/nbd1
  [ "$(cat /sys/block/nbd0/size)" = 409600 ] || A=/dev/nbd1 C=/dev/nbd0
fi
o=$(fatfs -d $A /tmp/a 2>&1); echo "ft: mounted $? $o"   # (in $( ): -d lets go of the output)
grep ' /tmp/a ' /proc/mounts | sed 's/^/ft: mount /'
pid=$(pidof fatfs); echo "ft: confined $(awk '/^Uid/ {u=$2} /^Seccomp:/ {s=$2} END {print u, s}' /proc/$pid/status)"
echo "ft: hostfile $(md5sum < '/tmp/a/efi/boot/FROM THE HOST.BIN' | cut -c1-32)"
cd /tmp/a
mkdir -p 'Some directory/deeper' many
i=0; while [ $i -lt 300 ]; do echo "file $i" > "many/A file with a long name $i.txt"; i=$((i+1)); done
echo "ft: many $(ls many | wc -l) $(cat many/* | md5sum | cut -c1-32)"
dd if=/dev/urandom of=big.bin bs=128k count=320 2>/dev/null; echo "ft: big $(stat -c %s big.bin)"
cp /bin/busybox busybox; ./busybox echo "ft: run from it"; mv busybox prog
mv big.bin 'Some directory/deeper/Big One.bin'; mv many/'A file with a long name 7.txt' LUCKY.TXT; mv 'Some directory/deeper' moved
echo append >> LUCKY.TXT; cp prog second; mv -f second prog
exec 3<> gone; echo "still here" >&3; rm gone; ls gone 2>/dev/null; dd if=/dev/zero bs=64k count=20 2>/dev/null >&3; exec 3>&-
dirpostest /tmp/a | sed 's/^/ft: /'
rm many/*1.txt; rmdir many 2>/dev/null; echo "ft: rmdir of a full one $?"
ln -s x y 2>/dev/null; echo "ft: symlink $?"
touch -d '2024-02-29 12:34:56' LUCKY.TXT; echo "ft: time $(date -u -r LUCKY.TXT '+%Y-%m-%d %H:%M:%S')"
find . -type f | LC_ALL=C sort | tr '\n' '\0' | xargs -0 md5sum > /tmp/before
df -k . | tail -n 1 | awk '{print "ft: df", ($2 > 190000 && $4 < $2 - 40000) ? "right" : $0}'
sync; cd /; umount /tmp/a; echo "ft: umount $?"; sleep 1; echo "ft: gone $(pidof fatfs | wc -w)"
fatfs -d $A /tmp/a; cd /tmp/a; find . -type f | LC_ALL=C sort | tr '\n' '\0' | xargs -0 md5sum > /tmp/after
cmp /tmp/before /tmp/after && echo "ft: same after a remount, $(wc -l < /tmp/after) files"
cd /; umount /tmp/a
fatfs -d -o ro,uid=5,umask=077 $B /tmp/b; echo "ft: ro $(stat -c '%u %a' /tmp/b/R.BIN) $(md5sum < /tmp/b/r.bin | cut -c1-32) $(touch /tmp/b/x 2>&1 | grep -c Read-only)"
umount /tmp/b
fatfs -d /dev/null /tmp/b 2>&1 | sed 's/^/ft: nofat /'
sed 's/^/ft: sum /' /tmp/after | grep -v many
if [ -n "$C" ]; then
  mkdir /tmp/c; fatfs -d $C /tmp/c; echo "ft: usb stick two $?"
  sync; echo "ft: count 1"; usleep 1500000
  dd if=/dev/urandom of=/tmp/c/kept.bin bs=64k count=20 conv=fsync 2>/dev/null; echo "ft: kept $? $(md5sum < /tmp/c/kept.bin | cut -c1-32)"
  echo "ft: count 2"; usleep 1500000
  exec 4< /tmp/c/kept.bin
  echo "ft: pull ${C#/dev/}"
  i=0; while full ${C#/dev/} && [ $i -lt 100 ]; do usleep 100000; i=$((i+1)); done
  full ${C#/dev/} && echo "ft: still there"
  dd if=/dev/zero of=/tmp/c/late bs=64k count=4 conv=fsync 2>/tmp/late; echo "ft: late write $? $(grep -c 'Input/output error' /tmp/late)"
  exec 4<&-
  umount /tmp/c; echo "ft: umount pulled $?"; sleep 1; echo "ft: gone pulled $(pidof fatfs | wc -w)"
  sed 's/^/ft: /' /tmp/usbhid.log
fi
echo "ft: done"
EOF
usbbin=() append=kmalloc.poison=1
disks=(-drive "file=$work/a.img,format=raw,if=virtio" -drive "file=$work/b.img,format=raw,if=virtio")
if [[ $usb == 1 ]]; then
  usbbin=("bin/usbhid=$usbhid") append+=" vfio-pci.ids=1b36:000d"
  disks=(-drive "file=$work/b.img,format=raw,if=virtio" -device qemu-xhci,id=hc -qmp "unix:$work/qmp,server,nowait"
    -drive "if=none,id=a,format=raw,file=$work/a.img" -device usb-storage,bus=hc.0,port=1,drive=a
    -drive "if=none,id=c,format=raw,file=$work/c.img" -device usb-storage,bus=hc.0,port=2,drive=c,id=stick2)
fi
${CC:-gcc} -O2 -static -o "$work/dirpostest" "$here/../user/dirpostest.c" || exit 1    # (a listing whose files go meanwhile)
"$here/mkroot-busybox.sh" "$work/u.cpio" "$bb" "$work/run.sh" "bin/fatfs=$fatfs" "bin/dirpostest=$work/dirpostest" ${usbbin[@]+"${usbbin[@]}"} > /dev/null || exit 1
timeout "${TIMEOUT:-200}" nice qemu-system-x86_64 ${QEMU_CPU:--enable-kvm -cpu host} -smp 2 -m 1G \
  -serial file:"$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  "${disks[@]}" -kernel "$kernel" -initrd "$work/u.cpio" -append "$append" < /dev/null > /dev/null 2>&1 &
qemu=$!
[[ $usb == 1 ]] && python3 -I - "$work" $qemu > "$work/q" <<'EOP'
import json, os, socket, sys, time
w, pid = sys.argv[1], int(sys.argv[2])
def alive():
    try: os.kill(pid, 0); return True
    except OSError: return False
def until(what):
    while alive():
        try:
            if what in open(w + '/console', 'rb').read(): return True
        except FileNotFoundError: pass
        time.sleep(0.1)
    return False
if not until(b'ft: usb stick two'): sys.exit(0)
s = socket.socket(socket.AF_UNIX); s.connect(w + '/qmp')
f = s.makefile('rw'); f.readline()
def cmd(c, **a):
    f.write(json.dumps({'execute': c, 'arguments': a} if a else {'execute': c}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
cmd('qmp_capabilities')
def flushes():
    return [d['stats']['flush_operations'] for d in cmd('query-blockstats')['return'] if d.get('device') == 'c'][0]
n = []
for k in (b'ft: count 1', b'ft: count 2'):
    if not until(k): sys.exit(0)
    n.append(flushes())
print('flushes', *n, 'more' if n[1] > n[0] else 'NONE')
if until(b'ft: pull'): print('pulled', cmd('device_del', id='stick2'))
EOP
wait $qemu
tr -d '\r' < "$work/console" > "$work/c"
grep -a '^ft: \|fatfs:\|panic' "$work/c" | grep -v '^ft: sum'
need() { grep -aqE "$1" "$work/c" || bad "missing: $1"; }
sum=$(md5sum < "$work/r" | cut -c1-32)
need '^ft: mounted 0 $'
need '^ft: mount /dev/(vda|nbd[01]) /tmp/a fuse(.fatfs)? rw,nosuid,nodev'
need '^ft: confined 65534 2'
need "^ft: hostfile $sum"
need "^ft: many 300 $(i=0; while ((i < 300)); do echo "A file with a long name $i.txt"; i=$((i + 1)); done | LC_ALL=C sort | sed 's/.*name \(.*\)\.txt/file \1/' | md5sum | cut -c1-32)"
need '^ft: big 41943040'
need '^ft: run from it'
need '^ft: dirpostest: ok'
need '^ft: rmdir of a full one 1'
need '^ft: symlink 1'
need '^ft: time 2024-02-29 12:34:56'
need '^ft: df right'
need '^ft: umount 0'
need '^ft: gone 0'
need '^ft: same after a remount, 27[0-9] files'
need "^ft: ro 5 700 $sum 1"
need '^ft: nofat fatfs: no '
need '^ft: done'
if [[ $usb == 1 ]]; then
  cat "$work/q"
  grep -q '^flushes .* more$' "$work/q" || bad "the fsync did not flush the stick"
  need '^ft: usb stick two 0'
  need '^ft: kept 0 '
  need '^ft: late write 1 [1-9]'
  need '^ft: umount pulled '
  need '^ft: gone pulled 0'
  grep -aq '^ft: still there' "$work/c" && bad "the stick pulled out is still a disk"
  [[ $(mcopy -i "$work/c.img" ::/kept.bin - | md5sum | cut -c1-32) == "$(sed -n 's/^ft: kept 0 //p' "$work/c")" ]] || bad "kept.bin, fsynced, is not on the stick"
fi
for i in a b; do fsck.fat -n "$work/$i.img" > "$work/f" || { bad "fsck.fat $i:"; head -5 "$work/f"; }; done
n=0
while read -r s f; do
  [[ $(mcopy -i "$work/a.img" "::${f#.}" - | md5sum | cut -c1-32) == "$s" ]] || bad "the host reads $f differently"
  n=$((n + 1))
done < <(sed -n 's/^ft: sum //p' "$work/c")
echo "fatfsvmtest: $n files read by the host"
[[ $n -ge 4 ]] || bad "too few files"
[[ $fail == 0 ]] && echo "fatfsvmtest: PASS" || echo "fatfsvmtest: FAIL"
exit $fail
