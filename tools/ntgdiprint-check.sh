#!/usr/bin/env bash
# A program's printing through GDI (ticket 0137): user/ntgdiprint.c prints two pages to NOT's "File Printer" (APP
# mode, APPSTART=1: the Spooler). NOT draws them and makes a PDF, which gdi32 sends to the job, and localmon writes
# it to the port, C:\print.prn. The file comes out of the VM (base64) and is rendered here (pdftoppm, 30 dpi):
# page 1 black from 1 to 2 inches with text at 3 inches, page 2 red from 2 to 3 inches. One VM (the lock taken here).
#   tools/ntgdiprint-check.sh KERNEL BUSYBOX     (ROS_SYSTEM32, ROS_PATCHED as rulswtest's)
#   It prints to the default printer (File Printer). CUPS=1: to a host printer instead: stand-ins for lpstat (one
#   destination, rainyday-test, the default) and lp (keeps the job)
#     in the VM's /bin, so NOT makes the printer and not-print hands the job to lp. (Never the real host's CUPS:
#     everything runs in the VM.)
#   TRACE=1: NOT's verbose log from the program's start; KEEP=FILE: the VM's output kept
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-gdiprint.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
command -v pdftoppm > /dev/null || { echo "ntgdiprint-check: no pdftoppm (poppler-utils)"; exit 1; }
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -municode -o "$w/ntgdiprint.exe" "$here/../user/ntgdiprint.c" -lwinspool -lgdi32 -ladvapi32 || exit 1
cat > "$w/lpstat" <<'EOS'
#!/bin/sh
[ "$1" = -e ] && echo rainyday-test
[ "$1" = -d ] && echo "system default destination: rainyday-test"
EOS
cat > "$w/lp" <<'EOS'
#!/bin/sh
# (lp -d DEST FILE: the job kept, and what it was asked)
mkdir -p /tmp/lp; cp "$3" /tmp/lp/job; echo "$*" > /tmp/lp/args
EOS
chmod 755 "$w/lpstat" "$w/lp"
f='/usr/lib/not/c/print.prn' def='File Printer' bin=   # (to the default printer: File Printer, or CUPS's)
if [[ ${CUPS:-0} == 1 ]]; then f=/tmp/lp/job def=rainyday-test bin="lpstat=$w/lpstat lp=$w/lp"; fi
cat > "$w/post.sh" <<EOS
f=$f
i=0; while [ \$i -lt 20 ] && [ "${CUPS:-0}" = 1 ] && [ ! -f /tmp/lp/args ]; do sleep 1; i=\$((i + 1)); done   # (lp after the queue)
[ -f /tmp/lp/args ] && echo "lp args: \$(cat /tmp/lp/args)"
if [ -f \$f ]; then echo "size \$(wc -c < \$f)"; head -c 8 \$f; echo; echo "pdf-begin"; base64 \$f; echo "pdf-end"; else echo "no \$f"; fi
EOS
flock /tmp/rainyday-vm.lock nice -n 10 env APPSTART=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" APPSECS=180 \
  APPDLLS='winspool.drv' APPFILES="ntgdiprint.exe=$w/ntgdiprint.exe post.sh=$w/post.sh" APPBIN="$bin" \
  APPPRE="cp /tmp/ntgdiprint.exe .${TRACE:+ && kill -USR1 \$(pidof not)}" APPPOST='. /tmp/post.sh' APP="ntgdiprint.exe" \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${KEEP:-} ]] && cp "$w/out" "$KEEP"
ok=1
for l in 'rulsw: app status 0' 'rulsw: app> ntgdiprint: StartDoc 1' 'rulsw: app> ntgdiprint: jobs left 0' 'rulsw: app> ntgdiprint: ok' \
         "rulsw: app> ntgdiprint: default printer $def" \
         'rulsw: bg-post.out> %PDF-1.4'; do
  grep -aqxF "$l" "$w/out" || { echo "ntgdiprint-check: missing: $l"; ok=0; }
done
sed -n '/^rulsw: bg-post.out> pdf-begin$/,/^rulsw: bg-post.out> pdf-end$/p' "$w/out" | sed '1d;$d; s/^rulsw: bg-post.out> //' | base64 -d > "$w/print.pdf" 2>/dev/null
if [[ -s $w/print.pdf ]] && pdftoppm -r 30 "$w/print.pdf" "$w/p" 2>/dev/null; then
  # (a pixel of each page at 30 dpi, by colour (the renderer's white is fefefe): black at 1.5 inches, white at 2.5; text dark somewhere in its band;
  #  page 2 red at 2.5 inches, white at 1.5)
  px() { python3 -I -c 'import sys
d=open(sys.argv[1],"rb").read().split(b"\n",3); w,h=map(int,d[1].split()); p=d[3]; x,y=int(sys.argv[2]),int(sys.argv[3])
r,g,b=p[(y*w+x)*3:(y*w+x)*3+3]
print("black" if max(r,g,b)<64 else "white" if min(r,g,b)>224 else "red" if r>224 and max(g,b)<64 else "%02x%02x%02x" % (r,g,b))' "$@"; }
  band() { python3 -I -c 'import sys
d=open(sys.argv[1],"rb").read().split(b"\n",3); w,h=map(int,d[1].split()); p=d[3]
print(sum(1 for y in range(90,100) for x in range(30,w) if p[(y*w+x)*3] < 128))' "$1"; }
  p1=$(ls "$w"/p-*1.ppm 2>/dev/null | head -1) p2=$(ls "$w"/p-*2.ppm 2>/dev/null | head -1)
  echo "ntgdiprint-check: pages $(ls "$w"/p-*.ppm | wc -l); page 1 at 1.5in $(px "$p1" 45 45), at 2.5in $(px "$p1" 75 75), dark in the text's band $(band "$p1"); page 2 at 2.5in $(px "$p2" 75 75), at 1.5in $(px "$p2" 45 45)"
  [[ $(ls "$w"/p-*.ppm | wc -l) == 2 && $(px "$p1" 45 45) == black && $(px "$p1" 75 75) == white && $(band "$p1") -gt 20 &&
     $(px "$p2" 75 75) == red && $(px "$p2" 45 45) == white ]] || { echo "ntgdiprint-check: the pages are not as drawn"; ok=0; }
else
  echo "ntgdiprint-check: no PDF that renders"; ok=0
fi
if [[ ${CUPS:-0} == 1 ]]; then
  grep -aq '^rulsw: bg-post.out> lp args: -d rainyday-test /' "$w/out" || { echo "ntgdiprint-check: lp not asked for rainyday-test"; ok=0; }
fi
grep -a 'ntgdiprint:\|bg-post.out> \(size\|no \|lp args\)\|printers from the host' "$w/out"
if ((ok)); then echo "ntgdiprint-check: PASS"; else echo "ntgdiprint-check: FAILED"; exit 1; fi
