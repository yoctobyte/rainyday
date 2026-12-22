#!/usr/bin/env bash
# Every aarch64 test at once, in N virtual machines side by side: builds the
# kernel, then tools/arm64test.sh and tools/units.sh's quick list in shards.
#   tools/arm64all.sh [N]       (default 6; 1 GB and one or more threads each)
# UNIT_CPU="-cpu max" UNIT_MACHINE=virt,gic-version=3 UNIT_SMP=2: the shards' machine
# TESTS="a b"    these instead of the quick list; OUT=DIR the logs (default a new one)
# "arm64all: ok" last, else what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
n=${1:-6}
out=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/rainyday-arm64all.XXXXXX")}
mkdir -p "$out"
make -s -j"$n" -C "$here/../kernel" TOOLCHAIN=gcc PROFILE=aarch64 > "$out/build" 2>&1 ||
  { grep -E 'rror' "$out/build" | head; echo "arm64all: the build FAILED ($out/build)"; exit 1; }
image=$here/../kernel/build/gcc-aarch64/Image
read -r -a tests <<< "${TESTS:-$(ARCH=aarch64 LIST=1 "$here/units.sh" "$image" | tr '\n' ' ')}"
[[ -n ${TESTS:-} ]] || "$here/arm64test.sh" "$image" > "$out/arm64test" 2>&1 &
for ((s = 0; s < n; s++)); do
  part=(); for ((i = s; i < ${#tests[@]}; i += n)); do part+=("${tests[i]}"); done
  [[ ${#part[@]} -gt 0 ]] || continue
  mkdir -p "$out/w$s"
  ARCH=aarch64 KEEP=1 WORK=$out/w$s QEMU_CPU=${UNIT_CPU:--cpu cortex-a57} MACHINE=${UNIT_MACHINE:-virt} \
    QEMU_EXTRA="-smp ${UNIT_SMP:-1}" TIMEOUT=${TIMEOUT:-300} "$here/units.sh" "$image" "${part[@]}" > "$out/units$s" 2>&1 &
done
wait
bad=0
[[ -n ${TESTS:-} ]] || { tail -1 "$out/arm64test"; grep -qx 'arm64test: ok' "$out/arm64test" || bad=1; }
for t in "${tests[@]}"; do
  grep -aqE "^$t: ok" "$out"/w*/console || { echo "arm64all: $t did not pass"; grep -ahE "^$t:.*FAIL" "$out"/w*/console | head -5; bad=1; }
done
grep -ahE 'panic|outside uaccess|unhandled' "$out"/w*/console && bad=1
echo "arm64all: ${#tests[@]} tests, logs in $out"
[[ $bad == 0 ]] && echo "arm64all: ok"
exit $bad
