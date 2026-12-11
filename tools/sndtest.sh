#!/usr/bin/env bash
# USB sound cards (ticket 0089): QEMU's usb-audio (USB Audio Class 1,
# 48 kHz stereo playback, a feature unit with volume and mute) on its xHCI,
# NetBSD's USB stack as a process (rumpusb), usbhid -c sound over the
# kernel's usbfs making it ALSA card 0 (drivers/lib/alsa.c through
# /dev/dri-host). Alpine's own alsa-lib, aplay and amixer, unchanged:
# aplay -l, the mixer's controls (a volume set and read back), then a tone
# played twice, through hw:0 (WRITEI) and mmap'd (-M: the ring buffer and
# SYNC_PTR). QEMU writes what the card played to a WAV file: each play is
# checked here for its length, gaps and each channel's frequency.
#   tools/sndtest.sh KERNEL.elf BUSYBOX [RUMPUSB]
#   USBHID=drivers/build/usbhid (default), ALSA=Alpine's alsa-lib and
#   alsa-utils extracted (default: fetched to $RAINYDAY_PAYLOAD/alpine-alsa)
#   KEEP=1 keep the work directory (console log, out.wav)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 ru=${3:-$here/../drivers/build/rumpusb}
uh=${USBHID:-$here/../drivers/build/usbhid}
pay=${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/alpine-alsa
musl=${USERLAND:-$HOME/.cache/rainyday-live-userland}/lib/ld-musl-x86_64.so.1
if [[ -z ${ALSA:-} ]]; then
  mirror=https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64
  mkdir -p "$pay"
  for p in alsa-lib-1.2.15.3-r0 alsa-utils-1.2.15.2-r1; do
    [[ -s $pay/$p.apk ]] || curl -sfL -o "$pay/$p.apk" "$mirror/$p.apk" || { echo "sndtest: cannot fetch $p"; exit 1; }
  done
  ALSA=$pay/x
  if [[ ! -x $ALSA/usr/bin/aplay ]]; then
    mkdir -p "$ALSA"
    for p in alsa-lib-1.2.15.3-r0 alsa-utils-1.2.15.2-r1; do
      tar -xzf "$pay/$p.apk" -C "$ALSA" --exclude='.PKGINFO' --exclude='.SIGN*' --exclude='.pre-*' \
        --exclude='.post-*' --exclude='.trigger' 2>/dev/null
    done
  fi
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-snd.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
# the tone: 1.5 s, 48 kHz, stereo S16; 440 Hz left, 1000 Hz right
python3 -I - "$work/tone.wav" <<'PYEOF'
import sys, wave, math, struct
w = wave.open(sys.argv[1], 'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
w.writeframes(b''.join(struct.pack('<hh', int(12000 * math.sin(2 * math.pi * 440 * i / 48000)),
                                   int(12000 * math.sin(2 * math.pi * 1000 * i / 48000))) for i in range(72000)))
PYEOF
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run
mount -t proc proc /proc
mount -t sysfs sys /sys
ln -s ld-musl-x86_64.so.1 /lib/libc.musl-x86_64.so.1
ln -s aplay /usr/bin/arecord
/bin/rumpusb > /tmp/ru.log 2>&1 &
i=0; while [ $i -lt 100 ] && ! grep -q 'rumpusb: serving' /tmp/ru.log; do usleep 100000; i=$((i+1)); done
/bin/usbhid -b -c sound > /tmp/uh.log 2>&1 &
U=$!
i=0; while [ $i -lt 100 ] && ! [ -e /dev/snd/pcmC0D0p ]; do usleep 100000; i=$((i+1)); done
sed 's/^/snd: usbhid: /' /tmp/uh.log
echo "snd: nodes: $(ls /dev/snd | tr '\n' ' ')"
echo "snd: node: $(stat -c '%A %u:%g %t,%T' /dev/snd/pcmC0D0p 2>&1)"
aplay -l 2>&1 | sed 's/^/snd: aplay -l: /'
amixer -c 0 contents 2>&1 | sed 's/^/snd: amixer: /'
amixer -c 0 cset numid=1 50% > /dev/null 2>&1; echo "snd: at 50%: $(amixer -c 0 cget numid=1 2>&1 | grep ': values=' | tr -d ' ')"
amixer -c 0 cset numid=1 100% > /dev/null 2>&1; echo "snd: at 100%: $(amixer -c 0 cget numid=1 2>&1 | grep ': values=' | tr -d ' ')"
amixer -c 0 sget PCM 2>&1 | sed 's/^/snd: sget: /'
echo "snd: play hw:0 mmap"
aplay -M -D hw:0 /tmp/tone.wav 2>&1 | sed 's/^/snd: aplay -M: /'; echo "snd: aplay -M status $?"
usleep 500000
echo "snd: play hw:0"
aplay -D hw:0 /tmp/tone.wav 2>&1 | sed 's/^/snd: aplay: /'; echo "snd: aplay status $?"
usleep 500000
echo "snd: usbhid still up: $(kill -0 $U 2>/dev/null && echo yes || echo no)"
sed 's/^/snd: usbhid: /' /tmp/uh.log | tail -n +2
echo SND-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/rumpusb=$ru" "bin/usbhid=$uh" \
  "lib/ld-musl-x86_64.so.1=$musl" "usr/lib/libasound.so.2=$(readlink -f "$ALSA/usr/lib/libasound.so.2")" \
  "usr/share/alsa=$ALSA/usr/share/alsa/" "usr/bin/aplay=$ALSA/usr/bin/aplay" "usr/bin/amixer=$ALSA/usr/bin/amixer" \
  "tmp/tone.wav=$work/tone.wav" >/dev/null
timeout 120 qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -machine q35 -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -audiodev "wav,id=snd,path=$work/out.wav,out.frequency=48000,out.channels=2,out.format=s16" \
  -device qemu-xhci,id=hc,p2=8,p3=8 -device usb-audio,audiodev=snd,bus=hc.0 \
  -append "vfio-pci.ids=1b36:000d" </dev/null >/dev/null 2>"$work/qemu.err"
grep -a '^snd: ' "$work/console"
# what the card played: the tone twice (mmap'd, then written), each sample
# as sent (the volume at 100%: +8 dB in QEMU's range, QEMU's 0 dB its top,
# so scaled by nearly 1), and between them only the drain's silence
python3 -I - "$work/out.wav" "$work/tone.wav" <<'PYEOF'
import sys, wave, struct
def rd(f):
    w = wave.open(f, 'rb'); n = w.getnframes(); return struct.unpack('<%dh' % (n * 2), w.readframes(n))
try:
    o = rd(sys.argv[1])
except Exception as e:
    print('sndwav: no output:', e); sys.exit(0)
t = rd(sys.argv[2])
print('sndwav: %d frames recorded' % (len(o) // 2))
i, play = 0, 0
while play < 2:
    while i < len(o) and o[i] == 0:      # (silence before it: the stream started, samples not yet)
        i += 1
    i -= i % 2
    i = max(i - 2, 0)                   # (the tone's own first frame is 0, 0)
    seg = o[i:i + len(t)]
    if len(seg) < len(t):
        print('sndwav: play %d: only %d of %d frames' % (play + 1, len(seg) // 2, len(t) // 2)); break
    off = sum(1 for a, b in zip(seg, t) if abs(a - b) > max(40, abs(b) // 100))
    first = next((k for k, (a, b) in enumerate(zip(seg, t)) if abs(a - b) > max(40, abs(b) // 100)), None)
    print('sndwav: play %d: %d frames, %d samples off%s' % (play + 1, len(t) // 2, off,
          '' if first is None else ' (first at frame %d: %s, sent %s)' % (first // 2, seg[first:first+4], t[first:first+4])))
    i += len(t); play += 1
PYEOF
