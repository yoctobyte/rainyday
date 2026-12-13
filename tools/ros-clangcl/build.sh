#!/usr/bin/env bash
# ReactOS DLLs built with clang-cl on Linux, for ticket 0139's experiment (the compiler's own SEH, not gcc's PSEH).
# Needs clang-cl, lld-link and llvm-{lib,rc,mt} 20 or later (Ubuntu's llvm-21 here), binutils' x86_64-w64-mingw32
# windmc, gcc and as, and the gcc build dir next to it (its GNU-form ksamd64.inc for the asm). The tree is changed
# by tree.patch (case of a directory, host tools on Linux, MMX intrinsics gone in clang 20, an MSVC-only link
# flag); the tree's own patches (ros-build) are expected applied first. kernel32 also needs patch 0008's
# BaseProcessInitPostImport not twice at 0x502.
#   tools/ros-clangcl/build.sh TARGET...      (ROS_TREE: the tree, default /scratch/rainyday/ros-56ca095)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
export ROS_TREE=${ROS_TREE:-/scratch/rainyday/ros-56ca095}
t=$ROS_TREE/output-clangcl-amd64/tools
mkdir -p "$t"
for f in cl ml64 rc; do ln -sf "$here/$f" "$t/$f"; done
ln -sf "$(command -v lld-link)" "$t/link"
ln -sf "$(command -v llvm-lib || echo /usr/lib/llvm-21/bin/llvm-lib)" "$t/lib"
ln -sf "$(command -v llvm-mt || echo /usr/lib/llvm-21/bin/llvm-mt)" "$t/mt"
ln -sf "$(command -v x86_64-w64-mingw32-windmc)" "$t/mc"
git -C "$ROS_TREE" apply --check "$here/tree.patch" 2>/dev/null && git -C "$ROS_TREE" apply "$here/tree.patch"
cd "$ROS_TREE/output-clangcl-amd64"
export PATH=$t:$PATH
[[ -f build.ninja ]] || nice -n 10 cmake -G Ninja -DENABLE_CCACHE:BOOL=0 -DCMAKE_TOOLCHAIN_FILE:FILEPATH="$here/toolchain-clangcl.cmake" \
  -DROS_TREE="$ROS_TREE" -DROS_CLANGCL_TOOLS="$t" -DARCH:STRING=amd64 -DUSE_CLANG_CL:BOOL=1 -DCMAKE_BUILD_TYPE=Release .. > cmake.log
nice -n 10 ninja -j2 "$@"
