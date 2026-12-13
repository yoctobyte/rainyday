#!/usr/bin/env bash
for v in $(compgen -e | grep '^NNT'); do n=NOT${v#NNT}; [[ -n ${!n+x} ]] || export "$n=${!v}"; done   # (the names before 2026-12-08)
# not-x11 under a real window manager, on the host (ticket 0084 M4): the
# owner's rule, NOT works with any manager, plain ICCCM/EWMH both ways.
# Panorama (headless, Xwayland) is the manager here; tools/notx11drive.c
# stands in for NOT on not-x11's socket. Checked: the work area told
# (_NET_WORKAREA), win32k's maximize and topmost as _NET_WM_STATE, the
# pointer warped (through $PANORAMA_STATE; Panorama warps only for a
# focused NOT window), the manager's move told back
# (BKM_CONFIGURE), its minimize and activate told back (BKM_STATE).
#   tools/notx11wmtest.sh   (PANORAMA=dir of panorama's tree, default ~/panorama; KEEP=1)
export NOT_PORTAL=0   # (never the session's desktop portal: 0122)
export NOT_PRINT_CUPS=0   # (never the host's printers: 0137)
here=$(cd "$(dirname "$0")" && pwd)
P=${PANORAMA:-$HOME/panorama}
bin=$P/work/build/ref/panorama
for t in "$bin" Xwayland xdotool xprop nc foot; do command -v "$t" >/dev/null || [ -x "$t" ] || { echo "notx11wmtest: skip: no $t"; exit 0; }; done
T=$(mktemp -d); trap '[ -n "$KEEP" ] || rm -rf "$T"' EXIT; [ -n "$KEEP" ] && echo "keeping $T"
cc -O1 -Wall -o "$T/not-x11" "$here/../not/not-x11.c" $(pkg-config --cflags --libs xcb xcb-shm xcb-shape xcb-xfixes) || exit 1
cc -O1 -Wall -o "$T/drive" "$here/notx11drive.c" || exit 1
mkdir -p "$T/cfg"
mkfifo "$T/in"
id="\$(xdotool search --name '^Drive\$' | head -1)"
XDG_CONFIG_HOME="$T/cfg" PANORAMA_MOD=alt PANORAMA_SIZE=1280x800 WLR_BACKENDS=headless WLR_RENDERER=pixman \
PANORAMA_NO_HELP=1 PANORAMA_NO_CLOCK=1 timeout 60 "$bin" -s "
	$T/drive $T/not-x11 < $T/in > $T/out 2>$T/err & exec 3>$T/in; sleep 3
	xprop -root _NET_WORKAREA > $T/workarea
	echo 'state 2' >&3; sleep 1; xprop -id $id _NET_WM_STATE > $T/max
	echo 'state 0' >&3; sleep 1; xprop -id $id _NET_WM_STATE > $T/restored
	echo 'above 1' >&3; sleep 1; xprop -id $id _NET_WM_STATE > $T/above
	echo 'above 0' >&3; xdotool windowactivate $id; sleep 0.7; echo 'warp 340 300' >&3; sleep 1; xdotool getmouselocation --shell > $T/warp
	xdotool windowmove $id 500 400; sleep 1.5
	xdotool windowminimize $id; sleep 1; xdotool windowactivate $id; sleep 1
	foot --app-id=other & sleep 2; xdotool getwindowfocus > $T/f0; echo activate >&3; sleep 1; xdotool getwindowfocus > $T/f1
	echo $id > $T/id
	echo quit >&3; sleep 0.5; kill \$PANORAMA_PID" > "$T/log" 2>&1
fail=0
ok() { echo "ok   $1"; }; no() { echo "FAIL $1"; fail=1; }
grep -q '^hello ' "$T/out" && ok "not-x11 started" || no "no hello: $(head -3 "$T/err" "$T/log")"
wa=$(sed -n 's/.*= \([0-9]*\), \([0-9]*\), \([0-9]*\), \([0-9]*\).*/\1 \2 \3 \4/p' "$T/workarea")
read -r l t w h <<< "$wa"
[ -n "$wa" ] && grep -q "^workarea $l $t $((l + w)) $((t + h))\$" "$T/out" && ok "work area told: $l $t $((l + w)) $((t + h))" \
  || no "work area: root '$wa', told '$(grep ^workarea "$T/out")'"
grep -q 'MAXIMIZED_VERT.*MAXIMIZED_HORZ\|MAXIMIZED_HORZ.*MAXIMIZED_VERT' "$T/max" && ok "maximize asked of the manager" || no "maximize: $(cat "$T/max")"
grep -q MAXIMIZED "$T/restored" && no "restore: $(cat "$T/restored")" || ok "restore asked of the manager"
grep -q _NET_WM_STATE_ABOVE "$T/above" && ok "topmost as ABOVE" || no "above: $(cat "$T/above")"
grep -q '^X=340$' "$T/warp" && grep -q '^Y=300$' "$T/warp" && ok "pointer warped" || no "warp: $(tr '\n' ' ' < "$T/warp")"
grep -q '^configure 500 400 300 200$' "$T/out" && ok "the manager's move told" || no "move: $(grep ^configure "$T/out" | tr '\n' ' ')"
grep -q '^state 1$' "$T/out" && ok "the manager's minimize told" || no "minimize: $(grep ^state "$T/out" | tr '\n' ' ')"
sed -n '/^state 1$/,$p' "$T/out" | grep -q '^state 0$' && ok "the manager's restore told" || no "activate: $(grep ^state "$T/out" | tr '\n' ' ')"
grep -q '^focus 1$' "$T/out" && ok "the host's focus told" || no "focus in: $(grep ^focus "$T/out" | tr '\n' ' ')"
grep -q '^focus 0$' "$T/out" && ok "the host's focus elsewhere told" || no "focus out: $(grep ^focus "$T/out" | tr '\n' ' ')"
[ "$(cat "$T/f1")" = "$(cat "$T/id")" ] && [ "$(cat "$T/f0")" != "$(cat "$T/id")" ] && ok "activation asked of the manager" \
  || no "activate: focus before $(cat "$T/f0"), after $(cat "$T/f1"), the window $(cat "$T/id")"
[ $fail = 0 ] && echo "notx11wmtest: PASS" || { sed 's/^/out: /' "$T/out"; sed 's/^/err: /' "$T/err"; echo "notx11wmtest: FAIL"; }
exit $fail
