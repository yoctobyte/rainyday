#!/usr/bin/env bash
# SDL 2's renderer on Direct3D 9 and Direct3D 11 through NOT (ticket 0152): user/sdlrender.c with SDL's own
# SDL2.dll (2.32.10, libsdl-org's mingw build, unchanged: its D3D11 renderer's shaders compiled by Microsoft's fxc,
# with their Direct3D 9 part), over Wine 11's d3d9, d3d11 and dxgi on
# wined3d and Mesa's opengl32 (softpipe: tools/mesa-build.sh), in rulswtest's APP mode: direct3d first (APPPRE), opengl next (SDL's own GL renderer on Mesa's WGL, 0161),
# then direct3d11. Each must get the backend asked for and read back red at the middle, blue at a corner; on
# softpipe direct3d11's draws come out empty (wined3d at feature level 9_3, as tools/d3d11-check.sh's triangle), so
# there only its device and blue clear are checked. NOTGPU=1: through not-gpu (Mesa's virgl over the host's GL,
# wined3d at 11_0, as tools/d3d11-check.sh), 3 GiB: both drawn and checked.
#   tools/sdlrender-check.sh KERNEL BUSYBOX [PICTURE-DIR]
#   SDL_LOG=FILE: the whole run's output kept there
#   WINE_PE=dir, MESA_OUT=dir, ROS_SYSTEM32: as tools/d3d11-check.sh's
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
ver=2.32.10 sum=83a5d74012311edc3c0d40ea6faecbe57ad692aa033fa5dc273cc937e3938ff2
sdl=${SDL_DIR:-/scratch/rainyday/us/sdl2}
X=$sdl/x/SDL2-$ver/x86_64-w64-mingw32
if [[ ! -f $X/bin/SDL2.dll ]]; then
  mkdir -p "$sdl/dl" "$sdl/x"
  t=$sdl/dl/SDL2-devel-$ver-mingw.tar.gz
  [[ -s $t ]] || curl -sfL -o "$t" "https://github.com/libsdl-org/SDL/releases/download/release-$ver/SDL2-devel-$ver-mingw.tar.gz" ||
    { echo "sdlrender-check: cannot fetch SDL $ver"; exit 1; }
  echo "$sum  $t" | sha256sum -c --quiet || { echo "sdlrender-check: SDL's archive: wrong sha256"; exit 1; }
  tar -C "$sdl/x" -xzf "$t" || exit 1
fi
wine=${WINE_PE:-/scratch/rainyday/us/wine/out}
[[ -n ${WINE_PE:-} || -f $wine/wined3d.dll ]] || "$here/wine-build.sh" "$wine" || exit 1
gpu=${NOTGPU:-0}
if ((gpu)); then
  mesa=${MESA_OUT:-${MESA_DIR:-/scratch/rainyday/us/mesa}/out-notgpu}
  ov=${NOTGPU_OVERLAY:-/scratch/rainyday/us/notgpu-overlay}
  [[ -f $mesa/opengl32.dll ]] || NOTGPU=1 "$here/mesa-build.sh" "$mesa" || exit 1
  [[ -f $ov/alp.tar ]] || "$here/notgpu-overlay.sh" "$ov" || exit 1
else
  mesa=${MESA_OUT:-${MESA_DIR:-/scratch/rainyday/us/mesa}/out}
  [[ -f $mesa/opengl32.dll && -f $mesa/libgallium_wgl.dll ]] || "$here/mesa-build.sh" "$mesa" || exit 1
fi
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-sdl.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -I"$X/include" -o "$w/sdlrender.exe" "$here/../user/sdlrender.c" -L"$X/lib" -lSDL2 || exit 1
wdlls="d3d9.dll d3d11.dll dxgi.dll wined3d.dll"
files="sdlrender.exe=$w/sdlrender.exe SDL2.dll=$X/bin/SDL2.dll opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll"
for d in $wdlls; do [[ -f $wine/$d ]] || { echo "sdlrender-check: no $wine/$d"; exit 1; }; files+=" $d=$wine/$d"; done
pre="cp /tmp/sdlrender.exe /tmp/SDL2.dll /tmp/opengl32.dll /tmp/libgallium_wgl.dll $(for d in $wdlls; do printf '/tmp/%s ' $d; done).
timeout -s KILL 90 ./sdlrender.exe direct3d 3 > /tmp/bg-d3d9.out 2>&1; echo \"sdlrender status \$?\" >> /tmp/bg-d3d9.out
timeout -s KILL 90 ./sdlrender.exe opengl 3 > /tmp/bg-gl.out 2>&1; echo \"sdlrender status \$?\" >> /tmp/bg-gl.out"
mem=2G extra=200     # (0161: OpenGL straight from the program, SDL's opengl renderer on Mesa's WGL, after direct3d)
if ((gpu)); then
  files+=" alp.tar=$ov/alp.tar not-gpu.sh=$ov/not-gpu.sh"
  pre='mkdir -p /opt/alp && tar -xf /tmp/alp.tar -C /opt/alp && rm /tmp/alp.tar; cp /tmp/not-gpu.sh /usr/lib/not/not-gpu; chmod 755 /usr/lib/not/not-gpu
'"$pre"
  mem=3G extra=400
fi
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=$mem APPEXTRA=$extra APPWINRT=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=90 APPSHOT="$w/shot" APPDLLS='advapi32.dll gdi32.dll user32.dll' APP='sdlrender.exe direct3d11 3' \
  APPFILES="$files" APPPRE="$pre" "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
for l in 'rulsw: bg-d3d9.out> sdlrender: renderer direct3d' 'rulsw: bg-d3d9.out> sdlrender: ok' \
         'rulsw: bg-d3d9.out> sdlrender status 0' \
         'rulsw: bg-gl.out> sdlrender: renderer opengl' 'rulsw: bg-gl.out> sdlrender: ok' 'rulsw: bg-gl.out> sdlrender status 0' \
         'rulsw: app> sdlrender: renderer direct3d11'; do
  grep -aqxF "$l" "$w/out" || { echo "sdlrender-check: missing: $l"; ok=0; }
done
if ((gpu)); then   # (softpipe: wined3d at 9_3, where SDL's D3D11 draws come out empty, as d3d11tri's: the clear checked)
  for l in 'rulsw: app> sdlrender: ok' 'rulsw: app status 0'; do
    grep -aqxF "$l" "$w/out" || { echo "sdlrender-check: missing: $l"; ok=0; }
  done
else
  grep -aq '^rulsw: app> sdlrender: [0-9]* frames; at the middle [0-9a-f]*, at a corner 0000ff$' "$w/out" ||
    { echo "sdlrender-check: missing: direct3d11's blue clear"; ok=0; }
fi
grep -a 'sdlrender\|not implemented\|unhandled\|no exception dispatch' "$w/out" | head -30
[[ -n ${SDL_LOG:-} ]] && cp "$w/out" "$SDL_LOG"
[[ -n ${3:-} ]] && mkdir -p "$3" && cp "$w"/shot/*.ppm "$3"/ 2>/dev/null
if ((ok)); then echo "sdlrender-check: PASS"; else echo "sdlrender-check: FAILED"; exit 1; fi
