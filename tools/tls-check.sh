#!/usr/bin/env bash
# Static TLS of a DLL loaded later (ticket 0128): user/nttls.c with nttlsdll.dll (clang: the MSVC TLS model) in
# rulswtest's VM, with Rainyday's patched ntdll (not/reactos/0022: PATCHED_NTDLL=1, ROS_PATCHED); then the same
# with NOT refusing ProcessTlsInformation (NOT_TLS_INFO=0): ntdll's fallback, this thread and later ones only.
#   tools/tls-check.sh KERNEL BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-tls.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
[[ -f $ROS_PATCHED/ntdll.dll ]] || { echo "tls-check: no patched ntdll (tools/ros-build.sh)"; exit 1; }
clang --target=x86_64-w64-windows-gnu --sysroot=/usr/x86_64-w64-mingw32 -O2 -c -o "$w/nttlsdll.o" "$here/../user/nttlsdll.c" || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -shared -s -o "$w/nttlsdll.dll" "$w/nttlsdll.o" || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/nttls.exe" "$here/../user/nttls.c" || exit 1
run() {   # NAME APP [ENV...]
  local name=$1 app=$2; shift 2
  flock /tmp/rainyday-vm.lock nice -n 10 env ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" PATCHED_NTDLL=1 "$@" \
    APPSECS=20 APP="$app" APPFILES="nttls.exe=$w/nttls.exe nttlsdll.dll=$w/nttlsdll.dll" \
    APPPRE='cp /tmp/nttls.exe /tmp/nttlsdll.dll .' "$here/rulswtest.sh" "$KERNEL" "$BUSYBOX" > "$w/$name" 2>&1
  grep -a 'rulsw: app status\|rulsw: app> nttls' "$w/$name"
}
KERNEL=$1 BUSYBOX=$2
fail=0
run full nttls.exe
grep -aq '^rulsw: app> nttls: static TLS of a DLL loaded later right' "$w/full" || { echo "tls-check: the full way wrong"; fail=1; }
run fallback 'nttls.exe fallback' NOT_TLS_INFO=0
grep -aq '^rulsw: app> nttls: the fallback right' "$w/fallback" || { echo "tls-check: the fallback wrong"; fail=1; }
[[ $fail == 0 ]] && echo "tls-check: PASS" || echo "tls-check: FAILED"
exit $fail
