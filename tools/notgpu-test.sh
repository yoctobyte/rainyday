#!/usr/bin/env bash
# not-gpu (NOT's 3D helper, ticket 0120) on the host, without NOT: virglrenderer on a software GL (softpipe, EGL
# surfaceless), started as NOT starts it (the connection as fd 3), with a Linux GL client standing in for the
# Windows program: user/vgsmoke.c through the host Mesa's virgl over vtest (GALLIUM_DRIVER=virpipe). Both run in
# a bwrap sandbox with no /dev/dri, so no GPU is touched (plexus's belongs to homeai: a lease, asked of poke).
# Checked: the renderer is virgl's, the triangle and the clear read back right, not-gpu ends cleanly.
#   tools/notgpu-test.sh     (builds with tools/virgl-build.sh first)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${VIRGL_OUT:-/scratch/rainyday/us/virgl/out}
"$here/virgl-build.sh" "$out" > /dev/null || exit 1
T=$(mktemp -d "${TMPDIR:-/tmp}/notgpu-test.XXXXXX")
trap 'rm -rf -- "$T"' EXIT
cc -O2 -Wall -o "$T/vgsmoke" "$here/../user/vgsmoke.c" -lEGL -lGLESv2 || exit 1
cat > "$T/shim.py" <<'PY'
import os, socket, subprocess, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(sys.argv[1]); s.listen(1)
c, _ = s.accept()
os.dup2(c.fileno(), 3)
print("not-gpu status", subprocess.call([sys.argv[2]], pass_fds=(3,)), flush=True)
PY
sb=(bwrap --ro-bind / / --dev /dev --proc /proc --bind "$T" "$T" --unshare-pid --die-with-parent)
"${sb[@]}" env LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=softpipe NOTGPU_SOFT=1 timeout 60 \
  python3 -I "$T/shim.py" "$T/s" "$out/not-gpu" > "$T/helper" 2>&1 & h=$!
for _ in $(seq 50); do [[ -S $T/s ]] && break; sleep 0.1; done
"${sb[@]}" env LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=virpipe VTEST_SOCKET_NAME="$T/s" timeout 30 "$T/vgsmoke" > "$T/client" 2>&1
wait $h
cat "$T/client" "$T/helper"
ok=1
grep -q '^vgsmoke: renderer virgl' "$T/client" || { echo "notgpu-test: not through virgl"; ok=0; }
grep -qx 'vgsmoke: ok' "$T/client" || { echo "notgpu-test: wrong pixels"; ok=0; }
grep -qx 'not-gpu status 0' "$T/helper" || { echo "notgpu-test: not-gpu did not end cleanly"; ok=0; }
if ((ok)); then echo "notgpu-test: PASS"; else echo "notgpu-test: FAILED"; exit 1; fi
