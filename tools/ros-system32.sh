#!/usr/bin/env bash
# NOT's whole ReactOS userland from one commit (ticket 0149, option A; the owner's go of 2026-12-22): ReactOS's live
# CD built with clang-cl (tools/ros-clangcl) with all of Rainyday's patches (not/reactos/*.patch, a commit's own
# versions in not/reactos/<commit, 7>/), then its reactos/ tree (system32, Fonts, winsxs, ...) assembled from the
# live CD's own file list. Kernel-mode parts that fail (ntoskrnl's and the HAL's MASM, boot video) are left out:
# NOT runs none of them. The result is a ROS_SYSTEM32 for the tests (OUT/system32) whose DLLs are all patched
# already (a COMMIT file beside it): tools/ros-default.sh makes it the default, with ROS_PATCHED empty.
#   tools/ros-system32.sh [COMMIT [OUT]]   (default: not/upstream.conf's ROS_ONE_COMMIT, origin/master the newest; OUT default /scratch/rainyday/ros-<7>-sys)
#   ROS_REPO=the clone (default /scratch/rainyday/ros-0db2415)  ROS_WORK=where the trees go (default /scratch/rainyday)
#   ROS_JOBS=threads (default 2)  ROS_ARCH=amd64 (default) or i386 (32-bit, 0200: OUT default ros-<7>-sys32)
# On seven (its job queue, the low lane; the tree in $SEVEN_CACHE, the result in $SEVEN_OUT):
#   seven --low -c 8 -m 16 -t 12h -d -- 'ROS_JOBS=8 tools/ros-system32.sh'
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
pdir=$here/../not/reactos
work=${ROS_WORK:-${SEVEN_CACHE:-/scratch/rainyday}}
repo=${ROS_REPO:-$work/ros-0db2415}
source "$here/../not/upstream.conf"     # (ROS_ONE_COMMIT: the default commit; origin/master names the newest)
if [[ -n ${ROS_SRC:-} ]]; then          # (offline, on site: the pinned commit's source archive, checked, no git fetch)
  c=$ROS_ONE_COMMIT s=${c:0:7} t=$work/ros-$s
  [[ -z ${1:-} || $1 == "$c" ]] || { echo "ros-system32: ROS_SRC builds ROS_ONE_COMMIT only ($c)" >&2; exit 1; }
  h=$(sha256sum "$ROS_SRC" | cut -d' ' -f1)
  [[ $h == "$ROS_ONE_SRC_SHA256" ]] || { echo "ros-system32: $ROS_SRC: SHA-256 $h, not ROS_ONE_SRC_SHA256" >&2; exit 1; }
  out=${2:-${SEVEN_OUT:+$SEVEN_OUT/ros-$s-sys}}; out=${out:-$work/ros-$s-sys}
  echo "ros-system32: ReactOS $c from $ROS_SRC, tree $t, out $out"
  mkdir -p "$t" || exit 1
  # (a clean tree each time but the build's output: unpacked over itself, the patched files put back first)
  find "$t" -mindepth 1 -maxdepth 1 ! -name 'output-clangcl-*' -exec rm -rf {} + &&
    tar -xzf "$ROS_SRC" -C "$t" --strip-components=1 || exit 1
else
if [[ ! -d $repo/.git ]]; then
  mkdir -p "$repo" && git -C "$repo" init -q && git -C "$repo" remote add origin https://github.com/reactos/reactos.git
fi
git -C "$repo" fetch -q --filter=blob:none origin master || { echo "ros-system32: fetch failed" >&2; exit 1; }
c=$(git -C "$repo" rev-parse "${1:-$ROS_ONE_COMMIT}^{commit}") || exit 1
s=${c:0:7} t=$work/ros-$s
out=${2:-${SEVEN_OUT:+$SEVEN_OUT/ros-$s-sys}}; out=${out:-$work/ros-$s-sys}
echo "ros-system32: ReactOS $c ($(git -C "$repo" log -1 --format=%cd "$c")), tree $t, out $out"
[[ -e $t/.git ]] || git -C "$repo" worktree add -q -f --detach "$t" "$c" || exit 1
git -C "$t" checkout -q -f --detach "$c" && git -C "$t" clean -qfd -e 'output-clangcl-*' || exit 1
fi
arch=${ROS_ARCH:-amd64}; export ROS_ARCH=$arch
if [[ $arch == i386 && -z ${2:-} ]]; then out=${out%-sys}-sys32; fi
echo "ros-system32: $arch, out $out"
bad=0
for n in $( (cd "$pdir" && ls *.patch; [[ -d $pdir/$s ]] && (cd "$pdir/$s" && ls *.patch)) | sort -u); do
  p=$pdir/$s/$n; [[ -f $p ]] || p=$pdir/$n
  git -C "$t" apply "$p" || { echo "ros-system32: $n does not apply at $s (a version in not/reactos/$s/?)" >&2; bad=1; }
done
((bad)) && exit 1
cp "$here/../not/kusd_clock.h" "$t/dll/win32/kernel32/client/kusd_clock.h"
bld=$here/ros-clangcl
if [[ -n ${SEVEN_CACHE:-} ]]; then      # (the job's checkout goes away: CMake's cache keeps the toolchain's path, so a copy
  mkdir -p "$work/ros-clangcl"          #  that stays, in the cache)
  cp -a "$here/ros-clangcl/." "$work/ros-clangcl/"
  bld=$work/ros-clangcl
fi
ROS_TREE=$t ROS_ARCH=$arch "$bld/build.sh" -k 0 livecd > "$t/build.log" 2>&1
echo "ros-system32: build rc $? ($(grep -c 'FAILED:' "$t/build.log") failed edges)"
grep 'FAILED:' "$t/build.log" | cut -c1-160 | sed 's/^/ros-system32: /'
rm -rf "$out" && mkdir -p "$out" || exit 1
n=0 miss=0
while IFS='=' read -r dst src; do
  [[ $dst == reactos/* ]] || continue
  dst=${dst#reactos/}
  mkdir -p "$out/$(dirname "$dst")"
  if [[ -f $src ]]; then cp "$src" "$out/$dst"; n=$((n+1)); else echo "ros-system32: missing $dst"; miss=$((miss+1)); fi
done < "$t/output-clangcl-$arch/boot/livecd.Release.lst"
echo "$c" > "$out/COMMIT"
cp "$t/build.log" "$out/build.log"
echo "ros-system32: $out: $n files, $miss missing"
