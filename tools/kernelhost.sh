#!/usr/bin/env bash
# The Rainyday kernel built on Rainyday: Alpine runs on the kernel given, with
# pxx and the kernel's sources added; Alpine's make and pxx build the
# kernel there. The result is taken off the disk afterwards and compared
# with the same build on the host, byte for byte.
#
#   tools/kernelhost.sh KERNEL.elf [OUT.elf]
#   PXX_TREE  the pxx checkout whose compiler/pascal26 and lib/ go in
#             (default ~/pxx); the host's comparison build uses the same
#   JOBS      make -j inside (default 4, with QEMU_EXTRA's -smp)
#   STRESS_MINUTES  then keep rebuilding it from clean with make -j(2*JOBS),
#             for that long, while processes churn beside it; every build
#             must equal the first ("STRESS: N builds, 0 bad"; the first bad
#             one's log is printed (STRESSLOG:) and kept, with KEEP=1, as bad.tar)
#   KPROF=1   /proc/kprof on around the first build (the big lock's waits and
#             holders, kernel/kprof.c); its report taken off the disk to
#             KPROF_OUT (default: kprof.txt in the work dir) (ticket 0192)
# OUT.elf (default: in the work dir) is the kernel Rainyday built; boot it
# next to see it run.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: kernelhost.sh KERNEL.elf [OUT.elf]}
PXX_TREE=${PXX_TREE:-$HOME/pxx}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-kernelhost.XXXXXX")
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
out=${2:-$work/rainyday-built-on-rainyday.elf}
tree=$work/root
cp -a "${ALPINE_ROOT:-$HOME/gibix/alpine-mini/root}" "$tree"
# pxx: the binary, and what it finds next to itself (its builtin units in
# compiler/, the library in lib/), as tools/selfhost.sh lays them out
mkdir -p "$tree/pxx/compiler"
if git -C "$PXX_TREE" rev-parse --git-dir > /dev/null 2>&1; then
  git -C "$PXX_TREE" ls-files compiler lib | (cd "$PXX_TREE" && cpio -pdm --quiet "$tree/pxx")
else                                    # a frozen build (no checkout): its compiler/ and lib/ as they are
  cp -a "$PXX_TREE/compiler" "$PXX_TREE/lib" "$tree/pxx/"
fi
cp "$PXX_TREE/compiler/pascal26" "$tree/pxx/compiler/"
# the kernel's sources, as committed
mkdir -p "$tree/src"
git -C "$here/.." archive HEAD kernel include | tar -x -C "$tree/src"
# the host's build of the same sources with the same compiler
git -C "$here/.." archive HEAD kernel include | tar -x -C "$work"
make -s -C "$work/kernel" -j"${JOBS:-4}" PXX="$PXX_TREE/compiler/pascal26" BUILD=build/k > /dev/null
# the stress loop, run in the guest after the first build
stress_cmds() {
  local m=${STRESS_MINUTES:-0} j=$(( 2 * ${JOBS:-4} ))
  [[ $m -gt 0 ]] || return 0
  printf '%s' 'grep -E "MemFree|Slab|KmallocSmall" /proc/meminfo | tr -s " " | sed s/^/STRESSMEM-BEFORE:/; '
  printf '%s' 'first=$(sha256sum < build/k/rainyday.elf); end=$(($(date +%s) + '"$m"' * 60)); n=0; bad=0; '
  printf '%s' '(while [ $(date +%s) -lt $end ]; do for i in 1 2 3 4 5 6 7 8 9 10; do sh -c "echo x | cat > /dev/null" & done; wait; done) & churn=$!; '
  printf '%s' 'while [ $(date +%s) -lt $end ]; do rm -rf build/s; make -j'"$j"' PXX=/pxx/compiler/pascal26 BUILD=build/s > /tmp/s.log 2>&1; rc=$?; h=$(sha256sum < build/s/rainyday.elf 2> /dev/null); [ $rc = 0 ] && [ "$h" = "$first" ] || { bad=$((bad + 1)); [ -s /root/stress-fail.log ] || { echo "build $n: make rc $rc, hash $h"; grep -naiE "error|fatal|abort|segm|signal|\*\*\*" /tmp/s.log | head -20; tail -5 /tmp/s.log; } > /root/stress-fail.log; [ -e /root/bad.elf ] || cp build/s/rainyday.elf /root/bad.elf 2> /dev/null; [ -e /root/bad.tar ] || tar -cf /root/bad.tar build/s 2> /dev/null; }; n=$((n + 1)); done; wait $churn; sed s/^/STRESSLOG:/ /root/stress-fail.log 2> /dev/null; '
  printf '%s' 'rm -rf build/s; grep -E "MemFree|Slab|KmallocSmall" /proc/meminfo | tr -s " " | sed s/^/STRESSMEM-AFTER:/; '
  printf '%s' 'echo STRESS: $n builds, $bad bad; '
}
kp_on= kp_off=
if [[ ${KPROF:-0} = 1 ]]; then
  kp_on='echo 1 > /proc/kprof;'
  kp_off='echo 0 > /proc/kprof; cat /proc/kprof > /root/kprof.txt;'
fi
KEEP=1 SPACE=600 WAIT=$(( ${WAIT:-900} + ${STRESS_MINUTES:-0} * 60 )) QEMU_EXTRA="-smp ${JOBS:-4} -m 2G ${QEMU_EXTRA:-}" \
  CMDS="apk add make > /dev/null 2>&1; cd /src/kernel && $kp_on t0=\$(date +%s); make -j${JOBS:-4} PXX=/pxx/compiler/pascal26 BUILD=build/k > /tmp/make.log 2>&1; $kp_off echo MAKE-RC=\$? MAKE-SECONDS=\$((\$(date +%s) - t0)); tail -8 /tmp/make.log | sed s/^/MAKE:/; sha256sum build/k/rainyday.elf; $(stress_cmds) sync; echo ALP-DONE" \
  TMPDIR="$work" "$here/alpineboot.sh" "$kernel" "$tree" > "$work/console" 2>&1 || true
grep -aE "MAKE-RC|STRESS:|STRESSLOG:|STRESSMEM|rainyday.elf|ALP-DONE|panic" "$work/console" | grep -v "^alpine-on" || true
disk=$(ls -d "$work"/rainyday-alpine.*/disk.img | head -1)
if [[ ${KPROF:-0} = 1 ]]; then
  debugfs -R "dump /root/kprof.txt ${KPROF_OUT:-$work/kprof.txt}" "$disk" 2> /dev/null
  echo "KPROF: ${KPROF_OUT:-$work/kprof.txt} ($(wc -l < "${KPROF_OUT:-$work/kprof.txt}" 2> /dev/null || echo 0) lines)"
fi
debugfs -R "dump /src/kernel/build/k/rainyday.elf $out" "$disk" 2> /dev/null
debugfs -R "dump /root/bad.tar $work/bad.tar" "$disk" 2> /dev/null && [ -s "$work/bad.tar" ] && echo "STRESS: the first bad build is in $work/bad.tar" || true
if cmp -s "$out" "$work/kernel/build/k/rainyday.elf"; then
  echo "KERNELHOST: the same as the host's build ($(sha256sum < "$out" | cut -c1-16))"
else
  echo "KERNELHOST: DIFFERS from the host's build"
fi
echo "built on Rainyday: $out"
