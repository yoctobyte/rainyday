#!/usr/bin/env bash
# RULSW M0 (ticket 0083): NNT (nnt/nnt.c) holds /dev/rulsw; user/rulswtest
# enters NT mode and makes raw NT system calls (ReactOS's numbers):
# NtWriteFile delegated to write() on its own buffer, a bad handle, an
# unimplemented call, a bad buffer, NtTerminateProcess with 42. Also: no
# NNT, no entering (ENXIO). M1: a PE (user/ntraw.c, mingw, no imports)
# run directly (exec sees MZ and runs nnt/peload) and through peload:
# its TEB (gs), PEB (rcx, gs:0x60), image base, exit status 7.
#   tools/rulswtest.sh KERNEL.elf BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-rulsw.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
CC=${RULSWCC:-gcc -O2 -Wall -static}
$CC -I"$here/../include/uapi" -o "$work/nnt" "$here/../nnt/nnt.c" || exit 1
$CC -I"$here/../include/uapi" -o "$work/rulswtest" "$here/../user/rulswtest.c" || exit 1
$CC -I"$here/../include/uapi" -o "$work/peload" "$here/../nnt/peload.c" || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -e ntmain \
  -Wl,--subsystem,console -o "$work/ntraw.exe" "$here/../user/ntraw.c" || exit 1
cat > "$work/run.sh" <<'EOS'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /tmp
mount -t proc proc /proc
rulswtest 2>&1 | sed 's/^/rulsw: without nnt: /'
nnt > /tmp/nnt.log 2>&1 &
i=0; while ! grep -q ready /tmp/nnt.log && [ $i -lt 50 ]; do usleep 100000; i=$((i+1)); done
rulswtest; echo "rulsw: exit $?"
ntraw.exe | sed "s/^/rulsw: /"
ntraw.exe; echo "rulsw: ntraw.exe direct exit $?"
/usr/lib/nnt/peload /bin/ntraw.exe > /tmp/pe.out; echo "rulsw: peload exit $?"; sed 's/^/rulsw: via peload: /' /tmp/pe.out
PELOAD_RELOCATE=1 ntraw.exe > /tmp/pe2.out; echo "rulsw: relocated exit $?"; sed 's/^/rulsw: relocated: /' /tmp/pe2.out
sed 's/^/rulsw: log: /' /tmp/nnt.log
echo RULSW-DONE
poweroff -f
EOS
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/nnt=$work/nnt" "bin/rulswtest=$work/rulswtest" "bin/ntraw.exe=$work/ntraw.exe" "usr/lib/nnt/peload=$work/peload" >/dev/null
timeout 120 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -smp 2 -m 256M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot -nic none \
  </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^rulsw:' "$c"
ok=1
need() { grep -aq "$1" "$c" || { echo "rulswtest: missing: $1"; ok=0; }; }
need '^rulsw: without nnt: rulsw: PR_RULSW_ENTER: No such device or address$'
need '^rulsw: hello from an NT process$'
need '^rulsw: NtWriteFile status 0, iosb 0 32$'
need '^rulsw: NtClose of a bad handle 0xc0000008$'
need '^rulsw: NtYieldExecution 0xc0000002$'
need '^rulsw: NtWriteFile of a bad buffer 0xc0000185$'
need '^rulsw: exit 42$'
need '^rulsw: log: nnt: not implemented: NtYieldExecution (288)$'
need '^rulsw: ntraw: hello from a PE$'
need '^rulsw: ntraw: TEB ok$'
need '^rulsw: ntraw: PEB in rcx and gs:0x60 ok$'
need '^rulsw: ntraw: image base ok$'
need '^rulsw: ntraw.exe direct exit 7$'
need '^rulsw: peload exit 7$'
need '^rulsw: via peload: ntraw: TEB ok$'
need '^rulsw: relocated exit 7$'
need '^rulsw: relocated: ntraw: image base ok$'
need '^RULSW-DONE'
grep -aq 'NtTerminateProcess returned' "$c" && { echo "rulswtest: NtTerminateProcess returned"; ok=0; }
[[ $ok == 1 ]] && echo "rulswtest: PASS" || { echo "rulswtest: FAILED"; exit 1; }
