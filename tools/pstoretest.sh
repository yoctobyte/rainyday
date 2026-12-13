#!/bin/bash
# pstoretest.sh KERNEL: the log kept in RAM across a warm reset (ticket
# 0148). QEMU (reset keeps RAM, -kernel loaded again) boots with a ramoops
# area; user/pstoretest writes a marker and reboots; the second boot finds
# the marker in /sys/fs/pstore/console-ramoops-0. Take the VM lock around it.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-pstore.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
gcc -O2 -Wall -static -idirafter "$here/../include/uapi" -o "$work/pstoretest" "$here/../user/pstoretest.c" || exit 1
printf '#!/bin/ash\n/bin/pstoretest\necho PSTORE-DONE\n' > "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/u.cpio" "${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox}" "$work/run.sh" "bin/pstoretest=$work/pstoretest" >/dev/null
# (256 MiB in: below the initramfs QEMU puts near the top of 1 GiB)
cl="ramoops.mem_address=0x10000000 ramoops.mem_size=0x100000 ramoops.console_size=0x80000"
timeout "${TIMEOUT:-120}" nice qemu-system-x86_64 ${QEMU_CPU:--enable-kvm -cpu host} -smp 2 -m 1G \
  -serial "file:$work/console" -display none -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -kernel "$kernel" -initrd "$work/u.cpio" -append "$cl" </dev/null >/dev/null 2>&1 &
q=$!
for _ in $(seq 1 110); do grep -aq PSTORE-DONE "$work/console" 2>/dev/null && break; sleep 1; done
kill "$q" 2>/dev/null; wait "$q" 2>/dev/null
grep -aE 'pstore|FAIL|panic' "$work/console"
grep -aq '^pstoretest: ok' "$work/console"
