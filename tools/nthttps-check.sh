#!/usr/bin/env bash
# HTTPS through NOT (ticket 0102): user/nthttps.c's GETs through wininet and winhttp against rulswtest's https-srv,
# in APP mode with NOT's services started as at a real start (APPSTART=1: the DNS Client for localhost, lsass for
# rsaenh's random numbers), rsaenh registered first (as not-register does). The server's certificate is from a
# test CA that NOT is told to trust (NOT_CA_FILE, made new each run); the second port's is from a CA nobody
# trusts, and must be refused. One VM (the lock taken here).
#   tools/nthttps-check.sh KERNEL BUSYBOX     (ROS_SYSTEM32 as rulswtest's; default the ISO's extracted system32)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-https.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
cat > "$w/pre.sh" <<'EOS'
{ timeout -s KILL 60 ./regsvr32.exe /s rsaenh.dll; echo "rsaenh registered $?"
  i=0; while [ $i -lt 30 ] && ! timeout -s KILL 10 ./sc.exe query dnscache 2>/dev/null | grep -q RUNNING; do sleep 2; i=$((i+1)); done
  echo "dns client waited for: $((i * 2)) s"; } > /tmp/bg-pre.out 2>&1   # (sc does not see it running: its names resolve, after a while)
EOS
flock /tmp/rainyday-vm.lock nice -n 10 env APPSTART=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" APPSECS=150 \
  APPDLLS='regsvr32.exe rsaenh.dll atl100.dll schannel.dll mbedtls.dll bcrypt.dll sc.exe' APPFILES="pre.sh=$w/pre.sh" APPPRE='. /tmp/pre.sh' \
  APP='nthttps.exe localhost 8443 8444' "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
for l in 'rulsw: bg-pre.out> rsaenh registered 0' 'rulsw: app status 0' \
         'rulsw: app> nthttps: wininet trusted: got rainyday https ok 8443 (0)' \
         'rulsw: app> nthttps: winhttp trusted: got rainyday https ok 8443, status 200 (0)' \
         'rulsw: app> nthttps: wininet untrusted: failed (12057)' 'rulsw: app> nthttps: winhttp untrusted: failed (12157)'; do
  grep -aqxF "$l" "$w/out" || { echo "nthttps-check: missing: $l"; ok=0; }
done
grep -aq '^rulsw: app https-srv: https-srv: 8443: TLSv1\.2, .*: GET / HTTP/1\.1$' "$w/out" || { echo "nthttps-check: no GET on 8443"; ok=0; }
grep -aq '^rulsw: app https-srv: https-srv: 8444: ' "$w/out" || { echo "nthttps-check: nobody came to 8444"; ok=0; }
if grep -aq '^rulsw: app https-srv: https-srv: 8444: .*GET' "$w/out"; then   # (TLS 1.2: the client checks the certificate
  echo "nthttps-check: a request sent to the rogue server"; ok=0                    #  after the handshake, then hangs up: no request)
fi
grep -a 'nthttps:\|https-srv:' "$w/out"
if ((ok)); then echo "nthttps-check: PASS"; else echo "nthttps-check: FAILED"; exit 1; fi
