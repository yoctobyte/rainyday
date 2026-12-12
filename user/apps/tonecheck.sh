#!/bin/sh
# tonecheck.sh DIR: for each stream not-audio's file backend kept in DIR (DIR/stream-ID.raw, its format in
# DIR/audio.log), its seconds and each channel's cycles: its rising crossings (from under -1% of full scale to over +1%: the quiet ends' noise not counted), from the samples (16-bit
# or float). Ticket 0132: a player's MP3 of 2 s of 440 Hz left, 660 Hz right (880 and 1320 cycles) came out whole and in the right channels.
d=${1:-/tmp/audio}
grep '^close ' "$d/audio.log" | while read -r _ id rate _ ch _ bits rest; do
  id=${id%:}; ch=${ch%,}; bits=${bits%,}
  case $rest in *float*) t=f4 th=0.01 ;; *) [ "$bits" = 16 ] && t=d2 th=328 || t=d4 th=21474836 ;; esac   # (th: 1% of full scale)
  f=$d/stream-$id.raw; [ -f "$f" ] || continue
  od -An -v -t$t -w$((ch * bits / 8)) "$f" | awk -v id="$id" -v rate="$rate" -v ch="$ch" -v th="$th" '
    { n++; for (c = 1; c <= ch && c <= 2; c++) { v = $c + 0; if (v != 0) nz++
        if (v < -th) lo[c] = 1; else if (v > th && lo[c]) { z[c]++; lo[c] = 0 } } }
    END { s = n / rate; printf "tonecheck: stream %s: %.2f s", id, s
          for (c = 1; c <= ch && c <= 2; c++) printf ", channel %d %d cycles", c, z[c]
          printf ", %s non-zero\n", (nz > 0 ? "some" : "none") }'
done
