#!/usr/bin/env bash
# Rainyday's patched ReactOS DLLs (ticket 0084): ReactOS at the commit of
# the live CD the tests take their DLLs from, Rainyday's patches
# (not/reactos/*.patch) on top, built with gcc (mingw-w64); the DLLs that
# change are copied to OUT (and patched programs, ftp). The other DLLs stay the ISO's: the patched
# ones replace them file for file (the same exports, the same ABI).
#   tools/ros-build.sh [OUT]    (default /scratch/rainyday/ros-patched)
# Needs: git, cmake, ninja, bison, flex, x86_64-w64-mingw32-gcc and -g++.
# The patches keep ReactOS working unpatched as well: each change falls
# back to ReactOS's own way when Rainyday's NOT is not there.
set -e
here=$(cd "$(dirname "$0")" && pwd)
commit=${ROS_COMMIT:-0db2415442da18342be8a834c3b97a2ea4be1740}   # (reactos-livecd-0.4.17-dev-1354-g0db2415)
src=${ROS_SRC:-/scratch/rainyday/ros-$(echo "$commit" | cut -c1-7)}
out=${1:-/scratch/rainyday/ros-patched}
if [[ ! -d $src/.git ]]; then
  mkdir -p "$src"
  git -C "$src" init -q
  git -C "$src" remote add origin https://github.com/reactos/reactos.git
  git -C "$src" fetch -q --filter=blob:none origin master
fi
git -C "$src" checkout -q -f -B rainyday-patched "$commit"   # (a clean tree: the patches anew)
git -C "$src" clean -qfd dll
for p in "$here"/../not/reactos/*.patch; do git -C "$src" apply "$p"; done
cp "$here/../not/kusd_clock.h" "$src/dll/win32/kernel32/client/kusd_clock.h"
[[ -f $src/output-MinGW-amd64/build.ninja ]] || (cd "$src" && ROS_ARCH=amd64 ./configure.sh -DCMAKE_BUILD_TYPE=Release >/dev/null)
dlls="kernel32 comdlg32 ws2_32 iphlpapi winmm comctl32 shell32 shlwapi shcore uxtheme dwmapi"   # (the patched ones, each dll/win32/NAME; comctl32 also winsxs's; shlwapi: with shell32 from the same tree, its QuerySourceCreateFromKey, 0112)
mods="win32ss/user/user32"     # (patched DLLs elsewhere: each DIR/NAME, NAME.dll)
files="dll/win32/kernelbase/kernelbase_ros.dll"   # (others: by their path, the target their name; shlwapi's imports)
progs="base/applications/network/ftp base/applications/taskmgr base/applications/msconfig"  # (patched programs: each DIR/NAME, NAME.exe)
nice -n19 ninja -C "$src/output-MinGW-amd64" -j2 $dlls $(for p in $mods $progs; do echo "${p##*/}"; done) $(for f in $files; do f=${f##*/}; echo "${f%.*}"; done)
mkdir -p "$out"
for d in $dlls; do cp "$src/output-MinGW-amd64/dll/win32/$d/$d.dll" "$out/"; done
for m in $mods; do cp "$src/output-MinGW-amd64/$m/${m##*/}.dll" "$out/"; done
for f in $files; do cp "$src/output-MinGW-amd64/$f" "$out/"; done
for p in $progs; do cp "$src/output-MinGW-amd64/$p/${p##*/}.exe" "$out/"; done
# ntdll from the commit the tests' system32 is really from (its ntoskrnl says so: 0.4.16-dev-2669-g56ca095, not the
# 0db2415 of the ISO's name), in a tree of its own with the patches that touch dll/ntdll only: ntdll and that
# kernel32 go together (0129: between the two, RTL's and kernel32's environment variables changed together, and a
# 0db2415 ntdll under the older kernel32 lost a variable whose buffer fits it exactly)
ntcommit=${ROS_NTDLL_COMMIT:-56ca095a4c265b4755a74c54dbffab422ebbf47c}
ntsrc=${ROS_NTDLL_SRC:-/scratch/rainyday/ros-$(echo "$ntcommit" | cut -c1-7)}
git -C "$src" cat-file -e "$ntcommit^{commit}" 2>/dev/null || git -C "$src" fetch -q --filter=blob:none origin "$ntcommit"
[[ -e $ntsrc/.git ]] || git -C "$src" worktree add -q -f "$ntsrc" "$ntcommit"
git -C "$ntsrc" checkout -q -f --detach "$ntcommit"
git -C "$ntsrc" clean -qfd dll/ntdll
for p in "$here"/../not/reactos/*.patch; do
  grep -q '^diff --git a/dll/ntdll/' "$p" && git -C "$ntsrc" apply "$p"
done
[[ -f $ntsrc/output-MinGW-amd64/build.ninja ]] || (cd "$ntsrc" && ROS_ARCH=amd64 ./configure.sh -DCMAKE_BUILD_TYPE=Release >/dev/null)
nice -n19 ninja -C "$ntsrc/output-MinGW-amd64" -j2 ntdll
cp "$ntsrc/output-MinGW-amd64/dll/ntdll/ntdll.dll" "$out/"
echo "ros-build: $out: $(cd "$out" && echo *)"
