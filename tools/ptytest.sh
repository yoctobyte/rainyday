#!/usr/bin/env bash
# Rainyday's pseudo-terminals as a terminal server uses them (ticket 0092): busybox telnetd on lo,
# busybox's telnet client on a pty of its own (tools/ptyrun.c, a person's terminal), a command typed,
# its output read; telnetd in the foreground, its complaints kept. Also a pty by hand (ptyrun) as before.
#   tools/ptytest.sh KERNEL.elf BUSYBOX      prints "ptytest: PASS" or FAIL
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: ptytest.sh KERNEL BUSYBOX}
bb=${2:?busybox}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-pty.XXXXXX")
[[ ${KEEP:-} == 1 ]] || trap 'chmod -R u+rwX "${work:?}"; rm -rf -- "${work:?}"' EXIT
${CC:-cc} -O2 -static -o "$work/ptyrun" "$here/ptyrun.c" || exit 1
${CC:-cc} -O2 -static -o "$work/ptyprobe" "$here/../user/ptyprobe.c" || exit 1
cat > "$work/run.sh" <<'EOS'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /tmp; mount -t proc proc /proc
ifconfig lo 127.0.0.1 up
printf 'wait $ \nsend echo pty-$((6*7))\\r\nwait pty-42\nsend exit\\r\n' > /tmp/a.in
PS1='$ ' ptyrun /tmp/a.raw /tmp/a.in 15 sh -i; echo "pty: by hand: status $?"
tr -d '\r' < /tmp/a.raw | sed 's/^/pty: by hand> /'
ptyprobe /tmp/probe.child | sed 's/^/pty: /'; sed 's/^/pty: probe child: /' /tmp/probe.child
syslogd -n -O /tmp/syslog & sl=$!
telnetd -F -p 2323 -l /bin/sh 2> /tmp/td.out & td=$!   # (a busybox with standalone telnetd)
sleep 1
kill -0 $td 2>/dev/null || { tcpsvd -v 127.0.0.1 2323 telnetd -l /bin/sh 2>> /tmp/td.out & td=$!; }   # (else inetd's way only)   
sleep 1
printf 'sleep 2000\nsend echo tel-$((6*7))\\r\nwait tel-42\nsleep 300\nsend exit\\r\nsleep 500\n' > /tmp/t.in
ptyrun /tmp/t.raw /tmp/t.in 20 telnet 127.0.0.1 2323; echo "pty: telnet: status $?"
tr -d '\r' < /tmp/t.raw | sed 's/^/pty: telnet> /'
kill $td 2>/dev/null
sed 's/^/pty: telnetd: /' /tmp/td.out; kill $sl 2>/dev/null; sed 's/^/pty: syslog: /' /tmp/syslog
ls -l /dev/ptmx /dev/pts | sed 's/^/pty: dev: /'
echo PTY-DONE
poweroff -f
EOS
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/ptyrun=$work/ptyrun" "bin/ptyprobe=$work/ptyprobe" >/dev/null
timeout 120 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -smp 2 -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot -nic none \
  </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
grep -a '^pty: ' "$work/out"
ok=1
need() { grep -aq -- "$1" "$work/out" || { echo "ptytest: missing: $1"; ok=0; }; }
need '^pty: by hand> .*pty-42'
need '^pty: telnet> .*tel-42'
need '^PTY-DONE'
((ok)) && echo "ptytest: PASS" || { echo "ptytest: FAIL"; exit 1; }
