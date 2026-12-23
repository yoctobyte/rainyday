#!/usr/bin/env bash
# The initramfs's file data kept where the loader put it (ticket 0065: the
# firmware alone is ~100 MB, and was in memory twice until the archive
# went). An archive made with mkcpio.py --page-align: a 64 MiB file, a
# 3-page one with a partial last page, and a second archive replacing a
# page-aligned file. In the machine: each file's contents as made (sums),
# nothing past the end of the partial one through mmap, a write into the
# big one read back, the replaced file the second archive's; then the big
# file removed gives its 64 MiB back (MemFree). In 150 MiB (MEM=) it boots;
# the same image unaligned (copied: twice in memory at the peak) does not.
#   tools/initrdadopttest.sh KERNEL.elf BUSYBOX
# Another arch: ARCH=aarch64 or riscv64, its Image and its busybox; CC=
# (tools/arch-cc.sh by itself).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-adopt.XXXXXX"); trap 'rm -rf -- "$w"' EXIT
head -c $((64 << 20)) /dev/urandom > "$w/big"
head -c $((17 * 4096 - 100)) /dev/urandom > "$w/tail"
echo replaced > "$w/r2"; head -c 8192 /dev/zero > "$w/r1"
bigsum=$(md5sum < "$w/big" | cut -c1-32); tailsum=$(md5sum < "$w/tail" | cut -c1-32)
arch=${ARCH:-x86_64}
if [[ $arch == x86_64 ]]; then
  cc=${CC:-gcc} machine=(-enable-kvm -cpu host -device "isa-debug-exit,iobase=0xf4,iosize=0x04") mem=${MEM:-150}
else
  cc=${CC:-$here/arch-cc.sh} machine=(-machine virt) mem=${MEM:-300}
  [[ $arch == aarch64 ]] && machine+=(-cpu cortex-a57 -semihosting-config "enable=on,target=native")
fi
cat > "$w/tailtest.c" <<'EOC'
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
int main(void)
{
    int fd = open("/tail", O_RDONLY);
    unsigned char *p = mmap(0, 17 * 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED)
        return 1;
    for (int i = 17 * 4096 - 100; i < 17 * 4096; i++)
        if (p[i]) {
            printf("adopt: byte %d past the end is %#x\n", i, p[i]);
            return 1;
        }
    printf("adopt: zeros past the end\n");
    int b = open("/big", O_RDWR);
    if (pwrite(b, "hello", 5, 12345) != 5)
        return 1;
    char got[6] = { 0 };
    unsigned char *m = mmap(0, 1 << 20, PROT_READ, MAP_SHARED, b, 0);
    if (m == MAP_FAILED || pread(b, got, 5, 12345) != 5 || m[12345] != 'h')
        return 1;
    printf("adopt: written %s\n", got);
    return 0;
}
EOC
"$cc" -O2 -static -o "$w/tailtest" "$w/tailtest.c"
cat > "$w/init.sh" <<EOS
#!/bin/sh
mount -t proc proc /proc
free0=\$(grep MemFree /proc/meminfo | tr -s ' ' | cut -d' ' -f2)
echo "adopt: free \$free0 KiB"
echo "adopt: sums \$(md5sum < /big | cut -c1-32) \$(md5sum < /tail | cut -c1-32)"
echo "adopt: r \$(cat /r)"
/tailtest || echo "adopt: tailtest FAILED"
rm /big
free1=\$(grep MemFree /proc/meminfo | tr -s ' ' | cut -d' ' -f2)
echo "adopt: given back \$(( (free1 - free0) >> 10 )) MiB"
EOS
for al in --page-align-big ""; do
  python3 -I "$here/mkcpio.py" $al "$w/a.cpio" bin/sh="$2" bin/busybox="$2" bin/grep="$2" bin/cat="$2" \
    bin/md5sum="$2" bin/cut="$2" bin/tr="$2" bin/rm="$2" bin/mount="$2" init.sh="$w/init.sh" \
    tailtest="$w/tailtest" big="$w/big" tail="$w/tail" r="$w/r1" > /dev/null
  python3 -I "$here/mkcpio.py" $al "$w/b.cpio" r="$w/r2" > /dev/null
  cat "$w/a.cpio" "$w/b.cpio" > "$w/img.cpio"
  timeout -k 5 90 "qemu-system-$arch" "${machine[@]}" -m "$mem" -kernel "$1" -initrd "$w/img.cpio" \
    -display none -no-reboot -serial stdio \
    -append "-- /bin/sh /init.sh" < /dev/null 2>&1 | tr -d "\r" > "$w/out${al:+-aligned}" || true
done
grep -a '^adopt:\|initramfs:' "$w/out-aligned" "$w/out"
a=$w/out-aligned
ok=1
grep -aq "^adopt: sums $bigsum $tailsum" "$a" || { echo "initrdadopttest: the contents differ"; ok=0; }
grep -aq '^adopt: r replaced' "$a" || { echo "initrdadopttest: the second archive's file not there"; ok=0; }
grep -aq '^adopt: zeros past the end' "$a" && grep -aq '^adopt: written hello' "$a" || ok=0
grep -aq 'KiB kept where they lay' "$a" || { echo "initrdadopttest: nothing adopted"; ok=0; }
back=$(grep -a '^adopt: given back' "$a" | awk '{ print $4 }')
[[ -n $back ]] && (( back >= 62 )) || { echo "initrdadopttest: the big file's memory not given back ($back MiB)"; ok=0; }
if grep -aq 'initramfs: .*error 12' "$w/out"; then
  echo "initrdadopttest: in $mem MiB the unaligned image (copied) does not fit; the aligned one does"
else
  echo "initrdadopttest: (the unaligned image fits in $mem MiB too)"
fi
(( ok )) && echo "initrdadopttest: PASS" || { echo "initrdadopttest: FAIL"; exit 1; }
