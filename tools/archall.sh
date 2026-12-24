#!/usr/bin/env bash
# Every test of a port at once, in N virtual machines side by side: builds the
# kernel, then tools/archtest.sh and tools/units.sh's quick list in shards.
#   tools/archall.sh ARCH [N]       (default 6; 1 GB and one or more threads each)
# UNIT_CPU="-cpu max" UNIT_MACHINE=virt,gic-version=3 UNIT_SMP=2: the shards' machine
# TESTS="a b"    these instead of the quick list; OUT=DIR the logs (default a new one)
# "archall: ok" last, else what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
arch=${1:?usage: archall.sh ARCH [N]}
n=${2:-6}
out=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/rainyday-archall.XXXXXX")}
mkdir -p "$out"
make -s -j"$n" -C "$here/../kernel" TOOLCHAIN=gcc PROFILE="$arch" > "$out/build" 2>&1 ||
  { grep -E 'rror' "$out/build" | head; echo "archall: the build FAILED ($out/build)"; exit 1; }
image=$here/../kernel/build/gcc-$arch/Image
[[ $arch == i686 || $arch == mips || $arch == s390x ]] && image=${image%/Image}/rainyday.elf
read -r -a tests <<< "${TESTS:-$(ARCH=$arch LIST=1 "$here/units.sh" "$image" | tr '\n' ' ')}"
[[ -n ${TESTS:-} ]] || "$here/archtest.sh" "$arch" "$image" > "$out/archtest" 2>&1 &
for ((s = 0; s < n; s++)); do
  part=(); for ((i = s; i < ${#tests[@]}; i += n)); do part+=("${tests[i]}"); done
  [[ ${#part[@]} -gt 0 ]] || continue
  mkdir -p "$out/w$s"
  ARCH=$arch KEEP=1 WORK=$out/w$s QEMU_CPU=${UNIT_CPU:-} MACHINE=${UNIT_MACHINE:-} \
    QEMU_EXTRA="-smp ${UNIT_SMP:-1}" TIMEOUT=${TIMEOUT:-300} "$here/units.sh" "$image" "${part[@]}" > "$out/units$s" 2>&1 &
done
wait
bad=0
[[ -n ${TESTS:-} ]] || { tail -1 "$out/archtest"; grep -qx 'archtest: ok' "$out/archtest" || bad=1; }
for t in "${tests[@]}"; do
  grep -aqE "^$t: ok" "$out"/w*/console || { echo "archall: $t did not pass"; grep -ahE "^$t:.*FAIL" "$out"/w*/console | head -5; bad=1; }
done
# (smaptest has the kernel touch user memory: told as such in the line after)
awk '/outside uaccess/ { held = $0; next } held != "" { if (!/\(smaptest\)/) { print held; n++ } held = "" }
     /panic|unhandled/ && !/^panictest/ { print; n++ } END { if (held != "") { print held; n++ } exit n > 0 }' "$out"/w*/console || bad=1
echo "archall: ${#tests[@]} tests, logs in $out"
[[ $bad == 0 ]] && echo "archall: ok"
exit $bad
