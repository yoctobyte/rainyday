#!/usr/bin/env bash
# What tools/rump-build.sh builds from, fetched from GitHub into DIR:
#   tools/rump-fetch.sh DIR
#   DIR/netbsd        NetBSD's source at 6e3f6e42f352: that one commit, and only the
#                     directories the rump kernel and its build need (a partial, sparse
#                     clone: git fetches more by itself when rump-build.sh widens it)
#   DIR/buildrump.sh  at 6cccd46
# Then: SRC=DIR tools/rump-build.sh OUT. Needs git 2.27 or later.
set -euo pipefail
[[ $# == 1 ]] || { echo "usage: $0 DIR" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
nbrev=6e3f6e42f352de1c14b16fbb34bba932cf48d3c2 brrev=6cccd464a9675ce19eaca569b1c9c2837492038c
mkdir -p "$1"; dir=$(cd "$1" && pwd)
for d in netbsd buildrump.sh; do [[ ! -e $dir/$d ]] || { echo "rump-fetch: $dir/$d is there already" >&2; exit 1; }; done
one() { # DIR URL COMMIT: the repository with that commit, nothing checked out
  git init -q "$1"
  git -C "$1" remote add origin "$2"
  git -C "$1" config remote.origin.promisor true
  git -C "$1" config remote.origin.partialclonefilter blob:none
  git -C "$1" fetch -q --depth 1 --filter=blob:none origin "$3"
}
one "$dir/buildrump.sh" https://github.com/rumpkernel/buildrump.sh $brrev
git -C "$dir/buildrump.sh" checkout -q $brrev
one "$dir/netbsd" https://github.com/NetBSD/src $nbrev
# the directories: NetBSD's own list for a rump kernel (sys/rump/listsrcdirs, a
# script that prints them as src/DIR), and what the build tools need
git -C "$dir/netbsd" show $nbrev:sys/rump/listsrcdirs > "$dir/listsrcdirs"
{ (cd "$dir" && sh ./listsrcdirs all) | tr ' ' '\n' | sed -n 's|^src/\(.*[^/]\)/*$|/\1|p'
  grep -v '^!' "$here/../docs/rump-pxx/harness/sparse.txt"; } | sort -u > "$dir/dirs"
[[ $(wc -l < "$dir/dirs") -gt 80 ]] || { echo "rump-fetch: listsrcdirs gave too little" >&2; exit 1; }
git -C "$dir/netbsd" sparse-checkout set --no-cone --stdin < "$dir/dirs"
git -C "$dir/netbsd" checkout -q $nbrev
[[ -d $dir/netbsd/sys/rump && -x $dir/netbsd/build.sh ]] || { echo "rump-fetch: the checkout is incomplete" >&2; exit 1; }
echo "rump-fetch: $dir ($(du -sh "$dir" | cut -f1))"
