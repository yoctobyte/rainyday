#!/usr/bin/env bash
# Rainyday ext2/ext4 with hostile images (ticket 0028): sound images made
# with mke2fs, crafted ones made from them with one structure damaged
# each (a superblock field, a group descriptor, an inode, an extent node,
# a directory entry, a block map), all booted in one busybox initrd where
# user/exthostile.c mounts each through a loop device, walks it, writes
# to it and checks the outcome (m-*: the mount fails with EUCLEAN; r-*:
# it mounts and an operation fails with EUCLEAN); then it mounts FUZZ
# copies of each ok-fuzz-* image with random bytes changed in its
# metadata. The kernel must live through all of it. First, user/extrace:
# a file's blocks are not freed under a write waiting for the disk (0059).
#   tools/ext-hostile.sh KERNEL.elf
# FUZZ=N copies per fuzzed image (default 200), SEED=N (default 1),
# VERBOSE=1 a line per image, KEEP=1 keeps the work dir,
# ONLY="name ..." just those crafted images and the sound ones fuzzing starts from
# (no fuzzing then unless FUZZ is set),
# TIMEOUT=seconds (default 300), BUSYBOX=... (default $RAINYDAY_PAYLOAD/busybox).
# Needs mke2fs, debugfs, e2fsck, python3. Prints "exthostile: ok" when all passed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-hostile.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
img=$work/img
mkdir -p "$img" "$work/tree/sub" "$work/tree4/sub" "$work/tree4/bigdir"

# the files: deep.bin has 350 one-block pieces with holes between (a
# two-level extent tree with 1 KiB blocks), big.bin 40 blocks in three
# runs (indirect blocks on ext2)
python3 - "$work/tree" <<'EOF'
import sys
d = sys.argv[1]
with open(d + "/deep.bin", "wb") as f:
    for i in range(350):
        f.seek(i * 2048)
        f.write(bytes([(i * 7 + j) & 255 for j in range(1024)]))
with open(d + "/big.bin", "wb") as f:
    f.write(bytes((i * 13) & 255 for i in range(40000)))
EOF
echo hello > "$work/tree/hello.txt"
ln -s hello.txt "$work/tree/link"
for i in $(seq 1 40); do echo "$i" > "$work/tree/sub/file-$i"; done
cp -a "$work/tree/." "$work/tree4/"
for i in $(seq 1 300); do echo "$i" > "$work/tree4/bigdir/a-longer-file-name-to-fill-blocks-$i"; done
python3 -c 'import os,sys; os.setxattr(sys.argv[1], "user.host", b"made on the host")' "$work/tree/hello.txt" 2>/dev/null

mke2fs -q -t ext4 -O ^has_journal -b 1024 -N 128 -d "$work/tree" "$img/ok-fuzz-ext4.img" 1M || exit 1
mke2fs -q -t ext2 -b 1024 -N 128 -d "$work/tree" "$img/ok-fuzz-ext2.img" 1M || exit 1
mke2fs -q -t ext4 -b 4096 -d "$work/tree4" "$img/ok-ext4-4k.img" 4M || exit 1
e2fsck -fyD "$img/ok-ext4-4k.img" > /dev/null 2>&1    # a hashed index for bigdir

# what the crafting needs to know of a sound image, from debugfs
facts() {   # IMAGE -> "path ino block offset" lines, and dir / extent node blocks
  local f=$1
  for p in / /sub /deep.bin /big.bin /hello.txt; do
    debugfs -R "imap $p" "$f" 2>/dev/null | awk -v p="$p" '/located at block/ { gsub(",", "", $4); print "inode", p, $4, $6 }'
  done
  for p in / /sub; do
    echo "dirblocks $p $(debugfs -R "blocks $p" "$f" 2>/dev/null)"
  done
  echo "extnodes /deep.bin $(debugfs -R "dump_extents /deep.bin" "$f" 2>/dev/null |
        awk 'NR > 1 && $1 + 0 < $2 + 0 { print $8 }' | tr '\n' ' ')"
  echo "indirect /big.bin $(debugfs -R "stat /big.bin" "$f" 2>/dev/null | grep -o '(IND):[0-9]*' | cut -d: -f2)"
}
facts "$img/ok-fuzz-ext4.img" > "$work/ext4.facts"
facts "$img/ok-fuzz-ext2.img" > "$work/ext2.facts"

python3 - "$img" "$work/ext4.facts" "$work/ext2.facts" "${ONLY:-}" <<'EOF'
import struct, sys
out, facts4, facts2, only = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4].split()

def read_facts(p):
    f = {"inode": {}, "dirblocks": {}, "extnodes": [], "indirect": 0}
    for line in open(p):
        w = line.split()
        if not w:
            continue
        if w[0] == "inode":
            f["inode"][w[1]] = int(w[2]) * 1024 + int(w[3], 16)
        elif w[0] == "dirblocks":
            f["dirblocks"][w[1]] = [int(x) for x in w[2:]]
        elif w[0] == "extnodes":
            f["extnodes"] = [int(x) for x in w[2:]]
        elif w[0] == "indirect" and len(w) > 2:
            f["indirect"] = int(w[2])
    return f

F = {"ext4": read_facts(facts4), "ext2": read_facts(facts2)}
BS = 1024

class Img:
    def __init__(self, base):
        self.kind = base
        self.d = bytearray(open("%s/ok-fuzz-%s.img" % (out, base), "rb").read())
        self.f = F[base]
    def u16(self, off, v=None):
        if v is None:
            return struct.unpack_from("<H", self.d, off)[0]
        struct.pack_into("<H", self.d, off, v)
    def u32(self, off, v=None):
        if v is None:
            return struct.unpack_from("<I", self.d, off)[0]
        struct.pack_into("<I", self.d, off, v)
    def sb(self, field, v, size=4):
        (self.u32 if size == 4 else self.u16)(1024 + field, v)
    def inode(self, path):
        return self.f["inode"][path]
    def dirent(self, dirpath, name):
        """the offset of name's entry in dirpath's first block"""
        b = self.f["dirblocks"][dirpath][0] * BS
        off = 0
        while off < BS:
            rec, nl = self.u16(b + off + 4), self.d[b + off + 6]
            if self.d[b + off + 8:b + off + 8 + nl] == name:
                return b + off
            off += rec
        raise SystemExit("no entry " + name.decode())
    def save(self, name):
        if only and name not in only:
            return
        open("%s/%s.img" % (out, name), "wb").write(self.d)

def craft(name, base, fn):
    i = Img(base)
    fn(i)
    i.save(name)

blocks = Img("ext4").u32(1024 + 4)
ipg = Img("ext4").u32(1024 + 40)
desc = 1024 * 2                         # group 0's descriptor (1 KiB blocks)
# the superblock: the mount fails
craft("m-isize", "ext4", lambda i: i.sb(88, 200, 2))               # not a power of two
craft("m-isize-big", "ext4", lambda i: i.sb(88, 2048, 2))          # more than a block
craft("m-bpg", "ext4", lambda i: i.sb(32, 8200))                   # beyond a bitmap
craft("m-ipg", "ext4", lambda i: i.sb(40, 9000))
craft("m-icount", "ext4", lambda i: i.sb(0, ipg + 1))              # one group's worth + 1
craft("m-fdb", "ext4", lambda i: i.sb(20, 0))
craft("m-rgdt", "ext4", lambda i: i.sb(0xCE, 300, 2))
def icount_huge(i):                     # the old icache_put doubled its way round to 0
    i.sb(0, 0x80000001)
    i.sb(40, 0x1000000)
    i.u32(i.dirent("/sub", b"file-1"), 0x80000001)
craft("m-icount-huge", "ext4", icount_huge)
craft("m-gd-itable", "ext4", lambda i: i.u32(desc + 8, blocks - 2))  # the table past the end
craft("m-gd-bitmap", "ext4", lambda i: i.u32(desc + 0, blocks + 100))
craft("m-root", "ext4", lambda i: i.u16(i.inode("/") + 40 + 2, 5))  # root: 5 extents of 4
# extents
craft("r-ext-rootmax", "ext4", lambda i: i.u16(i.inode("/big.bin") + 40 + 4, 7))   # 7 in room for 4
craft("r-ext-entries", "ext4", lambda i: i.u16(i.inode("/big.bin") + 40 + 2, 6))
craft("r-ext-block", "ext4", lambda i: i.u32(i.inode("/big.bin") + 40 + 12 + 2 * 12 + 8, blocks + 50))
# deep.bin's tree: the root (depth 2) -> an index node (extnodes[0]) -> leaves
craft("r-ext-depth", "ext4", lambda i: i.u16(i.f["extnodes"][0] * BS + 6, 0))   # claims to be a leaf
def ext_loop(i):                        # the index node's last entry: itself (old ext_trunc recursed for ever)
    n = i.f["extnodes"][0] * BS
    i.u32(n + 12 + (i.u16(n + 2) - 1) * 12 + 4, i.f["extnodes"][0])
craft("r-ext-loop", "ext4", ext_loop)
craft("r-ext-node-entries", "ext4", lambda i: i.u16(i.f["extnodes"][1] * BS + 2, 200))   # 200 of 84
# directories
def namelen(i):
    e = i.dirent("/sub", b"file-3")
    i.d[e + 6] = 255
craft("r-dirent-namelen", "ext4", namelen)
craft("r-dirent-reclen", "ext4", lambda i: i.u16(i.dirent("/sub", b"file-3") + 4, 1020))
craft("r-dirent-ino", "ext4", lambda i: i.u32(i.dirent("/sub", b"file-3"), 200))
craft("r-dirent-reserved", "ext4", lambda i: i.u32(i.dirent("/sub", b"file-3"), 8))
craft("r-inode-mode", "ext4", lambda i: i.u16(i.inode("/hello.txt"), 0o170644))
# ext2's block map
craft("r-ind-block", "ext2", lambda i: i.u32(i.inode("/big.bin") + 40 + 12 * 4, blocks + 10))
craft("r-ind-entry", "ext2", lambda i: i.u32(i.f["indirect"] * BS, 0xFFFFFF00))
# the system zone (0059): a file's block on a group's inode table or bitmap
# (written through the file, it would rewrite inodes or hand blocks out twice)
craft("r-zone-ext-itable", "ext4", lambda i: i.u32(i.inode("/big.bin") + 40 + 12 + 8, i.u32(desc + 8)))
craft("r-zone-direct-bitmap", "ext2", lambda i: i.u32(i.inode("/big.bin") + 40, i.u32(desc + 0)))
craft("r-zone-ind-itable", "ext2", lambda i: i.u32(i.f["indirect"] * BS, i.u32(desc + 8) + 1))

# where the fuzzing changes bytes: the metadata of each fuzzed image
for kind in ("ext4", "ext2"):
    i = Img(kind)
    r = [(1024, 1024), (2048, 1024)]
    for g in (0,):
        for k in (0, 4):
            r.append((i.u32(desc + k) * BS, 64))
        r.append((i.u32(desc + 8) * BS, 20 * i.u16(1024 + 88)))
    for p in i.f["dirblocks"].values():
        r += [(b * BS, BS) for b in p]
    r += [(b * BS, BS) for b in i.f["extnodes"]]
    if i.f["indirect"]:
        r.append((i.f["indirect"] * BS, 64))
    with open("%s/ok-fuzz-%s.ranges" % (out, kind), "w") as f:
        for a, n in r:
            f.write("%d %d\n" % (a, n))
EOF
[[ $? == 0 ]] || exit 1
if [[ -n ${ONLY:-} ]]; then     # only the named ones, and the images fuzzing starts from
  for f in "$img"/*.img; do n=$(basename "$f" .img); [[ " $ONLY " == *" $n "* || $n == ok-fuzz-* ]] || rm -f "$f"; done
fi
ls "$img" | grep -c '\.img$' | sed 's/^/images: /'

gcc -O2 -Wall -static -o "$work/exthostile" "$here/../user/exthostile.c" || exit 1
gcc -O2 -Wall -static -pthread -o "$work/extrace" "$here/../user/extrace.c" || exit 1
fuzz=${FUZZ:-200}
[[ -n ${ONLY:-} && -z ${FUZZ:-} ]] && fuzz=0
{
  printf '#!/bin/ash\nmount -t tmpfs tmpfs /tmp 2>/dev/null\ncd /tmp\n'
  printf '/bin/extrace /hostile/ok-fuzz-ext2.img\n'
  printf '%s/bin/exthostile /hostile %s %s\necho HOSTILE-DONE\n' "${VERBOSE:+VERBOSE=1 }" "$fuzz" "${SEED:-1}"
} > "$work/run.sh"
extra=("bin/exthostile=$work/exthostile" "bin/extrace=$work/extrace")
for f in "$img"/*; do extra+=("hostile/$(basename "$f")=$f"); done
"$here/mkroot-busybox.sh" "$work/h.cpio" "${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox}" "$work/run.sh" "${extra[@]}" > /dev/null || exit 1
# shellcheck disable=SC2086
timeout "${TIMEOUT:-300}" nice qemu-system-x86_64 ${QEMU_CPU:--enable-kvm -cpu host} -kernel "$kernel" -m 1G \
  -serial "file:$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -initrd "$work/h.cpio" -append "${APPEND-kmalloc.poison=1 uaccess.strict=1}" < /dev/null > /dev/null 2>&1
grep -aE 'exthostile|extrace|panic|trap|rip|HOSTILE-DONE' "$work/console" | grep -av '^/bin' | head -60
echo "kernel: $(grep -ac 'damaged' "$work/console") damaged structures logged (once per mount)"
grep -aq HOSTILE-DONE "$work/console" || echo "exthostile: did not finish"
grep -aq '^extrace: ok' "$work/console" || echo "extrace: did not pass"
grep -aq '^exthostile: ok' "$work/console" && grep -aq '^extrace: ok' "$work/console"
