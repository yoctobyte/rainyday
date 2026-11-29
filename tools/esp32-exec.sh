#!/bin/bash
# Rainyday on the ESP32-S3: an initramfs of programs (ticket 0014). Each
# NAME=FILE goes in as /NAME (FILE an ELF, or a .c built with the Xtensa
# gcc as tests/xtensa programs are); /init must be one of them. Builds the
# gcc kernel with it and boots it in QEMU (or not: SECS=0).
#   tools/esp32-exec.sh init=tests/xtensa/vforkexec.c init2=tests/xtensa/hello.c
#   tools/esp32-exec.sh init=~/busybox/busybox_unstripped   (a pxx program)
# FIXED=1: the .c programs at fixed addresses, in the user window
# (tests/xtensa/prog-fixed.ld: code run in place from flash), not PIE.
# CMDLINE="trace=all": the kernel's command line. BUILD=build/xyz (under kernel/): the build directory, default
# build/TOOLCHAIN-esp32s3-hello. WIFI_BLOBS=$(tools/esp32-wifi-blobs.sh): with
# Espressif's Wi-Fi libraries (0068; build ...-hello-wifi). TOOLCHAIN=pxx PXX=...: the kernel built by pxx.
set -euo pipefail
cd "$(dirname "$0")/.."
cc=$(ls ~/.espressif/tools/xtensa-esp-elf/*/xtensa-esp-elf/bin/xtensa-esp32s3-elf-gcc | head -1)
tc=${TOOLCHAIN:-gcc}                   # (pxx, with PXX=...: the kernel built by pxx; the programs stay gcc's)
bd=${BUILD:-build/$tc-esp32s3-hello${WIFI_BLOBS:+-wifi}}   # (under kernel/; another session: its own, e.g. BUILD=build/pxx2-esp)
b=kernel/$bd
mkdir -p "$b/progs"
args=()
for a in "$@"; do
    name=${a%%=*}; file=${a#*=}
    case "$file" in
    *.c) if [ "${FIXED:-0}" = 1 ]; then
             "$cc" -Os -fno-builtin -nostdlib -Wl,-z,max-page-size=0x10000 -Wl,-T,tests/xtensa/prog-fixed.ld \
                 -o "$b/progs/$name" "$file"
         else
             "$cc" -Os -fno-builtin -fPIE -pie -Wl,--no-dynamic-linker -Wl,-T,tests/xtensa/prog.ld -nostdlib \
                 -o "$b/progs/$name" "$file"
         fi
         file=$b/progs/$name ;;
    esac
    args+=("$name=$file")
done
tools/mkcpio.py --page-align "$b/hello.cpio" "${args[@]}" tmp/ >/dev/null
make -s -C kernel -j3 TOOLCHAIN="$tc" ${PXX:+PXX="$PXX"} PROFILE=esp32s3 ${WIFI_BLOBS:+WIFI_BLOBS="$WIFI_BLOBS"} BUILD="$bd" INITRAMFS="$bd/hello.cpio" CMDLINE="${CMDLINE:-}"
[ "${SECS:-10}" = 0 ] || tools/esp32run.sh "$b/rainyday.elf" "${SECS:-10}"
