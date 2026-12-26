#!/usr/bin/env bash
# Win16 programs through NOT (ticket 0218): otvdm (winevdm v0.9.0, GPL-2.0, fetched and pinned by its hash, never
# shipped) at C:\otvdm runs them with its own 16-bit CPU, so no kernel LDT is needed. user/ntdos.c starts
# WIN16OK.EXE (user/win16ok.c, built by Open Watcom: writes "WIN16_OK" to OUT.TXT; without Open Watcom
# tools/mkne.py's minimal NE program) with
# CreateProcess and waits; NOT gives the NE image otvdm's section and puts otvdm's name in front of its command
# line (nt_file.c's ne_image, nt_spawn.c). In rulswtest's APP mode, with ROS_SYSWOW64 (otvdm is 32-bit: WoW64).
#   tools/win16-check.sh KERNEL BUSYBOX      (ROS_SYSWOW64 and WOW32 as for the 32-bit checks)
#   WIN16_DEBUG=channels: otvdm's Wine debug channels (WINEDEBUG: +module,+file, say)
#   WIN16_EXE=file: the Win16 program (default: user/win16ok.c by Open Watcom at OW_DIR, else tools/mkne.py's)
#   WIN16_GUI=1: user/win16gui.c instead (a window, painted, closed by its timer: "WIN16_GUI"; pictures taken;
#   with WIN16_EXE its build); WIN16_EXEC=1: user/win16exec.c (WinExec of a 32-bit cmd.exe, as old installers' 16-bit
#   stubs start their 32-bit setup: "WIN16_EXEC")
#   WIN16_SHOT=dir: the windows' pictures kept there
#   OTVDM_ZIP=file (default: fetched to /scratch/rainyday/us/otvdm/)   WIN16_LOG=file: the run's output kept
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"
[[ -n ${ROS_SYSWOW64:-} && -n ${WOW32:-} ]] || { echo "win16-check: needs ROS_SYSWOW64 and WOW32 (otvdm is a 32-bit program)"; exit 1; }
sum=842b11aed5fa81f3e1d4272e0ee7d37f1a5a8f936de825309dda672835e16fd4
zip=${OTVDM_ZIP:-/scratch/rainyday/us/otvdm/otvdm-v0.9.0.zip}
if [[ ! -f $zip ]]; then
  mkdir -p "$(dirname "$zip")"
  curl -fsSL -o "$zip.part" https://github.com/otya128/winevdm/releases/download/v0.9.0/otvdm-v0.9.0.zip && mv "$zip.part" "$zip" || exit 1
fi
[[ $(sha256sum < "$zip" | cut -c1-64) == "$sum" ]] || { echo "win16-check: $zip is not otvdm v0.9.0 ($sum)"; exit 1; }
w=$(mktemp -d /tmp/win16-check.XXXXXX)
trap 'rm -rf "$w"' EXIT
python3 -I - "$zip" "$w/otvdm.tar" <<'PY' || exit 1
import sys, tarfile, zipfile, io
z = zipfile.ZipFile(sys.argv[1]); t = tarfile.open(sys.argv[2], 'w')
for i in z.infolist():
    n = i.filename.split('/', 1)[1] if '/' in i.filename else ''
    if not n or i.is_dir() or '..' in n.split('/'):
        continue
    d = z.read(i); ti = tarfile.TarInfo(n); ti.size = len(d); ti.mode = 0o644; t.addfile(ti, io.BytesIO(d))
t.close()
PY
src=win16ok expect=WIN16_OK
[[ -n ${WIN16_GUI:-} ]] && src=win16gui expect=WIN16_GUI
[[ -n ${WIN16_EXEC:-} ]] && src=win16exec expect=WIN16_EXEC
if [[ -n ${WIN16_EXE:-} ]]; then          # (user/win16ok.c built by Open Watcom: wcl -bt=windows -l=windows)
  cp "$WIN16_EXE" "$w/WIN16OK.EXE" || exit 1
elif [[ -x ${OW_DIR:=/scratch/rainyday/us/owc/ow}/binl64/wcl ]]; then
  (cd "$w" && WATCOM=$OW_DIR PATH=$OW_DIR/binl64:$PATH INCLUDE=$OW_DIR/h:$OW_DIR/h/win wcl -q -bt=windows -l=windows \
    -fe=WIN16OK.EXE "$here/../user/$src.c" > /dev/null) || exit 1
elif [[ -n ${WIN16_GUI:-}${WIN16_EXEC:-} ]]; then
  echo "win16-check: WIN16_GUI and WIN16_EXEC need Open Watcom (OW_DIR) or WIN16_EXE"; exit 1
else
  python3 -I "$here/mkne.py" "$w/WIN16OK.EXE" > /dev/null || exit 1   # (no 16-bit compiler: the hand-made one)
fi
x86_64-w64-mingw32-gcc -O2 -Wall -o "$w/ntdos.exe" "$here/../user/ntdos.c" || exit 1   # (64-bit: it starts 32-bit otvdm)
a32="kernel32.dll user32.dll gdi32.dll advapi32.dll ole32.dll shell32.dll oleaut32.dll winspool.drv version.dll winmm.dll
  shlwapi.dll lz32.dll comdlg32.dll comctl32.dll ws2_32.dll uxtheme.dll imm32.dll msacm32.dll msvfw32.dll mpr.dll
  imagehlp.dll olesvr32.dll olecli32.dll avifil32.dll dsound.dll"   # (otvdm's imports: its PE files'; its MSVC runtime: APPWINRT's 32-bit one)
a32=$(echo $a32)
files="otvdm.tar=$w/otvdm.tar ntdos.exe=$w/ntdos.exe WIN16OK.EXE=$w/WIN16OK.EXE"
pre="${WIN16_DEBUG:+export WINEDEBUG=$WIN16_DEBUG; }"'mkdir -p /usr/lib/not/c/otvdm && tar -xf /tmp/otvdm.tar -C /usr/lib/not/c/otvdm && rm /tmp/otvdm.tar
cp /tmp/ntdos.exe .; mkdir -p /usr/lib/not/c/w16 && cp /tmp/WIN16OK.EXE /usr/lib/not/c/w16/'   # (not in system32: otvdm
                                                                                       #  takes that for its own)
[[ -n ${WIN16_EXEC:-} ]] && pre+='
cp ../syswow64/cmd.exe /usr/lib/not/c/w16/CMD32.EXE'   # (WIN16_EXEC: a 32-bit program beside it, as a stub's setup)
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=2G ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=150 APPWINRT=1 APP32DLLS="$a32" APP="ntdos.exe C:/w16/WIN16OK.EXE $expect C:/w16" APPFILES="$files" APPPRE="$pre" \
  APPSHOT="$w" "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${WIN16_GUI:-} ]] && echo "win16-check: pictures: $(cd "$w" && ls *.ppm 2>/dev/null | tr '\n' ' ')"
[[ -n ${WIN16_SHOT:-} ]] && mkdir -p "$WIN16_SHOT" && cp "$w"/*.ppm "$WIN16_SHOT"/ 2>/dev/null   # (WIN16_SHOT=dir: kept)
ok=1
needs=('rulsw: app> ntdos: ok' 'rulsw: app status 0')
needs+=('rulsw: app> ntdos: waited 0, exit 0')   # (otvdm ends with the last task: 0068)
for l in "${needs[@]}"; do
  grep -aqxF "$l" "$w/out" || { echo "win16-check: missing: $l"; ok=0; }
done
grep -a 'ntdos:\|otvdm\|not implemented\|unhandled' "$w/out" | head -30
[[ -n ${WIN16_LOG:-} ]] && cp "$w/out" "$WIN16_LOG"
if ((ok)); then echo "win16-check: PASS"; else echo "win16-check: FAILED"; exit 1; fi
