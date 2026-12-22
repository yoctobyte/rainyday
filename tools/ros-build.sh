#!/usr/bin/env bash
# Rainyday's patched ReactOS DLLs (ticket 0084): ReactOS with Rainyday's patches (not/reactos/*.patch) on top,
# built with clang-cl (0142: the compiler's own SEH; gcc's PSEH emulation on amd64 loses try scopes, 0139) through
# tools/ros-clangcl; the DLLs that change are copied to OUT (and patched programs: ftp, taskmgr, msconfig). The
# other DLLs stay the system32's: the patched ones replace them file for file.
#   tools/ros-build.sh [OUT]    (default /scratch/rainyday/ros-patched)
# Needs: git, cmake, ninja, bison, flex, clang-cl, lld-link and llvm-{lib,rc,mt,ml} 20 or later, binutils'
# x86_64-w64-mingw32 windmc, gcc (as an assembler) and -objdump.
#
# Two trees (0129):
#  - the core, from the commit the system32 really is (ROS_SYSTEM32's ntoskrnl names it; ROS_COMMIT, if given,
#    must be the same, or this stops): ntdll, kernel32, user32 and the rest share private ABIs with the system32's
#    DLLs (0129: ntdll's and kernel32's environment variables changed together between two commits, and a ntdll
#    from the later one under the earlier kernel32 lost variables). Where a patch was written for another commit,
#    not/reactos/<commit, 7>/ holds its version for this one (same name); a patch only there is applied too.
#  - the shell set, from ROS_SHELL_COMMIT (0db2415): shell32 and comdlg32, with what they import from the same
#    tree (shlwapi, shcore, kernelbase_ros). Their patches build on Vista shell code the system32's commit has
#    not yet (IShellItem, SHCreateItemFromParsingName...); they talk to the rest by public exports only, and
#    tools/ros-imports-check.py checks at the end that every import of every DLL in OUT is there.
# The patches keep ReactOS working unpatched as well: each change falls back to ReactOS's own way when
# Rainyday's NOT is not there.
set -e
here=$(cd "$(dirname "$0")" && pwd)
pdir=$here/../not/reactos
out=${1:-/scratch/rainyday/ros-patched}
sys32=${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}
syscommit=$(strings -a "$sys32/ntoskrnl.exe" 2>/dev/null | grep -o 'Commit [0-9a-f]\{40\}' | head -1 | cut -d' ' -f2)
[[ -n $syscommit ]] || { echo "ros-build: no commit in $sys32/ntoskrnl.exe" >&2; exit 1; }
commit=${ROS_COMMIT:-$syscommit}
[[ $commit == "$syscommit" ]] || {
  echo "ros-build: ROS_COMMIT $commit is not the system32's commit ($syscommit, $sys32/ntoskrnl.exe)" >&2; exit 1; }
pin() { sed -n "s/^$1=\([^ #]*\).*/\1/p" "$here/../not/upstream.conf"; }   # (not/upstream.conf: 0146)
[[ $commit == "$(pin ROS_CORE_COMMIT)" ]] || {
  echo "ros-build: the system32's commit $commit is not not/upstream.conf's ROS_CORE_COMMIT" >&2; exit 1; }
shcommit=${ROS_SHELL_COMMIT:-$(pin ROS_SHELL_COMMIT)}
work=${ROS_WORK:-${SEVEN_CACHE:-/scratch/rainyday}}   # (where the trees go; on seven its cache)
repo=${ROS_REPO:-$work/ros-0db2415}   # (the clone; each commit a worktree of it: /scratch/rainyday/ros-<7>)
if [[ ! -d $repo/.git ]]; then
  mkdir -p "$repo"
  git -C "$repo" init -q
  git -C "$repo" remote add origin https://github.com/reactos/reactos.git
  git -C "$repo" fetch -q --filter=blob:none origin master
fi
shell_patch() { grep -q '^+++ b/dll/win32/\(shell32\|comdlg32\)/' "$1"; }
# tree COMMIT WHICH(core|shell): a clean tree of COMMIT with its patches; prints its path
tree() {
  local c=$1 which=$2 short=${1:0:7} t n p
  t=$work/ros-$short
  git -C "$repo" cat-file -e "$c^{commit}" 2>/dev/null || git -C "$repo" fetch -q --filter=blob:none origin "$c"
  [[ -e $t/.git ]] || git -C "$repo" worktree add -q -f --detach "$t" "$c"
  git -C "$t" checkout -q -f --detach "$c"
  git -C "$t" clean -qfd dll win32ss base
  for n in $( (cd "$pdir" && ls *.patch; [[ -d $pdir/$short ]] && (cd "$pdir/$short" && ls *.patch)) | sort -u); do
    p=$pdir/$short/$n; [[ -f $p ]] || p=$pdir/$n
    shell_patch "$p" && [[ $which == core ]] && continue   # (the shell tree takes all: its import libraries
                                                           #  then have kernel32's exports that shell32 imports)
    git -C "$t" apply "$p" || { echo "ros-build: $n does not apply at $short (a version in not/reactos/$short/?)" >&2; return 1; }
  done
  echo "$t"
}
mkdir -p "$out"
bld=$here/ros-clangcl
if [[ -n ${SEVEN_CACHE:-} ]]; then      # (on seven: the toolchain where CMake's cache can keep finding it, as ros-system32's)
  mkdir -p "$work/ros-clangcl" && cp -a "$here/ros-clangcl/." "$work/ros-clangcl/" && bld=$work/ros-clangcl
fi
# the core
src=$(tree "$commit" core)
cp "$here/../not/kusd_clock.h" "$src/dll/win32/kernel32/client/kusd_clock.h"
dlls="kernel32 ws2_32 iphlpapi winmm comctl32 uxtheme dwmapi avrt msvcrt schannel crypt32 advapi32"   # (advapi32: SDDL's OW, 0161; each dll/win32/NAME; comctl32 also winsxs's; avrt: not on the CD, 0132; msvcrt, schannel, crypt32: 0133)
mods="win32ss/user/user32 dll/ntdll win32ss/printing/providers/localspl win32ss/gdi/gdi32"     # (patched DLLs elsewhere: each DIR/NAME, NAME.dll; localspl: 0134; gdi32: 0137)
drvs="win32ss/printing/base/winspool"   # (patched .drv DLLs: each DIR/NAME, NAME.drv; winspool: 0137)
progs="base/applications/network/ftp base/applications/taskmgr base/applications/msconfig"  # (each DIR/NAME, NAME.exe)
ROS_TREE=$src nice -n19 "$bld/build.sh" $dlls $(for p in $mods $drvs $progs; do echo "${p##*/}"; done) >&2
for d in $dlls; do cp "$src/output-clangcl-amd64/dll/win32/$d/$d.dll" "$out/"; done
for m in $mods; do cp "$src/output-clangcl-amd64/$m/${m##*/}.dll" "$out/"; done
for m in $drvs; do cp "$src/output-clangcl-amd64/$m/${m##*/}.drv" "$out/"; done
for p in $progs; do cp "$src/output-clangcl-amd64/$p/${p##*/}.exe" "$out/"; done
# the shell set
src=$(tree "$shcommit" shell)
sdlls="comdlg32 shell32 shlwapi shcore"   # (shlwapi: with shell32 from the same tree, its QuerySourceCreateFromKey, 0112)
files="dll/win32/kernelbase/kernelbase_ros.dll"   # (by path: shlwapi's imports)
ROS_TREE=$src nice -n19 "$bld/build.sh" $sdlls $(for f in $files; do f=${f##*/}; echo "${f%.*}"; done) >&2
for d in $sdlls; do cp "$src/output-clangcl-amd64/dll/win32/$d/$d.dll" "$out/"; done
for f in $files; do cp "$src/output-clangcl-amd64/$f" "$out/"; done
echo "ros-build: $out: $(cd "$out" && echo *)"
python3 -I "$here/ros-imports-check.py" "$out" "$sys32"
