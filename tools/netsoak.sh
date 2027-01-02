#!/usr/bin/env bash
# The network stack for hours: tcpstresstest (a lossy wire), sockstresstest
# (UNIX sockets, descriptors passed, UDP on lo) and tcpfuzztest (a peer that
# sends anything), each for S seconds, all of them twice in one boot, so that
# memory that does not come back shows (MEM=1's lines: second round against
# first). Four guests, at most 5 virtual CPUs at once:
#   big4    the big lock, 4 CPUs       fine4   CONFIG_BIGLOCK=n, 4 CPUs
#   big1    the big lock, 1 CPU        plain4  fine4 without poison and probes
#   tools/netsoak.sh [S]        (default 600: some 3 h 10 min; S=20 to try it)
# Exit status 0: every test ok in every guest, no panic. Consoles in $OUT.
set -u
cd "$(dirname "$0")/.." || exit 2
s=${1:-600}
OUT=${OUT:-${SEVEN_OUT:-$(mktemp -d)}}
mkdir -p "$OUT"
for lock in y n; do
  make -C kernel clean > /dev/null 2>&1
  make -C kernel TOOLCHAIN=gcc CONFIG_BIGLOCK=$lock -j4 > "$OUT/make-$lock.log" 2>&1 ||
    { tail -n 20 "$OUT/make-$lock.log"; echo "netsoak: FAILED (build, BIGLOCK=$lock)"; exit 1; }
  cp kernel/build/gcc/rainyday.elf "$OUT/$lock.elf"
done
t="tcpstresstest sockstresstest tcpfuzztest"
guest() {       # NAME KERNEL CPUS
  mkdir -p "$OUT/$1"
  # shellcheck disable=SC2086
  WORK=$OUT/$1 KEEP=1 MEM=1 UNITENV="DURATION=$s SOCK_SECONDS=$s SECONDS=$s SEED=$(date +%s)" \
    TIMEOUT=$((s * 7 + 600)) QEMU_EXTRA="-smp $3" tools/units.sh "$OUT/$2.elf" $t $t > "$OUT/$1.out" 2>&1
  local rc=$?
  tail -n 60 "$OUT/$1.out" | sed "s/^/$1: /"
  echo "netsoak: $1 $([[ $rc == 0 ]] && echo ok || echo FAILED)"
  return $rc
}
bad=0
guest big4 y 4 || bad=1
guest fine4 n 4 || bad=1
guest big1 y 1 & one=$!
APPEND='' guest plain4 n 4 || bad=1
wait $one || bad=1
echo "netsoak: $([[ $bad == 0 ]] && echo ok || echo FAILED)"
exit $bad
