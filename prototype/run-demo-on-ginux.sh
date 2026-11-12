#!/usr/bin/env bash
# Gibix demo: boot Ginux, then on it: pxx compiles hello and itself, and a
# pxx-built busybox runs. The console transcript is the screenshot source.
# Programs written at runtime start through musl's ld.so (Ginux execs only
# files from its published root filesystem); the transcript shows that alias.
#   PAYLOAD_DIR  served over HTTP: pxx.tgz, bb.tgz
set -uo pipefail
GINUX=${GINUX:-$HOME/gibix/ginux}
PAYLOAD_DIR=${PAYLOAD_DIR:-$HOME/gibix/payload-demo}
OUT=${OUT:-$HOME/gibix/run-demo.log}
PORT=${PORT:-18765}
STEP_TIMEOUT=${STEP_TIMEOUT:-900}
export TMPDIR=${TMPDIR:-$HOME/gibix/tmp}
volume=$(mktemp "$TMPDIR/vol.XXXXXX")
pidf=$(mktemp "$TMPDIR/pid.XXXXXX")
: >"$OUT"

python3 -m http.server "$PORT" --bind 127.0.0.1 --directory "$PAYLOAD_DIR" >"$TMPDIR/http.log" 2>&1 &
http_pid=$!
cleanup() {
  kill "$http_pid" 2>/dev/null
  [[ -s $pidf ]] && kill "$(cat "$pidf")" 2>/dev/null
  rm -f "$volume" "$pidf"
}
trap cleanup EXIT

panic() { grep -Eq '^GINUX_(BOOT|KERNEL)_PANIC' "$OUT"; }
wait_str() {
  local m=$1 t=${2:-$STEP_TIMEOUT}
  for ((i=0; i<t; i++)); do
    grep -Fq "$m" "$OUT" && return 0
    panic && { echo "PANIC while waiting for $m" >&2; return 1; }
    sleep 1
  done
  echo "TIMEOUT waiting for $m" >&2; return 1
}
# The prompt is "gibix# "; a command is done when one more prompt has appeared.
prompts() { grep -o 'gibix# ' "$OUT" | wc -l; }
cmd() {
  local before; before=$(prompts)
  printf '%s\n' "$1"
  for ((i=0; i<STEP_TIMEOUT; i++)); do
    (( $(prompts) > before )) && { sleep 0.3; return 0; }
    panic && { echo "PANIC in: $1" >&2; return 1; }
    sleep 1
  done
  echo "TIMEOUT in: $1" >&2; return 1
}

dd if=/dev/zero of="$volume" bs=1048576 count=1 2>/dev/null
{
  wait_str 'ginux> ' || exit 1
  printf '%s\n' 'domain new alpine' 'domain set alpine image=alpine:latest init=/bin/sh memory-mib=2048' 'domain start alpine --attach'
  wait_str 'ginux: OCI image ready' || exit 1
  sleep 5
  printf '%s\n' "set +o emacs +o vi 2>/dev/null; export PS1='gibix# '"
  wait_str 'gibix# ' 60 || exit 1
  cmd "cd /tmp && for i in 1 2 3 4 5 6; do wget -q http://10.0.2.2:$PORT/pxx.tgz && wget -q http://10.0.2.2:$PORT/bb.tgz && break; sleep 3; done; tar -xzf pxx.tgz && tar -xzf bb.tgz && rm pxx.tgz bb.tgz; clear" || exit 1
  cmd "/lib/ld-musl-x86_64.so.1 /tmp/bb/busybox uname -a"
  cmd "alias run=/lib/ld-musl-x86_64.so.1   # start a runtime-written program"
  cmd "cd /tmp/pxx && cat hello.pas"
  cmd "run ./pxx --gibix hello.pas hello && run ./hello"
  cmd "date +%T; run ./pxx --gibix compiler/compiler.pas pxx2; date +%T"
  cmd "sha256sum pxx pxx2"
  cmd "cd /tmp/bb && run ./busybox | head -2"
  cmd "run ./busybox ls -l /tmp/pxx"
  cmd "run ./busybox free; run ./busybox df /tmp"
  cmd "printf 'kernel\npxx\nbusybox\npxx\n' | run ./busybox sort | run ./busybox uniq -c"
  cmd "run ./busybox ash -c 'echo \"ash, built by pxx: 6*7 = \$((6*7))\"'"
  printf '%s\n' 'exit 0'
  wait_str 'ginux: Linux init exited cleanly' 120
  printf '%s\n' 'shutdown'
} | GINUX_VOLUME_IMAGE="$volume" GINUX_QEMU_PID_FILE="$pidf" GINUX_MEMORY=${GINUX_MEMORY:-3G} \
    QEMU_ACCEL=${QEMU_ACCEL:-tcg} "$GINUX/tools/qemu/run.sh" >>"$OUT" 2>&1
echo "driver done; transcript in $OUT"
