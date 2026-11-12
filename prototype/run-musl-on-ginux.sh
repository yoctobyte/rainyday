#!/usr/bin/env bash
# Gibix experiment 2: pxx binaries started through Alpine musl ld.so (option 2, no launcher).
# Patterned on ginux/tests/qemu/alpine-shell.sh. Payloads come over HTTP from
# the host (QEMU slirp: guest 10.0.2.2 = host 127.0.0.1).
#   PAYLOAD_DIR   dir served over HTTP (pxx.tgz, busybox)
#   OUT           console transcript
set -uo pipefail
GINUX=${GINUX:-$HOME/gibix/ginux}
PAYLOAD_DIR=${PAYLOAD_DIR:-$HOME/gibix/payload-hi}
OUT=${OUT:-$HOME/gibix/run-musl.log}
PORT=${PORT:-18765}
STEP_TIMEOUT=${STEP_TIMEOUT:-600}      # TCG is slow; per-marker wait (s)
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

# Wait for a marker as a whole line; give up on panic or timeout.
wait_line() {
  local m=$1 t=${2:-$STEP_TIMEOUT}
  for ((i=0; i<t; i++)); do
    grep -Eq "^${m}\\r?\$" "$OUT" && return 0
    grep -Eq '^GINUX_(BOOT|KERNEL)_PANIC' "$OUT" && { echo "PANIC while waiting for $m" >&2; return 1; }
    sleep 1
  done
  echo "TIMEOUT waiting for $m" >&2; return 1
}
wait_str() {
  local m=$1 t=${2:-$STEP_TIMEOUT}
  for ((i=0; i<t; i++)); do
    grep -Fq "$m" "$OUT" && return 0
    grep -Eq '^GINUX_(BOOT|KERNEL)_PANIC' "$OUT" && { echo "PANIC while waiting for $m" >&2; return 1; }
    sleep 1
  done
  echo "TIMEOUT waiting for $m" >&2; return 1
}
# Each step prints a STEP_<name>_RC=<n> line; we wait for it and move on
# whatever the rc, so one failure does not hide the rest.
step() {  # name, command
  printf '%s; printf "STEP_%s_RC=%%s\\n" "$?"\n' "$2" "$1"
  wait_rc "$1" || return 1
}
# The console echoes the typed line, which contains "STEP_x_RC=%s"; only a
# digit after '=' is the real result.
wait_rc() {
  for ((i=0; i<STEP_TIMEOUT; i++)); do
    grep -Eq "STEP_$1_RC=[0-9]" "$OUT" && return 0
    grep -Eq '^GINUX_(BOOT|KERNEL)_PANIC' "$OUT" && { echo "PANIC in step $1" >&2; return 1; }
    sleep 1
  done
  echo "TIMEOUT in step $1" >&2; return 1
}

dd if=/dev/zero of="$volume" bs=1048576 count=1 2>/dev/null
{
  wait_str 'ginux> ' || exit 1
  printf '%s\n' 'domain new alpine' 'domain set alpine image=alpine:latest init=/bin/sh memory-mib=2048' 'domain start alpine --attach'
  wait_str 'ginux: OCI image ready' || exit 1
  sleep 5
  step fetch   "cd /tmp && for i in 1 2 3 4 5 6; do rm -f pxx.tgz; wget -q http://10.0.2.2:$PORT/pxx.tgz && break; echo FETCH_RETRY_\$i; sleep 3; done; tar -xzf pxx.tgz && ls pxx" || exit 1
  M=/lib/ld-musl-x86_64.so.1
  step loader   "ls -la \$(readlink -f $M) && $M --version 2>&1 | head -2"
  step hello    "$M /tmp/pxx/hello"
  step compile  "cd /tmp/pxx && $M ./compiler/pascal26 hello.pas /tmp/h2 && ls -la /tmp/h2"
  step selfhost "cd /tmp/pxx && date && $M ./compiler/pascal26 compiler/compiler.pas /tmp/p2; r=\$?; date; (exit \$r)"
  step selfsha  "sha256sum /tmp/p2"
  printf '%s\n' 'exit 0'
  wait_str 'ginux: Linux init exited cleanly' 120
  printf '%s\n' 'shutdown'
} | GINUX_VOLUME_IMAGE="$volume" GINUX_QEMU_PID_FILE="$pidf" GINUX_MEMORY=${GINUX_MEMORY:-3G} \
    QEMU_ACCEL=${QEMU_ACCEL:-tcg} "$GINUX/tools/qemu/run.sh" >>"$OUT" 2>&1
echo "driver done; transcript in $OUT"
grep -Eo "STEP_[a-z0-9]+_RC=[0-9]+" "$OUT"
