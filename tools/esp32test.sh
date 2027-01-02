#!/bin/bash
# Rainyday on the ESP32-S3 in QEMU: the tests/xtensa programs, each as /init
# of its own boot (ticket 0014): the 32-bit ABI, mmap, signals, vfork, alloca,
# a stack overrun caught (SIGSEGV), a program reading its own file, vfork + exec, files read in place from
# flash, programs at fixed addresses run from flash; and the shell (BusyBox's
# hush, NOMMU, built by pxx: BB_S3, default the payload's copy) running a
# script, in 16 MB of flash (QEMU only); the network through QEMU's openeth
# (tests/xtensa/net.c: TCP and UDP to a server here, on the loopback, 47071/2).
#   tools/esp32test.sh            (TOOLCHAIN=pxx PXX=...: the kernel built by pxx)
set -uo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-esp32test.XXXXXX")
trap 'rm -r -f "$work"' EXIT
cp kernel/fs/ramfs.c "$work/ramfs.txt"
export UNTIL='rainyday: halted|panic|pid 1 exited|fit in partition'   # (the last: an image too big for the app partition, esp32run.sh's ESP_PARTS)
secs=$([ "${TOOLCHAIN:-gcc}" = pxx ] && echo 60 || echo 30)
pass=0 fail=0
run() {   # NAME, then esp32-exec.sh's arguments
  local t=$1; shift
  SECS=$secs tools/esp32-exec.sh "$@" > "$work/$t.log" 2>&1
  if grep -q "^$t: ok" "$work/$t.log" && ! grep -q "FAIL" "$work/$t.log"; then
    echo "esp32test: $t ok"; pass=$((pass + 1))
  else
    echo "esp32test: $t FAILED:"; tail -5 "$work/$t.log" | sed 's/^/    /'; fail=$((fail + 1))
  fi
}
for t in abi32 mmap signal vfork alloca selfexe stackguard; do
  run $t init=tests/xtensa/$t.c
done
run vforkexec init=tests/xtensa/vforkexec.c init2=tests/xtensa/hello.c
run romfile init=tests/xtensa/romfile.c init2=tests/xtensa/hello.c data="$work/ramfs.txt"
FIXED=1 run fixed init=tests/xtensa/fixed.c init2=tests/xtensa/fixed.c
# the kernel's own self-tests (ktest.c), an idle init meanwhile
for k in kthread rtos osi; do
  if CMDLINE="ktest=$k" UNTIL="ktest: $k (ok|FAILED)|panic|halted" SECS=$secs tools/esp32-exec.sh init=tests/xtensa/idle.c > "$work/k-$k.log" 2>&1 &&
     grep -q "^ktest: $k ok" "$work/k-$k.log"; then
    echo "esp32test: ktest $k ok"; pass=$((pass + 1))
  else
    echo "esp32test: ktest $k FAILED:"; tail -5 "$work/k-$k.log" | sed 's/^/    /'; fail=$((fail + 1))
  fi
done
python3 -I -c '
import socket, threading, sys
t = socket.socket(); t.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); t.bind(("127.0.0.1", 47071)); t.listen(4)
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); u.bind(("127.0.0.1", 47072))
def tcp():
    while True:
        c, _ = t.accept(); c.recv(1000)
        c.sendall(b"HTTP/1.0 200 OK\r\n\r\n" + b"x" * 1600 + b"RAINYDAY-NET\n"); c.close()
def udp():
    while True:
        d, a = u.recvfrom(2000); u.sendto(d.upper(), a)
threading.Thread(target=tcp, daemon=True).start(); threading.Thread(target=udp, daemon=True).start()
sys.stdin.read()' < <(sleep 300) &
srv=$!
CMDLINE="ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off" QEMU_EXTRA="-nic user,model=open_eth" run net init=tests/xtensa/net.c
kill $srv 2>/dev/null
bb=${BB_S3:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/esp32/busybox/busybox-hush-6ee4}
if [ -f "$bb" ]; then
  FLASH=16MB PSRAM=16M run shell init=tests/xtensa/shell.c sh="$bb"
  grep -q '^SHELL-OK' "$work/shell.log" || { echo "esp32test: shell: the script did not finish"; fail=$((fail + 1)); }
else
  echo "esp32test: shell skipped (no $bb)"
fi
echo "esp32test: $pass passed, $fail failed"
(( fail == 0 )) && echo "esp32test: PASS" || { echo "esp32test: FAIL"; exit 1; }
