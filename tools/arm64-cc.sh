#!/bin/sh
# A static aarch64-linux-gnu C compiler for the tests: the host's clang and
# lld, glibc and libgcc from the cross packages (tools/arm64-fetch.sh). As
# cc's arguments.
R=${RAINYDAY_AARCH64:-/scratch/rainyday/aarch64}/sysroot/usr
G=$R/lib/gcc-cross/aarch64-linux-gnu/15
L=$R/aarch64-linux-gnu
[ -f "$G/libgcc.a" ] || { echo "arm64-cc: no $R (tools/arm64-fetch.sh)" >&2; exit 1; }
exec clang --target=aarch64-linux-gnu -isystem "$L/include" -nostdlib -static -fuse-ld=lld \
  -L"$L/lib" -L"$G" "$L/lib/crt1.o" "$L/lib/crti.o" "$G/crtbeginT.o" "$@" \
  -Wl,--start-group -lc -lgcc -lgcc_eh -Wl,--end-group "$G/crtend.o" "$L/lib/crtn.o"
