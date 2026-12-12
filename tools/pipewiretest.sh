#!/usr/bin/env bash
# PipeWire on a USB sound card (ticket 0089): Alpine's own eudev, PipeWire,
# WirePlumber and alsa-lib, unchanged (tools/sndroot.sh's root, booted
# from disk), on QEMU's usb-audio: rumpusb takes the xHCI through the
# device gate, usbhid -c sound makes ALSA card 0 (drivers/lib/alsa.c).
# Checked: udev's coldplug finds the card and its 78-sound-card.rules mark
# it initialized (SOUND_INITIALIZED: the card's uevent written "change");
# WirePlumber makes it a sink (wpctl status); pw-play's tone comes out of
# the card: QEMU's recording holds it, its length and each channel's
# pitch right, no gaps.
#   tools/pipewiretest.sh KERNEL.elf [RUMPUSB [USBHID]]
#   SNDROOT=dir   the root (default ~/.cache/rainyday-snd/root)
#   KEEP=1        keep the work directory (console, out.wav)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") ru=${2:-$here/../drivers/build/rumpusb} uh=${3:-$here/../drivers/build/usbhid}
root=${SNDROOT:-$HOME/.cache/rainyday-snd/root}
[[ -x $root/usr/bin/pipewire ]] || { echo "pipewiretest: no sound root at $root (tools/sndroot.sh)"; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-pw.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] && echo "pipewiretest: kept $work" || rm -rf -- "$work"' EXIT
tree=$work/tree
cp -a "$root" "$tree"
install -m 755 "$ru" "$tree/bin/rumpusb"
install -m 755 "$uh" "$tree/bin/usbhid"
# the tone: 2 s, 48 kHz, stereo S16; 440 Hz left, 1000 Hz right
python3 -I - "$tree/root/tone.wav" <<'PYEOF'
import sys, wave, math, struct
w = wave.open(sys.argv[1], 'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
w.writeframes(b''.join(struct.pack('<hh', int(12000 * math.sin(2 * math.pi * 440 * i / 48000)),
                                   int(12000 * math.sin(2 * math.pi * 1000 * i / 48000))) for i in range(96000)))
PYEOF
cat > "$tree/sbin/sndinit" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t tmpfs tmp /tmp
mount -t tmpfs run /run
mkdir -p /run/xdg /run/dbus && chmod 700 /run/xdg
export XDG_RUNTIME_DIR=/run/xdg HOME=/root
/bin/rumpusb > /tmp/ru.log 2>&1 &
i=0; while [ $i -lt 100 ] && ! grep -q 'rumpusb: serving' /tmp/ru.log; do sleep 0.1; i=$((i+1)); done
/bin/usbhid -b -c sound > /tmp/uh.log 2>&1 &
i=0; while [ $i -lt 100 ] && ! [ -e /dev/snd/pcmC0D0p ]; do sleep 0.1; i=$((i+1)); done
sed 's/^/pw: usbhid: /' /tmp/uh.log
udevd --daemon 2>&1 | sed 's/^/udevd: /'
udevadm trigger --action=add 2>&1 | head -3
udevadm settle -t 10; echo "pw: udev settled ($?)"
echo "pw: sysfs: $(ls /sys/class/sound | tr '\n' ' ')"
udevadm info /sys/class/sound/card0 2>&1 | grep -E 'SOUND_INITIALIZED|SUBSYSTEM|^P:|ID_VENDOR=|ID_VENDOR_ID|ID_MODEL=|ID_MODEL_ID|ID_SERIAL=|ID_USB_INTERFACE_NUM|Unknown' | sed 's/^/pw: card0: /'
echo "pw: by-id: $(ls /dev/snd/by-id 2>&1 | tr '\n' ' ')"
udevadm info /dev/snd/pcmC0D0p 2>&1 | grep -E 'DEVNAME|TAGS|SUBSYSTEM|ID_|error|Unknown' | sed 's/^/pw: pcmC0D0p: /'
eval "$(dbus-daemon --session --fork --print-address=1 | sed 's/^/export DBUS_SESSION_BUS_ADDRESS=/')"
pipewire > /tmp/pw.log 2>&1 &
sleep 1
wireplumber > /tmp/wp.log 2>&1 &
i=0; while [ $i -lt 100 ] && ! wpctl status 2>/dev/null | grep -A4 'Sinks:' | grep -q '[0-9]\.'; do sleep 0.2; i=$((i+1)); done
wpctl status 2>&1 | sed -n '/^Audio/,/^Video/p' | grep -v '^ *│ *$' | sed 's/^/pw: wpctl: /'
wpctl set-volume @DEFAULT_AUDIO_SINK@ 1.0 2>&1 | sed 's/^/pw: /'
echo "pw: playing"
pw-play /root/tone.wav 2>&1 | sed 's/^/pw: pw-play: /'; echo "pw: pw-play status $?"
sleep 1
echo "pw: usbhid still up: $(pidof usbhid >/dev/null && echo yes || echo no)"
grep -a 'card 0\|alsa:' /tmp/uh.log | sed 's/^/pw: usbhid: /'
grep -aiE 'error|warn|fail' /tmp/pw.log /tmp/wp.log | grep -v 'dbus\|logind\|bluez\|rtkit\|libcamera\|v4l2\|jack\|x11\|portal' | head -15 | sed 's/^/pw: log: /'
echo PW-DONE
poweroff -f
EOF
chmod 755 "$tree/sbin/sndinit"
size=$(( $(du -sm "$tree" | cut -f1) + 128 ))
mke2fs -q -t ext2 -O ^dir_index -d "$tree" "$work/disk.img" "${size}M"
(cd "$tree" && find . -mindepth 1 | sed 's|^\.||') |
  awk '{ printf "sif \"%s\" uid 0\nsif \"%s\" gid 0\n", $0, $0 }' > "$work/chown.dbg"
printf 'sif / uid 0\nsif / gid 0\n' >> "$work/chown.dbg"
debugfs -w -f "$work/chown.dbg" "$work/disk.img" > /dev/null 2>&1
cp "$tree/root/tone.wav" "$work/tone.wav"
rm -rf -- "$tree"
timeout 300 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 1G -smp 2 -kernel "$kernel" \
  -drive file="$work/disk.img",format=raw,if=virtio -serial "file:$work/console" -display none -no-reboot -nic none \
  -audiodev "wav,id=snd,path=$work/out.wav,out.frequency=48000,out.channels=2,out.format=s16" \
  -device qemu-xhci,id=hc,p2=8,p3=8 -device usb-audio,audiodev=snd,bus=hc.0 \
  -append "root=/dev/vda init=/sbin/sndinit vfio-pci.ids=1b36:000d ${CMDLINE:-}" </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" | grep -a '^\(pw\|udevd\):\|panic\|PW-DONE'
# what the card played: the tone (after PipeWire's own silence), its length,
# gaps and each channel's pitch (PipeWire scales it by its volume)
python3 -I - "$work/out.wav" <<'PYEOF'
import sys, wave, struct
try:
    w = wave.open(sys.argv[1], 'rb')
except Exception as e:
    print('pwwav: no output:', e); sys.exit(0)
n = w.getnframes(); s = struct.unpack('<%dh' % (n * 2), w.readframes(n)); rate = w.getframerate()
L, R = s[0::2], s[1::2]
blk = rate // 100
loud = [max(max(abs(x) for x in L[i:i+blk]), max(abs(x) for x in R[i:i+blk])) > 1000 for i in range(0, len(L) - blk, blk)]
runs, i = [], 0
while i < len(loud):
    if not loud[i]: i += 1; continue
    j, gaps = i, 0
    while j < len(loud) and (loud[j] or any(loud[j:j+3])):
        gaps += not loud[j]; j += 1
    runs.append((i, j, gaps)); i = j
def freq(x):
    z = sum(1 for k in range(1, len(x)) if (x[k-1] < 0) != (x[k] < 0))
    return z / 2 / (len(x) / rate)
print('pwwav: %d frames at %d Hz; %d tones' % (n, rate, len(runs)))
for a, b, g in runs:
    l = L[a*blk:b*blk]; r = R[a*blk:b*blk]
    print('pwwav: tone at %.2f s: %.2f s long, %d quiet 10 ms blocks inside, left %.0f Hz (peak %d), right %.0f Hz (peak %d)'
          % (a / 100, (b - a) / 100, g, freq(l), max(map(abs, l)), freq(r), max(map(abs, r))))
PYEOF
