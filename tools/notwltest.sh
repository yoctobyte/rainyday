#!/usr/bin/env bash
# A Windows program's window on a Wayland compositor, on Rainyday (ticket
# 0084, M4): Alpine's graphics root (tools/gfxroot.sh) with weston on
# drmhost (as tools/westontest.sh), plus NOT, its Wayland helper not-wl
# (static, its own wire protocol) and ReactOS's DLLs; NOT_DISPLAY=wl and
# user/ntpaint.c, which paints a white window with a red rectangle and
# holds it. QEMU's screendump must show it wherever weston put it: the red
# rectangle 40 x 20, white around it.
#   tools/notwltest.sh KERNEL.elf [DRMHOST]
#   GFXROOT=dir   the root (default ~/.cache/rainyday-gfx/root)
#   ROS_SYSTEM32 / ROS_ISO   ReactOS's files (as tools/rulswtest.sh)
#   KEEP=1        keep the work directory (console, screen dump)
set -uo pipefail
export NOT_PORTAL=0   # (never the session's desktop portal: 0122)
export NOT_PRINT_CUPS=0   # (never the host's printers: 0137)
for v in $(compgen -e | grep '^NNT'); do n=NOT${v#NNT}; [[ -n ${!n+x} ]] || export "$n=${!v}"; done   # (the names before 2026-12-08)
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") host=${2:-$here/../drivers/gpu/build/drmhost}
root=${GFXROOT:-$HOME/.cache/rainyday-gfx/root}
[[ -x $root/usr/bin/weston ]] || { echo "notwltest: no graphics root at $root (tools/gfxroot.sh)"; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-notwl.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "notwltest: kept $work" || { chmod -R u+rwX "$work"; rm -rf -- "$work"; }' EXIT
CC="gcc -O2 -Wall -static"
b=$work/b; mkdir -p "$b"
$CC -I"$here/../include/uapi" -o "$b/not" "$here"/../not/not.c "$here"/../not/nt_*.c -lm || exit 1
${CC/-static/-static-pie} -I"$here/../include/uapi" -o "$b/peload" "$here/../not/peload.c" || exit 1
$CC -I"$here/../not" -o "$b/not-wl" "$here/../not/not-wl.c" || exit 1
$CC -I"$here/../not" -o "$b/not-wl-test" "$here/not-wl-test.c" || exit 1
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
[[ -n $ros ]] || { echo "notwltest: no ReactOS files (ROS_SYSTEM32 or ROS_ISO)"; exit 2; }
tree=$work/tree
cp -a "$root" "$tree"
install -m 755 "$host" "$tree/bin/drmhost"
install -D -m 755 "$b/not" "$tree/bin/not"
install -D -m 755 "$b/peload" "$tree/usr/lib/not/peload"
install -D -m 755 "$b/not-wl" "$tree/usr/lib/not/not-wl"
install -D -m 755 "$b/not-wl-test" "$tree/bin/not-wl-test"
cat > "$tree/bin/test-chooser" <<'EOC'
#!/bin/sh
case $(head -1 "$CHOOSER_MODE") in cancel) exit 1;; *) cat "$CHOOSER_MODE"; exit 0;; esac
EOC
chmod 755 "$tree/bin/test-chooser"
install -D -m 755 "$b/ntpaint.exe" "$tree/bin/ntpaint.exe"
s32=$tree/usr/lib/not/c/ReactOS/system32; mkdir -p "$s32" "$tree/var/lib/not"
for f in "${ros_files[@]}"; do cp "$ros/$f" "$s32/" || exit 1; done
[[ -n ${sxs:-} && -d $sxs ]] && { mkdir -p "$tree/usr/lib/not/c/ReactOS/winsxs/manifests"; cp "$sxs"/*.manifest "$tree/usr/lib/not/c/ReactOS/winsxs/manifests/"; }
cp "$here/../not/registry/machine.reg" "$here/../not/registry/user.reg" "$tree/var/lib/not/"
cat > "$tree/sbin/notwlinit" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t tmpfs tmp /tmp
mount -t tmpfs run /run
mkdir -p /run/xdg && chmod 700 /run/xdg
export XDG_RUNTIME_DIR=/run/xdg
fc-cache -f >/dev/null 2>&1
/bin/drmhost > /tmp/drmhost.log 2>&1 &
i=0; while [ ! -e /dev/dri/card0 ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
udevd --daemon > /dev/null 2>&1; udevadm trigger --action=add > /dev/null 2>&1; udevadm settle -t 10   # (libinput's devices: the PS/2 keyboard, so a seat with a keyboard: the clipboard's selection goes to its focus)
ls /dev/input 2>&1 | tr '\n' ' ' | sed 's/^/notwl: input: /'; echo
for e in /dev/input/event0 /dev/input/event1; do udevadm info "$e" 2>&1 | head -12 | tr '\n' ' ' | sed "s|^|notwl: input: $e: |"; echo; done
seatd -g video > /tmp/seatd.log 2>&1 &
sleep 1
export LIBSEAT_BACKEND=seatd
weston --backend=drm --renderer=pixman --continue-without-input --socket=wayland-1 --log=/tmp/weston.log &
w=$!
i=0; while [ ! -e /run/xdg/wayland-1 ] && kill -0 $w 2>/dev/null && [ $i -lt 200 ]; do sleep 0.1; i=$((i + 1)); done
sleep 3
if [ -e /run/xdg/wayland-1 ]; then echo "notwl: weston up"; else echo "notwl: weston gone"; tail -20 /tmp/weston.log | sed 's/^/weston: /'; fi
export WAYLAND_DISPLAY=wayland-1
NOT_DISPLAY=wl not > /tmp/not.log 2>&1 &
echo $! > /tmp/not.pid
i=0; while ! grep -q ready /tmp/not.log && [ $i -lt 250 ]; do sleep 0.1; i=$((i + 1)); done
ps | grep -q '[n]ot-wl' && echo "notwl: not-wl running"
timeout 60 ntpaint.exe 25 > /tmp/paint.out 2>&1 &
p=$!
i=0; while ! grep -q holding /tmp/paint.out && [ $i -lt 200 ]; do sleep 0.1; i=$((i + 1)); done
sed 's/^/notwl: /' /tmp/paint.out
sleep 3
echo "notwl: screen please"
i=0; while [ ! -e /tmp/dumped ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
sleep 5
wait $p; echo "notwl: ntpaint status $?"
kill $(cat /tmp/not.pid) 2>/dev/null; sleep 1
echo "notwl: the helper alone"
NOT_FILE_CHOOSER=/bin/test-chooser CHOOSER_MODE=/tmp/mode not-wl-test /usr/lib/not/not-wl; echo "notwl: helper test status $?"
grep -a 'not-wl\|not: display' /tmp/not.log | head -10 | sed 's/^/notwl: log: /'
grep -v 'WINSPOOL\|WinSpooler\|NtYieldExecution' /tmp/not.log | tail -8 | sed 's/^/notwl: log: /'
grep -i 'input\|keyboard' /tmp/weston.log | head -5 | sed 's/^/weston: /'
tail -15 /tmp/weston.log | sed 's/^/weston: /'
echo NOTWL-DONE
poweroff -f
EOF
chmod 755 "$tree/sbin/notwlinit"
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
  -append "root=/dev/vda init=/sbin/notwlinit vfio-pci.ids=1234:1111 ${CMDLINE:-}" </dev/null >/dev/null 2>&1 &
q=$!
n=0
for _ in $(seq 1 2800); do
  grep -aq '^NOTWL-DONE' "$work/console" 2>/dev/null && break
  kill -0 $q 2>/dev/null || break
  m=$(tr -d '\r' < "$work/console" 2>/dev/null | grep -ac '^notwl: screen please')
  if (( m > n )); then             # (each "screen please": a dump, screen1, screen2)
    n=$((n + 1))
    python3 -I - "$mon" "$work/screen$n.ppm" <<'EOP'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(5)
time.sleep(0.2); s.recv(4096)
s.sendall(("screendump %s\n" % sys.argv[2]).encode()); time.sleep(1); s.recv(4096)
EOP
  fi
  sleep 0.1
done
wait $q 2>/dev/null
tr -d '\r' < "$work/console" | grep -a '^notwl\|^weston' | sed 's/^/  /'
ok=1
need() { tr -d '\r' < "$work/console" | grep -aq "$1" || { echo "notwltest: missing: $1"; ok=0; }; }
need '^notwl: weston up'
need '^notwl: not-wl running'
need '^notwl: ntpaint: the background white, the rectangle red, its edges exact'
need '^notwl: ntpaint status 0'
for l in 'hello, positions the compositor.s' 'window shown, synced' 'shape, warp, cursor taken' \
         'file chooser: a path chosen' 'file chooser: cancelled' 'clipboard: offered' 'clipboard: ours read by another program (its focus)' \
         'clipboard: the other.s read back (focus ours again)' 'clipboard: its image with the text (image/png, after it)' 'window gone, the helper answers' 'the helper ends with NOT'; do
  need "^notwl: helper: $l\$"
done
need '^notwl: helper test status 0'
# the helper's window: 200 x 120 green (0x00c000) wherever weston put it, the white square in its middle
if [[ -f $work/screen2.ppm ]]; then
  r=$(python3 -I - "$work/screen2.ppm" <<'EOP'
import sys
d = open(sys.argv[1], 'rb').read()
parts = d.split(b'\n', 3)
w, h = map(int, parts[1].split()); px = parts[3]
g = [(i // 3 % w, i // 3 // w) for i in range(0, len(px) - 2, 3) if px[i:i + 3] == b'\0\xc0\0']
if not g:
    print('no green'); sys.exit()
x0 = min(p[0] for p in g); x1 = max(p[0] for p in g); y0 = min(p[1] for p in g); y1 = max(p[1] for p in g)
i = 3 * ((y0 + 60) * w + x0 + 100)
print('%dx%d %s' % (x1 - x0 + 1, y1 - y0 + 1, 'white middle' if px[i:i + 3] == b'\xff\xff\xff' else 'no white middle'))
EOP
)
  echo "notwltest: helper's window: $r"
  [[ $r == "200x120 white middle" ]] || { echo "notwltest: the helper's window is not on the screen as given"; ok=0; }
else
  echo "notwltest: no second screen dump"; ok=0
fi
# the screen: the red rectangle (client 10,10 to 50,30; the topmost red) wherever the window went, white just around it
if [[ -f $work/screen1.ppm ]]; then
  r=$(python3 -I - "$work/screen1.ppm" <<'EOP'
import sys
d = open(sys.argv[1], 'rb').read()
parts = d.split(b'\n', 3)
w, h = map(int, parts[1].split()); px = parts[3]
def at(x, y):
    i = 3 * (y * w + x); return px[i:i + 3]
reds = [(x, y) for y in range(h) for x in range(w) if at(x, y) == b'\xff\0\0']
if not reds:
    print('no red'); sys.exit()
x0, y0 = min(reds, key=lambda p: (p[1], p[0]))     # (the top left one's run: the rectangle; ntpaint draws more red below)
x1 = x0
while at(x1 + 1, y0) == b'\xff\0\0': x1 += 1
y1 = y0
while at(x0, y1 + 1) == b'\xff\0\0': y1 += 1
white = all(at(x, y) == b'\xff\xff\xff' for x, y in ((x0 - 1, y0), (x1 + 1, y1), (x0, y0 - 1), (x1, y1 + 1)))
print('at %d,%d %dx%d %s' % (x0, y0, x1 - x0 + 1, y1 - y0 + 1, 'white around' if white else 'not white around'))
EOP
)
  echo "notwltest: screen: $r"
  [[ $r == *" 40x20 white around" ]] || { echo "notwltest: the window is not on the screen as drawn"; ok=0; }
else
  echo "notwltest: no screen dump"; ok=0
fi
[[ $ok == 1 ]] && echo "notwltest: PASS" || { echo "notwltest: FAILED"; exit 1; }
