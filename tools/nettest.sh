#!/usr/bin/env bash
# Rainyday networking check: boots tests/net.sh with user/nettest in a busybox
# root, serves a file over HTTP from the host, and dials the guest's server.
#   tools/nettest.sh KERNEL.elf BUSYBOX NETTEST
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 nt=$3
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-net.XXXXXX")
mkdir -p "$work/www"
cp "$HOME/pxx/compiler/pascal26" "$work/www/"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$here/../tests/net.sh" "bin/nettest=$nt"
python3 -m http.server 18766 --bind 127.0.0.1 --directory "$work/www" > "$work/http.log" 2>&1 &
http=$!
# the work dir goes when the run ends; KEEP=1 keeps it, to look at afterwards
trap 'kill $http 2>/dev/null; [[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
sleep 1
(
  for i in $(seq 1 120); do
    sleep 1
    if grep -q "listening on 8080" "$work/console" 2>/dev/null; then
      sleep 0.5
      printf 'hi from host' | timeout 10 nc -q 3 127.0.0.1 18767 > "$work/nc.out"
      break
    fi
  done
) &
dialer=$!
accel=()
[[ -r /dev/kvm && -w /dev/kvm ]] && accel=(-enable-kvm -cpu host)
timeout 120 nice qemu-system-x86_64 "${accel[@]}" -kernel "$kernel" -m 512M -serial stdio \
  -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:18767-:8080 -device virtio-net-pci,netdev=n0 \
  -initrd "$work/root.cpio" -append "ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off" < /dev/null > "$work/console" 2>&1
rc=$?
wait $dialer
tr -d '\r' < "$work/console" | tail -25
echo "--- the host's client got:"
cat "$work/nc.out" 2>/dev/null; echo
echo "--- expected hash of pascal26 (31-polynomial):"
python3 -c "
import sys
h=0
for b in open('$work/www/pascal26','rb').read(): h=(h*31+b)&0xffffffff
print('%08x'%h, len(open('$work/www/pascal26','rb').read()))"
echo "qemu status $rc, work dir $work"
