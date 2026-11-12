#!/usr/bin/env bash
# Gibix experiment 1: pxx-built binaries on Ginux, inside an Alpine domain.
# Patterned on ginux/tests/qemu/alpine-shell.sh. Payloads come over HTTP from
# the host (QEMU slirp: guest 10.0.2.2 = host 127.0.0.1).
#   PAYLOAD_DIR   dir served over HTTP (pxx.tgz, busybox)
#   OUT           console transcript
set -uo pipefail
GINUX=${GINUX:-$HOME/gibix/ginux}
PAYLOAD_DIR=${PAYLOAD_DIR:-$HOME/gibix/payload-pxx}
OUT=${OUT:-$HOME/gibix/run-pxx.log}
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
  step fetch   "cd /tmp && wget -q http://10.0.2.2:$PORT/pxx.tgz && tar -xzf pxx.tgz && ls pxx" || exit 1
  step hello   "/tmp/pxx/hello"
  step compile "cd /tmp/pxx && ./compiler/pascal26 hello.pas /tmp/h2"
  step h2      "/tmp/h2"
  if [[ -f $PAYLOAD_DIR/busybox ]]; then
    step bbfetch "cd /tmp && wget -q http://10.0.2.2:$PORT/busybox && chmod +x busybox && mkdir -p bb && ln -sf /tmp/busybox bb/busybox"
    step bbecho  "/tmp/bb/busybox echo BB_ECHO_OK"
    step bbls    "/tmp/bb/busybox ls -la /tmp/pxx | /tmp/bb/busybox head -3"
    step bbsort  "printf 'c\\nb\\na\\n' | /tmp/bb/busybox sort | /tmp/bb/busybox tr '\\n' ' '"
    step bbsha   "/tmp/bb/busybox sha256sum /tmp/pxx/compiler/pascal26"
    step bbsh    "/tmp/bb/busybox sh -c 'x=\$((6*7)); echo BB_SH_\$x; /tmp/bb/busybox true'"
    step bbfind  "/tmp/bb/busybox find /tmp/pxx/lib -name '*.pas' | /tmp/bb/busybox wc -l"
    step bbwget  "/tmp/bb/busybox wget -q -O /tmp/bbw http://10.0.2.2:$PORT/pxx.tgz && /tmp/bb/busybox cmp /tmp/bbw /tmp/pxx.tgz && echo BB_WGET_SAME"
    step bbdate  "/tmp/bb/busybox date; /tmp/bb/busybox uname -a; /tmp/bb/busybox ps | /tmp/bb/busybox head -3"
  fi
  step selfhost "cd /tmp/pxx && time ./compiler/pascal26 compiler/compiler.pas /tmp/p2"
  step selfsha  "sha256sum /tmp/p2 /tmp/pxx/compiler/pascal26"
  step round2   "cd /tmp/pxx && /tmp/p2 hello.pas /tmp/h3 && /tmp/h3"
  printf '%s\n' 'exit 0'
  wait_str 'ginux: Linux init exited cleanly' 120
  printf '%s\n' 'shutdown'
} | GINUX_VOLUME_IMAGE="$volume" GINUX_QEMU_PID_FILE="$pidf" GINUX_MEMORY=${GINUX_MEMORY:-3G} \
    QEMU_ACCEL=${QEMU_ACCEL:-tcg} "$GINUX/tools/qemu/run.sh" >>"$OUT" 2>&1
echo "driver done; transcript in $OUT"
grep -Eo "STEP_[a-z0-9]+_RC=[0-9]+" "$OUT"
