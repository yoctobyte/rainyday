#!/usr/bin/env bash
# A Windows program's window on a real X server, on Rainyday (ticket 0084,
# M4 step 6): Alpine's graphics root (tools/gfxroot.sh) with Xorg on
# drmhost (as tools/westontest.sh), plus NOT, its X11 helper not-x11 and
# ReactOS's DLLs; NOT_DISPLAY=x11 and user/ntpaint.c, which paints a white
# window with a red rectangle and holds it. QEMU's screendump must show
# it: the client area white, the rectangle red, where the window was put
# (Xorg without a window manager: at 0,0; the classic frame: client at 4,22).
#   tools/notxtest.sh KERNEL.elf [DRMHOST]
#   GFXROOT=dir   the root (default ~/.cache/rainyday-gfx/root)
#   ROS_SYSTEM32 / ROS_ISO   ReactOS's files (as tools/rulswtest.sh)
#   KEEP=1        keep the work directory (console, screen dump)
set -uo pipefail
for v in $(compgen -e | grep '^NNT'); do n=NOT${v#NNT}; [[ -n ${!n+x} ]] || export "$n=${!v}"; done   # (the names before 2026-12-08)
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") host=${2:-$here/../drivers/gpu/build/drmhost}
root=${GFXROOT:-$HOME/.cache/rainyday-gfx/root}
[[ -x $root/usr/libexec/Xorg || -x $root/usr/bin/Xorg ]] || { echo "notxtest: no graphics root at $root (tools/gfxroot.sh)"; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-notx.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "notxtest: kept $work" || { chmod -R u+rwX "$work"; rm -rf -- "$work"; }' EXIT
CC="gcc -O2 -Wall -static"
b=$work/b; mkdir -p "$b"
$CC -I"$here/../include/uapi" -o "$b/not" "$here"/../not/not.c "$here"/../not/nt_*.c -lm || exit 1
${CC/-static/-static-pie} -I"$here/../include/uapi" -o "$b/peload" "$here/../not/peload.c" || exit 1
# (static here: the root has no musl libxcb build; the helper itself is any X client)
$CC -I"$here/../not" -o "$b/not-x11" "$here/../not/not-x11.c" -lxcb-shape -lxcb-shm -lxcb-xfixes -lxcb -lXau -lXdmcp || exit 1
$CC -o "$b/xclipmini" "$here/xclipmini.c" -lxcb -lXau -lXdmcp || exit 1
x86_64-w64-mingw32-gcc -O2 -Wall -o "$b/ntpaint.exe" "$here/../user/ntpaint.c" -luser32 -lgdi32 -lkernel32 || exit 1
ros_files=(ntdll.dll kernel32.dll c_1252.nls c_437.nls l_intl.nls c_20127.nls msvcrt.dll ntdll_vista.dll kernel32_vista.dll
           user32.dll gdi32.dll advapi32.dll advapi32_vista.dll rpcrt4.dll ws2_32.dll ws2help.dll shlwapi.dll)
ros=${ROS_SYSTEM32:-}
iso=${ROS_ISO:-$(ls /data/vm/reactos/reactos-livecd-*-x64-*.iso 2>/dev/null | head -1)}
sxs=${ROS_SYSTEM32:+$ROS_SYSTEM32/../winsxs/manifests}
if [[ -z $ros && -n $iso && -f $iso ]]; then
  ros=$work/ros sxs=$work/sxs
  7z e -y -o"$ros" "$iso" "${ros_files[@]/#/reactos/system32/}" >/dev/null || exit 1
  7z e -y -o"$sxs" "$iso" 'reactos/winsxs/manifests/*' >/dev/null || sxs=
fi
[[ -n $ros ]] || { echo "notxtest: no ReactOS files (ROS_SYSTEM32 or ROS_ISO)"; exit 2; }
tree=$work/tree
cp -a "$root" "$tree"
install -m 755 "$host" "$tree/bin/drmhost"
install -D -m 755 "$b/not" "$tree/bin/not"
install -D -m 755 "$b/peload" "$tree/usr/lib/not/peload"
install -D -m 755 "$b/not-x11" "$tree/usr/lib/not/not-x11"
install -D -m 755 "$b/ntpaint.exe" "$tree/bin/ntpaint.exe"
install -D -m 755 "$b/xclipmini" "$tree/bin/xclipmini"
mkdir -p "$tree/share"; python3 - "$tree/share/clip.png" <<'EOP' || exit 1   # (the host's image: 40x30, x*6 y*8 100; zlib's own coding)
import sys, zlib, struct
w, h = 40, 30
raw = b''.join(b'\0' + b''.join(bytes((x * 6, y * 8, 100)) for x in range(w)) for y in range(h))
c = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
open(sys.argv[1], 'wb').write(b'\x89PNG\r\n\x1a\n' + c(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                              c(b'IDAT', zlib.compress(raw, 9)) + c(b'IEND', b''))
EOP
s32=$tree/usr/lib/not/c/ReactOS/system32; mkdir -p "$s32" "$tree/var/lib/not"
for f in "${ros_files[@]}"; do cp "$ros/$f" "$s32/" || exit 1; done
[[ -n ${sxs:-} && -d $sxs ]] && { mkdir -p "$tree/usr/lib/not/c/ReactOS/winsxs/manifests"; cp "$sxs"/*.manifest "$tree/usr/lib/not/c/ReactOS/winsxs/manifests/"; }
cp "$here/../not/registry/machine.reg" "$here/../not/registry/user.reg" "$tree/var/lib/not/"
cat > "$tree/sbin/notxinit" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t tmpfs tmp /tmp
mount -t tmpfs run /run
fc-cache -f >/dev/null 2>&1
/bin/drmhost > /tmp/drmhost.log 2>&1 &
i=0; while [ ! -e /dev/dri/card0 ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
mkdir -p /etc/X11 /tmp/.X11-unix && chmod 1777 /tmp/.X11-unix
cat > /etc/X11/xorg.conf <<X
Section "ServerFlags"
  Option "AutoAddDevices" "false"
EndSection
Section "Device"
  Identifier "card"
  Driver "modesetting"
  Option "kmsdev" "/dev/dri/card0"
EndSection
X
Xorg :0 -nolisten tcp -noreset -background none vt2 -logfile /tmp/Xorg.log > /tmp/Xorg.out 2>&1 &
x=$!
i=0; while [ ! -e /tmp/.X11-unix/X0 ] && kill -0 $x 2>/dev/null && [ $i -lt 200 ]; do sleep 0.1; i=$((i + 1)); done
if [ -e /tmp/.X11-unix/X0 ]; then echo "notx: xorg up"; else echo "notx: xorg gone"; tail -20 /tmp/Xorg.out | sed 's/^/xorg: /'; fi
export DISPLAY=:0
NOT_DISPLAY=x11 not > /tmp/not.log 2>&1 &
i=0; while ! grep -q ready /tmp/not.log && [ $i -lt 250 ]; do sleep 0.1; i=$((i + 1)); done
ps | grep -q '[n]ot-x11' && echo "notx: not-x11 running"
timeout 60 ntpaint.exe 25 > /tmp/paint.out 2>&1 &
p=$!
i=0; while ! grep -q holding /tmp/paint.out && [ $i -lt 200 ]; do sleep 0.1; i=$((i + 1)); done
sed 's/^/notx: /' /tmp/paint.out
sleep 2
echo "notx: screen please"
i=0; while [ ! -e /tmp/dumped ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
sleep 5
wait $p; echo "notx: ntpaint status $?"
xclipmini set "$(printf 'from the host\nline 2 \303\244')" > /dev/null &   # (the clipboard both ways: a host program's text)
sleep 1
timeout 30 ntpaint.exe clip > /tmp/clip.out 2>&1; sed 's/^/notx: /' /tmp/clip.out
sleep 1
echo "notx: host clip [$(xclipmini get | tr '\n' '|')]"
xclipmini setimg /share/clip.png > /dev/null &   # (an image both ways: a host program's PNG; ours stored, its bytes plain)
sleep 1
timeout 30 ntpaint.exe clipimg > /tmp/clipimg.out 2>&1; sed 's/^/notx: /' /tmp/clipimg.out
sleep 1
xclipmini get image/png > /tmp/o.png
echo "notx: host image $(od -An -tx1 -j 16 -N 8 /tmp/o.png | tr -d ' \n') $(od -An -tx1 -j 48 -N 4 /tmp/o.png | tr -d ' \n')"
grep -v 'ros: ' /tmp/not.log | sed 's/^/notx: log: /' | tail -30   # (NOT's own lines; ReactOS's debug output left out)
grep -E '\(EE\)' /tmp/Xorg.log | head -5 | sed 's/^/xorg: /'
echo NOTX-DONE
poweroff -f
EOF
chmod 755 "$tree/sbin/notxinit"
size=$(( $(du -sm "$tree" | cut -f1) + 128 ))
mke2fs -q -t ext2 -O ^dir_index -d "$tree" "$work/disk.img" "${size}M"
(cd "$tree" && find . -mindepth 1 | sed 's|^\.||') |
  awk '{ printf "sif \"%s\" uid 0\nsif \"%s\" gid 0\n", $0, $0 }' > "$work/chown.dbg"
printf 'sif / uid 0\nsif / gid 0\n' >> "$work/chown.dbg"
debugfs -w -f "$work/chown.dbg" "$work/disk.img" > /dev/null 2>&1
chmod -R u+rwX "$tree"; rm -rf -- "$tree"
mon=$work/mon
timeout 300 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 1G -smp 2 -kernel "$kernel" \
  -drive file="$work/disk.img",format=raw,if=virtio -serial "file:$work/console" -display none -no-reboot \
  -vga none -device bochs-display -monitor "unix:$mon,server,nowait" -nic none \
  -append "root=/dev/vda init=/sbin/notxinit vfio-pci.ids=1234:1111 ${CMDLINE:-}" </dev/null >/dev/null 2>&1 &
q=$!
shot=$work/screen.ppm
for _ in $(seq 1 2800); do
  grep -aq '^NOTX-DONE' "$work/console" 2>/dev/null && break
  kill -0 $q 2>/dev/null || break
  if [[ ! -e $shot ]] && grep -aq '^notx: screen please' "$work/console" 2>/dev/null; then
    python3 -I - "$mon" "$shot" <<'EOP'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(5)
time.sleep(0.2); s.recv(4096)
s.sendall(("screendump %s\n" % sys.argv[2]).encode()); time.sleep(1); s.recv(4096)
EOP
  fi
  sleep 0.1
done
wait $q 2>/dev/null
tr -d '\r' < "$work/console" | grep -a '^notx\|^xorg' | sed 's/^/  /'
ok=1
need() { tr -d '\r' < "$work/console" | grep -aq "$1" || { echo "notxtest: missing: $1"; ok=0; }; }
need '^notx: xorg up'
need '^notx: not-x11 running'
need '^notx: ntpaint: the background white, the rectangle red, its edges exact'
need '^notx: ntpaint status 0'
need '^notx: ntpaint: clip got \[from the host\\r\\nline 2 ä\]'   # (the host's text in a Windows program, CR LF lines)
need '^notx: host clip \[from windows|zwei ü|\]'                  # (and its text in the host's clipboard)
need '^notx: ntpaint: clipimg dib 40x30 top left 000064 bottom right eae864$'   # (the host's PNG as CF_DIB)
need '^notx: ntpaint: clipimg bitmap 40x30$'                       # (and as CF_BITMAP, made from it)
need '^notx: host image 0000000300000002 00010203$'                # (a Windows bitmap as image/png: 3x2, 1,2,3 first)
# the screen: client area at 4,22 (the window at 0,0); white at client 5,5, red at 20,20 and 49,29, white at 50,30
if [[ -f $shot ]]; then
  r=$(python3 -I - "$shot" <<'EOP'
import sys
d = open(sys.argv[1], 'rb').read()
parts = d.split(b'\n', 3)
w, h = map(int, parts[1].split()); px = parts[3]
def at(x, y):
    i = 3 * (y * w + x); return '%02x%02x%02x' % tuple(px[i:i + 3])
print(w, h, at(4 + 5, 22 + 5), at(4 + 20, 22 + 20), at(4 + 49, 22 + 29), at(4 + 50, 22 + 30))
EOP
)
  echo "notxtest: screen $r"
  [[ $(echo $r | cut -d' ' -f3-) == "ffffff ff0000 ff0000 ffffff" ]] || { echo "notxtest: the window is not on the screen as drawn"; ok=0; }
else
  echo "notxtest: no screen dump"; ok=0
fi
[[ $ok == 1 ]] && echo "notxtest: PASS" || { echo "notxtest: FAILED"; exit 1; }
