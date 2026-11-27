#!/usr/bin/env bash
# Several initramfs archives one after another (cat a.cpio b.cpio, as Linux
# takes them; GRUB's several module2 lines load the same way): every one is
# unpacked in order, a later file replacing an earlier one.
#   tools/cpiocattest.sh KERNEL.elf BUSYBOX
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-cpiocat.XXXXXX"); trap 'rm -rf -- "$w"' EXIT
printf '#!/bin/sh\necho "cpiocat: $(cat /b.txt) $(cat /a.txt)"\n' > "$w/init.sh"
echo first > "$w/a.txt"; echo second > "$w/b.txt"; echo replaced > "$w/a2.txt"
python3 -I "$here/mkcpio.py" "$w/1.cpio" bin/sh="$2" bin/cat="$2" init.sh="$w/init.sh" a.txt="$w/a.txt" > /dev/null
python3 -I "$here/mkcpio.py" "$w/2.cpio" b.txt="$w/b.txt" a.txt="$w/a2.txt" > /dev/null
cat "$w/1.cpio" "$w/2.cpio" > "$w/both.cpio"
out=$(timeout 60 qemu-system-x86_64 -enable-kvm -cpu host -m 256 -kernel "$1" -initrd "$w/both.cpio" \
  -display none -no-reboot -serial stdio -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -append "-- /bin/sh /init.sh" < /dev/null 2>&1 | tr -d "\r" || true)
grep -a '^cpiocat:' <<< "$out"
grep -aq '^cpiocat: second replaced' <<< "$out" && echo "cpiocattest: PASS" || { echo "cpiocattest: FAIL"; exit 1; }
