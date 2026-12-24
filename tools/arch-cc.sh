#!/bin/sh
# A static C compiler for a port's tests: the host's clang and lld, glibc and
# libgcc from the cross packages (tools/arch-fetch.sh).
#   ARCH=riscv64 tools/arch-cc.sh cc's arguments...
A=${ARCH:?arch-cc: ARCH=}
case $A in
  ppc64le) T=powerpc64le-linux-gnu ;; armv7) T=arm-linux-gnueabihf ;; armv6) T=arm-linux-gnueabi ;; *) T=$A-linux-gnu ;;
esac
case $A in
  riscv64) M=-march=rv64gc ;;                   # (Ubuntu's clang makes RVA23 code)
  loongarch64) M=-Wl,--no-relax ;;              # (lld 21 leaves IRELATIVE's addresses behind: a crash before main)
  armv7) M='-march=armv7-a -mfpu=vfpv3-d16' ;;
  armv6) M='-march=armv6k -mfpu=vfpv2 -mfloat-abi=softfp -marm' ;;
  i686) M=-march=i686 ;;
  mips) M='-march=mips32r2 -mabi=32 -Wl,-z,execstack' ;;     # (its glibc asks for one)
  *) M= ;;
esac
R=${RAINYDAY_ARCHES:-/scratch/rainyday}/$A/sysroot/usr
for G in "$R/lib/gcc-cross/$T"/*; do :; done            # (the one there is)
L=$R/$T
[ -f "$G/libgcc.a" ] || { echo "arch-cc: no $R (tools/arch-fetch.sh $A)" >&2; exit 1; }
exec clang --target=$T $M -isystem "$L/include" -nostdlib -static -fuse-ld=lld \
  -L"$L/lib" -L"$G" "$L/lib/crt1.o" "$L/lib/crti.o" "$G/crtbeginT.o" "$@" \
  -Wl,--start-group -lc -lgcc -lgcc_eh -Wl,--end-group "$G/crtend.o" "$L/lib/crtn.o"
