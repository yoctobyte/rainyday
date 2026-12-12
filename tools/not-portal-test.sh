#!/usr/bin/env bash
# not-portal (ticket 0122) on the host: a private D-Bus session bus whose configuration names no service
# directories (so the host's real portal is never started and nothing reaches the desktop), a mock portal on it
# (tools/not-portal-mock.py: python3-dbus, GLib), and not-portal built static. Checked: what it asks
# (OpenFile/SaveFile, the parent, title, filters, folder, name, multiple, directory) and what it answers
# (paths decoded from URIs, exit 0; cancelled 1; no portal, a failed one, NOT_PORTAL=0: 3).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
w=$(mktemp -d "${TMPDIR:-/tmp}/not-portal.XXXXXX")
trap '[[ -n ${mock:-} ]] && kill $mock 2>/dev/null; [[ -n ${bus:-} ]] && kill $bus 2>/dev/null; rm -rf -- "$w"' EXIT
${CC:-cc} -O2 -Wall -Wextra -static -I"$here/../not" -o "$w/not-portal" "$here/../not/not-portal.c" || exit 1
cat > "$w/bus.conf" <<C
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig><type>session</type><listen>unix:path=$w/bus</listen>
<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy>
</busconfig>
C
unset DISPLAY WAYLAND_DISPLAY
dbus-daemon --config-file="$w/bus.conf" --nofork --nopidfile & bus=$!
for i in $(seq 50); do [[ -S $w/bus ]] && break; sleep 0.1; done
export DBUS_SESSION_BUS_ADDRESS=unix:path=$w/bus
fail=0
no() { echo "not-portal-test: FAILED: $*"; fail=1; }
P=$w/not-portal
# (no portal on the bus yet: 3)
$P open T /tmp "" > "$w/o" 2>/dev/null; [[ $? == 3 ]] || no "no portal: not 3"
NOT_PORTAL=0 $P open T /tmp "" > /dev/null 2>&1; [[ $? == 3 ]] || no "NOT_PORTAL=0: not 3"
DBUS_SESSION_BUS_ADDRESS=unix:path=$w/none $P open T /tmp "" > /dev/null 2>&1; [[ $? == 3 ]] || no "no bus: not 3"
export MOCK_LOG=$w/log MOCK_CTL=$w/ctl
ctl() { printf '%s\n%s\n' "$1" "${2:-}" > "$MOCK_CTL"; }
ctl choose
python3 -u "$here/not-portal-mock.py" > "$w/mock.out" 2>&1 & mock=$!
for i in $(seq 100); do grep -q ready "$w/mock.out" 2>/dev/null && break; sleep 0.1; done
grep -q ready "$w/mock.out" || { cat "$w/mock.out"; no "the mock did not start"; exit 1; }
last() { tail -1 "$MOCK_LOG"; }
q() { python3 -c "import json,sys; d=json.loads(sys.argv[1]); print(eval(sys.argv[2]))" "$(last)" "$1"; }
# open, filters, a parent
ctl choose 'file:///home/u/a%20b.txt'
out=$(NOT_PARENT_WINDOW=0x2a00007 $P open 'Open it' /home/u '' \
      'Text files|*.txt *.log' 'All files|*.*'); st=$?
[[ $st == 0 && $out == '/home/u/a b.txt' ]] || no "open: $st '$out'"
[[ $(q "d['method'],d['parent'],d['title']") == "('OpenFile', 'x11:2a00007', 'Open it')" ]] || no "open's call: $(last)"
[[ $(q "d['options']['filters']") == "[['Text files', [[0, '*.txt'], [0, '*.log']]], ['All files', [[0, '*']]]]" ]] || no "filters: $(last)"
[[ $(q "d['options']['current_filter'][0],d['options']['current_folder'],d['options']['modal']") == "('Text files', '/home/u\x00', True)" ]] ||
  [[ $(q "d['options']['current_filter'][0],d['options']['current_folder'].rstrip(chr(0)),d['options']['modal']") == "('Text files', '/home/u', True)" ]] || no "current filter/folder: $(last)"
[[ $(q "'multiple' in d['options'] or 'directory' in d['options']") == False ]] || no "open: multiple/directory set"
# a Wayland owner (not-wl's xdg-foreign handle, 0123): passed as it is
ctl choose 'file:///w'
out=$(NOT_PARENT_WINDOW=wayland:abc-123 $P open 'W' /x ''); st=$?
[[ $st == 0 && $(q "d['parent']") == 'wayland:abc-123' ]] || no "wayland parent: $st $(last)"
# several
ctl choose 'file:///x/1 file:///x/2 https://not/local'
out=$($P open-multiple T /x ''); st=$?
[[ $st == 0 && $out == $'/x/1\n/x/2' ]] || no "open-multiple: $st '$out'"
[[ $(q "d['options']['multiple']") == True ]] || no "multiple not asked: $(last)"
# save
ctl choose file:///d/new.txt
out=$($P save 'Save as' /d 'new.txt' 'Text|*.txt'); st=$?
[[ $st == 0 && $out == /d/new.txt ]] || no "save: $st '$out'"
[[ $(q "d['method'],d['options']['current_name']") == "('SaveFile', 'new.txt')" ]] || no "save's call: $(last)"
# folder
ctl choose file:///d/sub
out=$($P folder 'Pick' /d ''); st=$?
[[ $st == 0 && $out == /d/sub ]] || no "folder: $st '$out'"
[[ $(q "d['options']['directory'],'filters' in d['options']") == "(True, False)" ]] || no "folder's call: $(last)"
# cancelled, failed
ctl cancel; $P open T /x '' > /dev/null; [[ $? == 1 ]] || no "cancel: not 1"
ctl fail; $P open T /x '' > /dev/null; [[ $? == 3 ]] || no "failed: not 3"
((fail)) && { echo "--- mock:"; cat "$w/mock.out"; exit 1; }
echo "not-portal-test: PASS"
