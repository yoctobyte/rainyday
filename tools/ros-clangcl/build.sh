#!/usr/bin/env bash
# ReactOS built with clang-cl on Linux (0139, 0142: the compiler's own SEH, not gcc's PSEH), for tools/ros-build.sh.
# Needs clang-cl, lld-link and llvm-{lib,rc,mt,ml} 20 or later (Ubuntu's llvm-21 here), binutils' x86_64-w64-mingw32
# windmc and gcc (as an assembler). The shims here stand in for MSVC's cl, ml64 and rc. tree.patch is the one
# compatibility patch to ReactOS's build (case of a directory, host tools on Linux, MMX intrinsics gone in clang
# 20, i386 too, an MSVC-only link flag, byte escapes in comdlg32's and tapiui's Romanian strings llvm-rc refuses, rpcrt4's thunks
# from thunks.c's GNU asm instead of its MASM ones), applied after the tree's own
# patches (ros-build), file by file: a part the tree has already is skipped.
#   tools/ros-clangcl/build.sh TARGET...      (ROS_TREE: the tree, default /scratch/rainyday/ros-56ca095;
#                                             ROS_ARCH: amd64, the default, or i386: 32-bit, 0200)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
export ROS_TREE=${ROS_TREE:-/scratch/rainyday/ros-56ca095}
export ROS_ARCH=${ROS_ARCH:-amd64}
[[ $ROS_ARCH == amd64 || $ROS_ARCH == i386 ]] || { echo "ros-clangcl: ROS_ARCH amd64 or i386, not $ROS_ARCH" >&2; exit 1; }
t=$ROS_TREE/output-clangcl-$ROS_ARCH/tools
mkdir -p "$t"
for f in cl ml64 rc; do ln -sf "$here/$f" "$t/$f"; done
ln -sf "$here/link" "$t/link"   # (its i386 import .def rewriting: 0200)
ln -sf "$(command -v llvm-lib || echo /usr/lib/llvm-21/bin/llvm-lib)" "$t/lib"
ln -sf "$(command -v llvm-mt || echo /usr/lib/llvm-21/bin/llvm-mt)" "$t/mt"
ln -sf "$(command -v x86_64-w64-mingw32-windmc)" "$t/mc"
# (file by file: a part ReactOS has made already, as it did for two of them at 0db2415, is skipped)
for f in $(sed -n 's|^+++ b/||p' "$here/tree.patch"); do
  if git -C "$ROS_TREE" apply --include="$f" --check "$here/tree.patch" 2>/dev/null; then
    git -C "$ROS_TREE" apply --include="$f" "$here/tree.patch"
  else   # (made already: every line it adds is in the file)
    awk -v f="$f" '/^diff --git /{on=($0 ~ (" b/" f "$"))} on && /^\+[^+]/{print substr($0,2)}' "$here/tree.patch" |
      while IFS= read -r l; do grep -Fxq -- "$l" "$ROS_TREE/$f" || exit 1; done ||
      { echo "ros-clangcl: tree.patch's $f does not apply to $ROS_TREE" >&2; exit 1; }
  fi
done
cd "$ROS_TREE/output-clangcl-$ROS_ARCH"
# (the rc shim changed since this tree's resources were made: they are made again; ninja does not track the shim)
h=$(sha256sum "$here/rc" | cut -c1-16)
[[ -f .rc-shim && $(cat .rc-shim) == "$h" ]] || { find . -name '*.res' -delete; echo "$h" > .rc-shim; }
# (the same for the link shim's import libraries: made again when it changed)
h=$(sha256sum "$here/link" | cut -c1-16)
[[ -f .link-shim && $(cat .link-shim) == "$h" ]] || { find . -name '*_tmp.lib' -delete; echo "$h" > .link-shim; }
export PATH=$t:$PATH
[[ -f build.ninja ]] || nice -n 10 cmake -G Ninja -DENABLE_CCACHE:BOOL=0 -DCMAKE_TOOLCHAIN_FILE:FILEPATH="$here/toolchain-clangcl.cmake" \
  -DROS_TREE="$ROS_TREE" -DROS_CLANGCL_TOOLS="$t" -DARCH:STRING=$ROS_ARCH -DUSE_CLANG_CL:BOOL=1 -DCMAKE_BUILD_TYPE=Release .. > cmake.log
nice -n 10 ninja -j"${ROS_JOBS:-2}" "$@"   # (ROS_JOBS: threads, default 2: plexus's share)
