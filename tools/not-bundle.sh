#!/usr/bin/env bash
# NOT into a root directory (ticket 0084): /bin/not, its helpers
# (/usr/lib/not: peload, not-x11, not-ppm, not-portal), and ReactOS's programs PROG...
# with every DLL they import (delay-loaded ones and export forwarders'
# DLLs too, lpk.dll, the side-by-side assemblies: comctl32 v6 and theirs),
# ReactOS's fonts and NOT's own (OpenDyslexic), the registry.
#   tools/not-bundle.sh ROOT PROG.EXE...
#   ROS_SYSTEM32=dir  ReactOS's system32 (its ../winsxs, ../Fonts beside it)
#   NOTCC="gcc ..."   how NOT is built (default static gcc); X11=0: no not-x11
#   ROS_INF=file      ReactOS's syssetup.inf (default $ROS_SYSTEM32/../inf/syssetup.inf): with it, the COM DLLs
#                     it lists, regsvr32 and not-register, which registers them at NOT's first start (0098)
#   WINE_PE=dir       Wine's 64-bit PE DLLs (default WINE_OUT, below): with them, the VS 2015+ runtime
#                     (tools/not-winrt.sh: Wine's vcruntime140, msvcp140, the UCRT's API sets over ucrtbase; 0100)
#   MESA_OUT=dir      Mesa's GL (tools/mesa-build.sh; default /scratch/rainyday/us/mesa/out): with it, its
#                     opengl32 (GL 3.3, softpipe) in ReactOS's one's place, and Direct3D 9 (d3d9, wined3d) over it (0104)
#   WINE_OUT=dir      Wine's DLLs taken whole (tools/wine-build.sh, at not/upstream.conf's WINE_TAG; default
#                     /scratch/rainyday/us/wine/out): with them, Direct3D 10 and 11, DXGI, Direct2D (0145)
#   ROS_PATCHED=dir   Rainyday's patched DLLs (tools/ros-build.sh; default /scratch/rainyday/ros-patched):
#                     each replaces the ISO's (comdlg32: the host desktop's file chooser), and patched programs
set -euo pipefail
for v in $(compgen -e | grep '^NNT'); do n=NOT${v#NNT}; [[ -n ${!n+x} ]] || export "$n=${!v}"; done   # (the names before 2026-12-08)
here=$(cd "$(dirname "$0")" && pwd)
root=$1; shift
s32=${ROS_SYSTEM32:?ROS_SYSTEM32: ReactOS system32}
. "$here/ros-default.sh"   # (ROS_PATCHED: none for the one-commit tree, patched throughout; 0149)
CC=${NOTCC:-gcc -O2 -Wall -static}
b=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-notb.XXXXXX")
trap 'rm -rf -- "$b"' EXIT
$CC -I"$here/../include/uapi" -o "$b/not" "$here"/../not/not.c "$here"/../not/nt_*.c -lm
${CC/-static/-static-pie} -I"$here/../include/uapi" -o "$b/peload" "$here/../not/peload.c"
$CC -I"$here/../include/uapi" -I"$here/../not" -o "$b/not-ppm" "$here/../not/not-ppm.c"
[[ ${X11:-1} == 0 ]] || $CC -I"$here/../not" -o "$b/not-x11" "$here/../not/not-x11.c" -lxcb-shape -lxcb-shm -lxcb-xfixes -lxcb -lXau -lXdmcp
$CC -I"$here/../not" -o "$b/not-portal" "$here/../not/not-portal.c"     # (the desktop portal's file chooser: 0122)
install -D -m 755 "$b/not" "$root/bin/not"
for f in peload not-ppm not-x11 not-portal; do [[ -f $b/$f ]] && install -D -m 755 "$b/$f" "$root/usr/lib/not/$f"; done
d=$root/usr/lib/not/c/ReactOS
mkdir -p "$d/system32/config" "$d/Fonts" "$d/winsxs/manifests" "$root/var/lib/not"
peimports() {                           # (imports, delay-loaded ones, export forwarders' DLLs)
  x86_64-w64-mingw32-objdump -p "$1" | sed -n 's/.*DLL Name: //p; s/.*Forwarder RVA -- \([^.]*\)\..*/\1.dll/p'
  "$here/pe-delay-imports.py" "$1"
}
todo=("$@" lpk.dll ntdll.dll kernel32.dll c_1252.nls c_437.nls l_intl.nls c_20127.nls
      locale.nls normnfc.nls normnfd.nls normnfkc.nls normnfkd.nls normidna.nls   # (a later ReactOS's, if there: 0149)
      msafd.dll mswsock.dll wshtcpip.dll rasadhlp.dll   # (Winsock's provider and helpers: ws2_32 loads them by name)
      schannel.dll rsaenh.dll)  # (TLS: secur32 loads schannel by name; crypt32 hashes with rsaenh: 0102)
inf=${ROS_INF:-$s32/../inf/syssetup.inf}
if [[ -f $inf ]]; then                  # (ReactOS's second setup stage: its COM DLLs registered, not-register)
  install -D -m 644 "$inf" "$d/inf/syssetup.inf"
  install -D -m 755 "$here/../not/not-register" "$root/usr/lib/not/not-register"
  todo+=(regsvr32.exe atl100.dll stdole2.tlb stdole32.tlb mshtml.tlb $(tr -d '\r' < "$inf" | sed -n '/^\[OleControlDlls\]/,/^\[/s/^11,,\([^,]*\),.*/\1/p'))
else
  echo "not-bundle: no syssetup.inf ($inf): COM DLLs not registered (ROS_INF=)" >&2
fi
todo+=($("$here/not-service-files.sh"))   # (ReactOS's services: their programs and DLLs, not-start starts them: 0099)
install -D -m 755 "$here/../not/not-start" "$root/usr/lib/not/not-start"
install -D -m 755 "$here/../not/not-print" "$root/usr/lib/not/not-print"   # (the host's printers' jobs to CUPS: 0137)
NOTCC="$CC" "$here/not-audio-build.sh" "$b"     # (sound: winmm's driver and its helper, 0101)
x86_64-w64-mingw32-gcc -O2 -Wall -shared -o "$b/notext.dll" "$here/../not/drv/notext.c" "$here/../not/drv/notext.def" -lntdll   # (0119)
x86_64-w64-mingw32-gcc -O2 -Wall -shared -o "$b/vulkan-1.dll" "$here/../not/drv/notvk.c" "$here/../not/drv/notvk.def"   # (Vulkan's loader with no driver)
install -D -m 755 "$b/not-audio" "$root/usr/lib/not/not-audio"
todo+=(winmm.dll msacm32.dll msacm32.drv)
mesa=${MESA_OUT:-${MESA_DIR:-/scratch/rainyday/us/mesa}/out}
[[ -f $mesa/opengl32.dll && -f $mesa/libgallium_wgl.dll ]] && todo+=(opengl32.dll)   # (3D: 0104)
[[ -f $mesa/opengl32.dll && ! -f ${WINE_OUT:-/scratch/rainyday/us/wine/out}/d3d9.dll ]] && todo+=(d3d9.dll d3dwine.dll)   # (ReactOS's
                                        #  Direct3D 9, on its 2018 wined3d, only without Wine's: 0145)
wineout=${WINE_OUT:-/scratch/rainyday/us/wine/out}
wdlls=$(cd "$wineout" 2>/dev/null && ls *.dll 2>/dev/null | grep -v '^vcruntime140\|^msvcp140' || true)   # (the runtime: not-winrt's)
for f in $wdlls; do for i in $(peimports "$wineout/$f" | sort -u); do todo+=("$i"); done; done   # (what they import from ReactOS)
winepe=${WINE_PE:-$wineout}
[[ -f $winepe/vcruntime140.dll ]] && todo+=(ucrtbase.dll)   # (the runtime's base: not-winrt below)
for f in "$s32"/../winsxs/*_*/*.dll; do
  [[ -f $f ]] && for i in $(peimports "$f" | sort -u); do todo+=("$i"); done
done
seen=" "
while ((${#todo[@]})); do
  f=${todo[0]}; todo=("${todo[@]:1}")
  lf=$(ls "$s32" | grep -ix -- "$f" | head -1) || true
  [[ -z $lf || $seen == *" $lf "* ]] && continue
  seen+="$lf "
  cp "$s32/$lf" "$d/system32/"
  case $lf in *.nls|*.tlb) continue;; esac
  for i in $(peimports "$s32/$lf" | sort -u); do todo+=("$i"); done
done
[[ -f $s32/../Globalization/Sorting/sortdefault.nls ]] &&    # (a later ReactOS's sort keys: NtGetNlsSectionPtr, 0149)
  install -D -m 644 "$s32/../Globalization/Sorting/sortdefault.nls" "$d/Globalization/Sorting/sortdefault.nls"
chmod 755 "$d"/system32/*.exe "$d"/system32/*.EXE 2>/dev/null || true    # (run as programs: binfmt_misc)
for f in hosts networks protocol services; do     # (Winsock's: getservbyname and the like read them)
  [[ -f $s32/drivers/etc/$f ]] && install -D -m 644 "$s32/drivers/etc/$f" "$d/system32/drivers/etc/$f"
done
for a in "$s32"/../winsxs/*_*; do [[ -d $a ]] && cp -r "$a" "$d/winsxs/"; done
cp "$s32"/../winsxs/manifests/*.manifest "$d/winsxs/manifests/" 2>/dev/null || true
cp "$s32"/../Fonts/*.ttf "$d/Fonts/" 2>/dev/null || true
od=${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/fonts   # (NOT's own face, tools/fetch-fonts.sh; its licence with it: the OFL's terms)
if ls "$od"/OpenDyslexic-*.otf >/dev/null 2>&1; then
  cp "$od"/OpenDyslexic-*.otf "$d/Fonts/"
  cp "$od/OpenDyslexic-OFL.txt" "$d/Fonts/" 2>/dev/null || echo "not-bundle: OpenDyslexic without its licence (tools/fetch-fonts.sh)" >&2
else
  echo "not-bundle: no OpenDyslexic in $od (tools/fetch-fonts.sh): NOT draws its UI in Tahoma" >&2
fi
if [[ -f $winepe/vcruntime140.dll ]]; then
  ROS_SYSTEM32=$s32 WINE_PE=$winepe "$here/not-winrt.sh" "$d/system32" >/dev/null
else
  echo "not-bundle: no Wine PE DLLs in $winepe (WINE_PE=): no VS 2015+ runtime" >&2
fi
install -m 644 "$b/notaud.drv" "$d/system32/notaud.drv"
install -m 644 "$b/mmdevapi.dll" "$d/system32/mmdevapi.dll"   # (NOT's WASAPI: 0124)
install -m 644 "$b/notext.dll" "$d/system32/notext.dll"     # (Windows functions ReactOS lacks: impfix.h points imports here)
install -m 644 "$b/vulkan-1.dll" "$d/system32/vulkan-1.dll"   # (not/drv/notvk.c: programs importing Vulkan load; Vulkan says no driver)
cp "$here/../not/registry/machine.reg" "$here/../not/registry/user.reg" "$root/var/lib/not/"
if [[ -f $mesa/opengl32.dll && -f $mesa/libgallium_wgl.dll ]]; then   # (Mesa's GL for ReactOS's GL 1.1: wined3d needs it)
  cp "$mesa/opengl32.dll" "$d/system32/$(ls "$d/system32" | grep -ix opengl32.dll | head -1 || echo opengl32.dll)"
  cp "$mesa/libgallium_wgl.dll" "$d/system32/libgallium_wgl.dll"
fi
for f in $wdlls; do install -m 644 "$wineout/$f" "$d/system32/$f"; done   # (Wine's, as they are: 0145)
[[ -n $wdlls ]] || echo "not-bundle: no Wine DLLs in $wineout (tools/wine-build.sh): no Direct3D 10/11, Direct2D" >&2
patched=$ROS_PATCHED
for f in "$patched"/*.dll "$patched"/*.exe; do        # (those the closure took, and DLLs the ISO lacks; patched programs too: taskmgr's, msconfig's pages)
  [[ -f $f ]] || continue
  lf=$(ls "$d/system32" | grep -ix -- "${f##*/}" | head -1) || true
  [[ -n $lf ]] && cp "$f" "$d/system32/$lf"
  [[ $f == *.dll && -z $(find "$s32" -maxdepth 1 -iname "${f##*/}" -print -quit) ]] && cp "$f" "$d/system32/"   # (one ReactOS's ISO lacks: dwmapi, 0014)
  for a in "$d"/winsxs/*_*/; do        # (the side-by-side copies too: comctl32, 0010)
    lf=$(ls "$a" | grep -ix -- "${f##*/}" | head -1) || true
    [[ -n $lf ]] && cp "$f" "$a$lf"
  done
done
if [[ -f $s32/winprint.dll ]]; then   # (the spooler's print processor, where ReactOS's setup puts it: 0111)
  mkdir -p "$d/system32/spool/prtprocs/x64" "$d/system32/spool/PRINTERS" && cp "$s32/winprint.dll" "$d/system32/spool/prtprocs/x64/"   # (PRINTERS: its spool files, 0134)
fi
echo "not-bundle: $root: $(wc -w <<< "$seen") files from system32, $(du -sh "$d" | cut -f1)"
