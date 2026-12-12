#!/usr/bin/env bash
# not-audio on the host (ticket 0124): a tone (tools/not-audio-test.c, as NOT's drivers send it) through each of
# its outputs, and what came out the other end compared with what went in. Nothing reaches the session's own sound:
# a private runtime directory (no PipeWire or PulseAudio socket of the session's), ALSA told of a file device only.
#   pw-cat:  a private PipeWire (a dummy driver, a pipe-tunnel sink writing into a FIFO) and a private WirePlumber
#            with every hardware monitor off (it links the stream to that sink); the samples read back
#   aplay:   ALSA's file plugin as the default device; the samples read back
#   null:    nothing to play to: taken at the pace they would play
#   gone:    a player that fails (pw-cat with no server): the stream goes on into the null sink
#   tools/not-audio-host-test.sh        (skips pw-cat without pipewire, wireplumber, pw-cat; aplay without aplay)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-aud.XXXXXX")
chmod 700 "$w"
pids=()
stop() {    # (ours only: each started here, killed, then waited for; still there after 2 s: SIGKILL)
  for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done
  for _ in $(seq 20); do alive=0; for p in "${pids[@]}"; do kill -0 "$p" 2>/dev/null && alive=1; done; [[ $alive == 0 ]] && break; sleep 0.1; done
  for p in "${pids[@]}"; do kill -9 "$p" 2>/dev/null; done; pids=()
}
logged() { for _ in $(seq 50); do grep -q "$1" "$w/na.log" && return 0; sleep 0.1; done; return 1; }   # (within 5 s)
T=(timeout 20)
trap 'stop; rm -rf -- "$w"' EXIT
trap 'exit 1' TERM INT HUP          # (a timeout's signal: out through the EXIT trap, once)
cc -O2 -Wall -o "$w/t" "$here/not-audio-test.c" -lm || exit 1
cc -O2 -Wall -o "$w/na" "$here/../not/not-audio.c" || exit 1
"$w/t" raw 2 > "$w/want.raw"
fail=0
no() { echo "not-audio-host-test: FAIL $*"; fail=1; }
printf 'pcm.!default { type file; slave { pcm { type null } }; file "%s"; format "raw" }\n' "$w/alsa.raw" > "$w/asound.conf"
E=(env -i PATH=/usr/bin:/bin HOME="$w" XDG_RUNTIME_DIR="$w" XDG_CONFIG_HOME="$w/cfg" XDG_STATE_HOME="$w/state"
   XDG_DATA_HOME="$w/state" DBUS_SESSION_BUS_ADDRESS=disabled: ALSA_CONFIG_PATH="$w/asound.conf")
# (the samples given found whole in what came out: past any silence the server put first)
found() { python3 - "$w/want.raw" "$1" <<'P'
import sys
want = open(sys.argv[1], 'rb').read(); got = open(sys.argv[2], 'rb').read()
k = got.find(want[:4800])                       # (its first 25 ms)
print('found at %d, %d of %d bytes alike' % (k, sum(1 for i in range(0, len(want), 4) if got[k + i:k + i + 4] == want[i:i + 4]) * 4 if k >= 0 else 0, len(want)))
sys.exit(0 if k >= 0 and got[k:k + len(want)] == want else 1)
P
}
run_na() { "${E[@]}" "$@" "$w/na" "$w/fifo" > "$w/na.log" 2>&1 & pids+=($!); for _ in $(seq 25); do [[ -p $w/fifo ]] && break; sleep 0.2; done; }

# null: the pace
rm -f "$w/fifo"; run_na NOT_AUDIO=null
out=$("${T[@]}" "$w/t" "$w/fifo" 2); logged 'null: stream'; stop
secs=$(sed -n 's/.*written in \([0-9.]*\) s$/\1/p' <<<"$out")
grep -q 'null: stream .*: 384000 bytes, hash .*, 2.00 s$' "$w/na.log" && python3 -c "import sys; sys.exit(0 if $secs > 1.3 else 1)" &&
  echo "not-audio-host-test: null: 2 s taken in 2.00 s (the writer held back $secs s)" || no "null: $out / $(cat "$w/na.log")"

# gone: pw-cat with no server
if command -v pw-cat >/dev/null; then
  rm -f "$w/fifo"; run_na NOT_AUDIO=pw-cat
  "${T[@]}" "$w/t" "$w/fifo" 1 >/dev/null; logged 'null: stream'; stop
  grep -q 'its player went: the null sink for it' "$w/na.log" && grep -q 'null: stream .*: 192000 bytes' "$w/na.log" &&
    echo "not-audio-host-test: gone: the stream went on in the null sink" || no "gone: $(cat "$w/na.log")"
fi

# aplay: ALSA's file device
if command -v aplay >/dev/null; then
  rm -f "$w/fifo" "$w/alsa.raw"; run_na NOT_AUDIO=aplay
  "${T[@]}" "$w/t" "$w/fifo" 2 >/dev/null; sleep 1; stop
  r=$(found "$w/alsa.raw") && echo "not-audio-host-test: aplay: the tone came out ($r)" || no "aplay: $r; $(cat "$w/na.log")"
fi

# pw-cat: a private PipeWire, chosen by not-audio itself (its socket there)
if command -v pipewire >/dev/null && command -v wireplumber >/dev/null && command -v pw-cat >/dev/null; then
  mkdir -p "$w/cfg/wireplumber/wireplumber.conf.d" "$w/state"
  echo 'wireplumber.profiles = { main = { hardware.audio = disabled hardware.bluetooth = disabled hardware.video-capture = disabled } }' \
    > "$w/cfg/wireplumber/wireplumber.conf.d/no-hardware.conf"
  cat > "$w/pw.conf" <<EOF
context.properties = { core.daemon = true core.name = pipewire-0 default.clock.rate = 48000 support.dbus = false }
context.spa-libs = { support.* = support/libspa-support audio.convert.* = audioconvert/libspa-audioconvert }
context.modules = [
  { name = libpipewire-module-protocol-native }
  { name = libpipewire-module-access }
  { name = libpipewire-module-client-node }
  { name = libpipewire-module-adapter }
  { name = libpipewire-module-spa-node-factory }
  { name = libpipewire-module-metadata }
  { name = libpipewire-module-link-factory }
  { name = libpipewire-module-pipe-tunnel args = { tunnel.mode = sink pipe.filename = "$w/sink.fifo"
      audio.format = S16LE audio.rate = 48000 audio.channels = 2 audio.position = [ FL FR ]
      stream.props = { node.name = not-test-sink media.class = Audio/Sink } } }
]
context.objects = [
  { factory = spa-node-factory args = { factory.name = support.node.driver node.name = Dummy-Driver priority.driver = 20000 } }
]
EOF
  "${E[@]}" pipewire -c "$w/pw.conf" > "$w/pw.log" 2>&1 & pids+=($!)
  for _ in $(seq 25); do [[ -p $w/sink.fifo && -S $w/pipewire-0 ]] && break; sleep 0.2; done
  cat "$w/sink.fifo" > "$w/pw.raw" & pids+=($!)
  "${E[@]}" wireplumber > "$w/wp.log" 2>&1 & pids+=($!)
  sleep 2
  rm -f "$w/fifo"; run_na
  "${T[@]}" "$w/t" "$w/fifo" 2 >/dev/null; sleep 1.5
  stop
  grep -q 'playing with pw-cat' "$w/na.log" || no "pw-cat: not chosen: $(head -2 "$w/na.log")"
  r=$(found "$w/pw.raw") && echo "not-audio-host-test: pw-cat: the tone came out of PipeWire ($r)" ||
    { no "pw-cat: $r; $(cat "$w/na.log")"; tail -3 "$w/wp.log"; }
fi
[[ $fail == 0 ]] && echo "not-audio-host-test: PASS" || echo "not-audio-host-test: FAILED"
exit $fail
