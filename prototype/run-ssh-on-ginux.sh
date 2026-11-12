#!/usr/bin/env bash
# Gibix probe 3: Alpine's dropbear on Ginux, ssh in from the host through a
# QEMU port forward. dropbear comes from `apk add`, so it lives in the overlay
# and is started through musl's ld.so (Ginux execs only published-rootfs files).
#   PAYLOAD_DIR  served over HTTP: pxx.tgz, authorized_keys
#   SSH_PORT     host port forwarded to guest :22
set -uo pipefail
GINUX=${GINUX:-$HOME/gibix/ginux}
PAYLOAD_DIR=${PAYLOAD_DIR:-$HOME/gibix/payload-hi}
OUT=${OUT:-$HOME/gibix/run-ssh.log}
PORT=${PORT:-18765}
SSH_PORT=${SSH_PORT:-2222}
STEP_TIMEOUT=${STEP_TIMEOUT:-600}
HOLD=${HOLD:-0}            # seconds to keep the guest up after the probe (for a screenshot)
export TMPDIR=${TMPDIR:-$HOME/gibix/tmp}
KEY=$TMPDIR/gibix_ssh_key
[[ -f $KEY ]] || ssh-keygen -q -t ed25519 -N '' -f "$KEY"
cp "$KEY.pub" "$PAYLOAD_DIR/authorized_keys"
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

wait_str() {
  local m=$1 t=${2:-$STEP_TIMEOUT}
  for ((i=0; i<t; i++)); do
    grep -Fq "$m" "$OUT" && return 0
    grep -Eq '^GINUX_(BOOT|KERNEL)_PANIC' "$OUT" && { echo "PANIC while waiting for $m" >&2; return 1; }
    sleep 1
  done
  echo "TIMEOUT waiting for $m" >&2; return 1
}
step() {
  printf '%s; printf "STEP_%s_RC=%%s\\n" "$?"\n' "$2" "$1"
  for ((i=0; i<STEP_TIMEOUT; i++)); do
    grep -Eq "STEP_$1_RC=[0-9]" "$OUT" && return 0
    grep -Eq '^GINUX_(BOOT|KERNEL)_PANIC' "$OUT" && { echo "PANIC in step $1" >&2; return 1; }
    sleep 1
  done
  echo "TIMEOUT in step $1" >&2; return 1
}
SSH=(ssh -p "$SSH_PORT" -i "$KEY" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no
     -o UserKnownHostsFile=/dev/null -o ConnectTimeout=60 -o LogLevel=ERROR root@127.0.0.1)

dd if=/dev/zero of="$volume" bs=1048576 count=1 2>/dev/null
M=/lib/ld-musl-x86_64.so.1
{
  wait_str 'ginux> ' || exit 1
  printf '%s\n' 'domain new alpine' 'domain set alpine image=alpine:latest init=/bin/sh memory-mib=2048' 'domain start alpine --attach'
  wait_str 'ginux: OCI image ready' || exit 1
  sleep 5
  step fetch "cd /tmp && for i in 1 2 3 4 5 6; do rm -f pxx.tgz; wget -q http://10.0.2.2:$PORT/pxx.tgz && break; echo FETCH_RETRY_\$i; sleep 3; done; tar -xzf pxx.tgz && ls pxx"
  # apk's HTTPS fails inside Ginux ("TLS: unspecified error"), so the host
  # serves Alpine's dropbear + zlib + utmps-libs + skalibs-libs, unpacked.
  step apk   "mkdir -p /tmp/db && cd /tmp/db && wget -q http://10.0.2.2:$PORT/dropbear.tgz && tar -xzf dropbear.tgz && ls -la /tmp/db /tmp/db/lib && cd /tmp"
  step keys  "mkdir -p /root/.ssh /etc/dropbear && chmod 700 /root/.ssh && wget -q -O /root/.ssh/authorized_keys http://10.0.2.2:$PORT/authorized_keys && chmod 600 /root/.ssh/authorized_keys && grep ^root: /etc/shadow"
  step unlock "sed -i 's/^root:[!*]*:/root::/' /etc/shadow; grep ^root: /etc/shadow"
  step sshd  "(LD_LIBRARY_PATH=/tmp/db/lib $M /tmp/db/dropbear -R -F -E -p 0.0.0.0:22 >/tmp/dropbear.log 2>&1 &); sleep 3; cat /tmp/dropbear.log"
  step ncl "(echo NC_FROM_GINUX | nc -l -p 2201 >/tmp/nc.log 2>&1 &); sleep 2; ls -la /tmp/nc.log"
  timeout 30 nc -w 10 127.0.0.1 $((SSH_PORT+1)) </dev/null >"$TMPDIR/nc-host.log" 2>&1; echo "nc rc=$?" >>"$TMPDIR/nc-host.log"
  # From the host side.
  {
    echo "=== HOST: ${SSH[*]} ..."
    for i in 1 2 3; do
      timeout 120 "${SSH[@]}" "uname -a; id; echo; /lib/ld-musl-x86_64.so.1 /tmp/pxx/hello; echo SSH_HELLO_RC=\$?" && break
      echo "SSH_RETRY_$i"; sleep 5
    done
    echo "=== HOST done"
  } >"$TMPDIR/ssh-host.log" 2>&1
  printf 'echo HOST_SSH_FINISHED\n'
  wait_str HOST_SSH_FINISHED 60
  step dlog "cat /tmp/dropbear.log"
  [[ $HOLD -gt 0 ]] && sleep "$HOLD"
  printf '%s\n' 'exit 0'
  wait_str 'ginux: Linux init exited cleanly' 120
  printf '%s\n' 'shutdown'
} | GINUX_VOLUME_IMAGE="$volume" GINUX_QEMU_PID_FILE="$pidf" GINUX_MEMORY=${GINUX_MEMORY:-3G} \
    GINUX_QEMU_HOSTFWD="tcp:127.0.0.1:$SSH_PORT-:22,hostfwd=tcp:127.0.0.1:$((SSH_PORT+1))-:2201" \
    QEMU_ACCEL=${QEMU_ACCEL:-tcg} "$GINUX/tools/qemu/run.sh" >>"$OUT" 2>&1
echo "driver done; transcript in $OUT"
grep -Eo "STEP_[a-z0-9]+_RC=[0-9]+" "$OUT"
echo "--- host nc:"; cat "$TMPDIR/nc-host.log"
echo "--- host ssh:"; cat "$TMPDIR/ssh-host.log"
