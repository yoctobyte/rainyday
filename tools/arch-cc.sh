#!/bin/sh
# A static C compiler for a port's tests: the host's clang and lld, glibc and
# libgcc from the cross packages (tools/arch-fetch.sh).
#   ARCH=riscv64 tools/arch-cc.sh cc's arguments...
A=${ARCH:?arch-cc: ARCH=}
case $A in
  ppc64le) T=powerpc64le-linux-gnu ;; *) T=$A-linux-gnu ;;
esac
case $A in
  riscv64) M=-march=rv64gc ;; *) M= ;;          # (Ubuntu's clang makes RVA23 code)
esac
R=${RAINYDAY_ARCHES:-/scratch/rainyday}/$A/sysroot/usr
for G in "$R/lib/gcc-cross/$T"/*; do :; done            # (the one there is)
L=$R/$T
[ -f "$G/libgcc.a" ] || { echo "arch-cc: no $R (tools/arch-fetch.sh $A)" >&2; exit 1; }
exec clang --target=$T $M -isystem "$L/include" -nostdlib -static -fuse-ld=lld \
  -L"$L/lib" -L"$G" "$L/lib/crt1.o" "$L/lib/crti.o" "$G/crtbeginT.o" "$@" \
  -Wl,--start-group -lc -lgcc -lgcc_eh -Wl,--end-group "$G/crtend.o" "$L/lib/crtn.o"
