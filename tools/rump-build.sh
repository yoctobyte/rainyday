#!/usr/bin/env bash
# The gcc rump build drivers/rumpnic links against (docs/rump-nic.md "Building it"),
# rebuilt from scratch into OUT, with every compiler invocation logged.
#   tools/rump-build.sh OUT
#   SRC=...  NetBSD tree and buildrump.sh (default $RAINYDAY_PAYLOAD/netbsd-rump:
#            netbsd/ at 6e3f6e42f352, buildrump.sh/ at 6cccd46); only read
#   JOBS=3   make -j
# OUT afterwards:
#   netbsd/         a copy of SRC/netbsd, plus our components (drivers/rumpnic/components)
#                   in sys/rump/dev/lib and the BUS_ADDR_HI32 lines in rump's sys/bus.h
#   buildrump.sh/   a copy of SRC/buildrump.sh
#   tools/          buildrump's tools (brrumpmake, mk.conf, compat/include)
#   obj/            the obj directory: make -C drivers RUMP=OUT/obj rumpnic
#   bin/cc          the compiler: gcc, logging each call
#   cc-commands.log every compile of the library build, one per line:
#                   cd CWD && gcc ARGV  (shell-quoted)
#   cc-tools.log    the same for buildrump's tools stage (probes, configure)
#   logs/           tools.log, obj.log, includes.log, dependall.log
# Sequence: copy, edit, buildrump.sh tools, then brrumpmake obj, includes and
# dependall over just the directories rumpnic needs (Makefile.rainyday).
set -euo pipefail
[[ $# == 1 ]] || { echo "usage: $0 OUT" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
src=${SRC:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/netbsd-rump}
jobs=${JOBS:-3}
mkdir -p "$1"
out=$(cd "$1" && pwd)
nb=$out/netbsd
t0=$(date +%s)
say() { echo "rump-build: $* ($(( $(date +%s) - t0 ))s)"; }

[[ -d $src/netbsd/sys/rump && -x $src/buildrump.sh/buildrump.sh ]] || { echo "rump-build: no NetBSD tree or buildrump.sh in $src" >&2; exit 1; }
[[ -e $out/obj || -e $nb ]] && { echo "rump-build: $out already has a build; remove it first" >&2; exit 1; }

# 1. The sources: our own copies, so nothing is written into SRC.
say "copying the NetBSD tree"
mkdir -p "$out/logs" "$out/bin"
nice -n 19 cp -a "$src/netbsd" "$nb"
nice -n 19 cp -a "$src/buildrump.sh" "$out/buildrump.sh"
# SRC's sparse checkout (listsrcdirs) lacks what build.sh's tools need: build.sh,
# Makefile and Makefile.inc themselves (named with a trailing slash, which git
# matches only as directories), bin/date, usr.bin/what, external/bsd/zstd, ...
# Widen the copy's checkout by the 0011 trial's patterns (docs/rump-pxx/harness/
# sparse.txt, without its exclusions). SRC is a blob:none partial clone, so git
# fetches the missing blobs of the same commit from its origin (GitHub), into
# the copy only.
grep -v '^!' "$here/../docs/rump-pxx/harness/sparse.txt" >> "$nb/.git/info/sparse-checkout"
say "widening the sparse checkout (fetches blobs)"
nice -n 19 git -C "$nb" sparse-checkout reapply
[[ -x $nb/build.sh && -f $nb/bin/date/Makefile ]] || { echo "rump-build: sparse checkout incomplete" >&2; exit 1; }

# 2. Our components for re, rge, igc (NetBSD has none).
cp -r "$here/../drivers/rumpnic/components/"libpci_if_* "$nb/sys/rump/dev/lib/"

# 3. Rump's sys/bus.h lacks BUS_ADDR_HI32/LO32, which wm and re use
#    (docs/rump-pxx/README.md "Rump bit-rot"); as sys/sys/bus.h has them.
bus=$nb/sys/rump/include/sys/bus.h
grep -q BUS_ADDR_HI32 "$bus" || sed -i 's|^#endif /\* _SYS_RUMP_BUS_H_ \*/|/* Rainyday: as sys/sys/bus.h; wm and re use them */\
#ifndef BUS_ADDR_HI32\
#define	BUS_ADDR_HI32(a)	((uint32_t) __SHIFTOUT(a, __BITS(32,63)))\
#define	BUS_ADDR_LO32(a)	((uint32_t) __SHIFTOUT(a, __BITS(0,31)))\
#endif\
\
&|' "$bus"
grep -q BUS_ADDR_HI32 "$bus" || { echo "rump-build: the bus.h edit did not apply" >&2; exit 1; }

# 3b. libpci_virtio's Makefile predates virtio_pci.c's split from virtio.c
#     (the attachment, virtio_pci_ca, is there now): both, for vioif.
vm=$nb/sys/rump/dev/lib/libpci_virtio/Makefile
#     (its own module glue off in a rump kernel: the ioconf is virtio.c's;
#     the attachment, virtio_pci_ca, stays)
grep -q virtio_pci.c "$vm" || sed -i 's/^SRCS+=\tvirtio.c$/SRCS+=\tvirtio.c virtio_pci.c/' "$vm"
sed -i 's/^#ifdef _MODULE$/#if 0 \/* Rainyday: in a rump kernel the component'"'"'s ioconf attaches it *\//' "$nb/sys/dev/pci/virtio.c" "$nb/sys/dev/pci/virtio_pci.c" "$nb/sys/dev/pci/if_vioif.c"
grep -q virtio_pci.c "$vm" || { echo "rump-build: the libpci_virtio edit did not apply" >&2; exit 1; }

# 4. The compiler: gcc, and a line per call in $CCLOG.
cat > "$out/bin/cc" <<'EOF'
#!/usr/bin/env bash
# gcc, logging "cd CWD && gcc ARGV" (shell-quoted) to $CCLOG
if [[ -n ${CCLOG:-} ]]; then
  q() { if [[ $1 =~ ^[A-Za-z0-9_./=:,+@%^-]+$ ]]; then printf '%s' "$1"; else printf "'%s'" "${1//\'/\'\\\'\'}"; fi; }
  line="cd $(q "$PWD") && gcc"
  for a in "$@"; do line+=" $(q "$a")"; done
  { flock 9; printf '%s\n' "$line" >&9; } 9>>"$CCLOG"
fi
exec gcc "$@"
EOF
chmod 755 "$out/bin/cc"

# 5. buildrump's tools. MKPIC=no: static archives only; NOGCCERROR: gcc 15's
#    new warnings in NetBSD's tree.
say "buildrump.sh tools"
br=(sh "$out/buildrump.sh/buildrump.sh" -s "$nb" -o "$out/obj" -d "$out/dest" -T "$out/tools" -j "$jobs"
    -V MKPIC=no -V NOGCCERROR=yes)
( cd "$out" && CC=$out/bin/cc CCLOG=$out/cc-tools.log nice -n 19 "${br[@]}" tools ) > "$out/logs/tools.log" 2>&1 \
  || { tail -20 "$out/logs/tools.log"; echo "rump-build: tools failed, see $out/logs/tools.log" >&2; exit 1; }

# 5a. -fcommon for librumpnet's net_stub.c alone: its tentative definitions
#     (ifnet_list, ifnet_pslist, ifnet_mtx) meet if.c's in a static link
#     (docs/rump-nic.md). Not for everything: librump's emul.c aliases
#     pnbuf_cache, which as a common symbol does not assemble.
echo 'COPTS.net_stub.c+= -fcommon' >> "$out/tools/mk.conf"

# 5a2. rump builds the kernel without _KERNEL_OPT, so usbdi.c does not read
#     config's usb_dma.h: NUSB_DMA would be 0 and xhci/ehci (ub_usedma) trip
#     usbdi.c's assertion on the first transfer (drivers/rumpusb, ticket 0080).
grep -q NUSB_DMA "$nb/sys/rump/dev/lib/libusb/Makefile" ||
  sed -i 's|^#CPPFLAGS+= -DUHUB_DEBUG|&\nCPPFLAGS+= -DNUSB_DMA=1|' "$nb/sys/rump/dev/lib/libusb/Makefile"
# 5a3. rumpusb's NetBSD-side driver (drivers/rumpusb/rdusb.c: every device
#      nothing else takes, its descriptors; an MSi2500's stream) built into
#      libusb (it registers itself: RUMP_COMPONENT, no ioconf)
grep -q rdusb.c "$nb/sys/rump/dev/lib/libusb/Makefile" ||
  sed -i "s|^CPPFLAGS+= -DNUSB_DMA=1|.PATH: $here/../drivers/rumpusb\nSRCS+=\trdusb.c\n&|" "$nb/sys/rump/dev/lib/libusb/Makefile"

# 5a4. Hubs on hubs: rump's USB.ioconf attaches uhub only at a bus (its root
#      hub), not at a hub ("not compatible with ugen": ugenhc, the fake host
#      controller rumpusb does not use). Without it rdusb took every external
#      hub as a plain device and what was behind it never enumerated (QEMU's
#      own hub, a laptop dock's, a keyboard's; ticket 0089). Configuration, not
#      driver code: one attachment line.
grep -q '^uhub\*[[:space:]]*at uhub?' "$nb/sys/rump/dev/lib/libusb/USB.ioconf" ||
  printf '%s\n' '' '# Rainyday (tools/rump-build.sh 5a4): hubs on hubs' 'uhub*	at uhub? port ?' >> "$nb/sys/rump/dev/lib/libusb/USB.ioconf"

# 5b. rumpuser_dl.c includes <sys/evcnt.h>, which a Linux host lacks: tools'
#     compat/include gets NetBSD's own, and a sys/stdint.h that picks the host's
#     <stdint.h> for hosted librumpuser and NetBSD's for the rest (compat/include
#     is on every command line); docs/rump-pxx/README.md, pass H.
cp "$nb/sys/sys/evcnt.h" "$out/tools/compat/include/sys/evcnt.h"
sed "s|\$R/netbsd|$nb|" "$here/../docs/rump-pxx/harness/compat-sys-stdint.h" > "$out/tools/compat/include/sys/stdint.h"
# 5c. libpci's pci_user.h includes rumpcomp_userfeatures_pci.h, which the
#     hypercall side supplies: rumpnic's frees DMA memory (rumpcomp_pci_dmafree)
#     and has no PCI I/O space (as the rumpnic of 2026-11-15 was built).
printf '%s\n' '/* tools/rump-build.sh: what rumpnic'\''s PCI hypercalls offer */' \
  '#define RUMPCOMP_USERFEATURE_PCI_DMAFREE' > "$out/tools/compat/include/rumpcomp_userfeatures_pci.h"

# 6. The libraries rumpnic needs (drivers/Makefile RUMP_LIBS), and the rump
#    headers (obj/dest.stage/usr/include). librumpuser first: as buildrump's
#    own build, in an order bsd.subdir.mk keeps with .WAIT.
dirs=(lib/librumpuser .WAIT lib/librump .WAIT lib/librumpdev lib/librumpnet lib/librumpvfs .WAIT
  sys/rump/dev/lib/libpci sys/rump/dev/lib/libmiiphy
  sys/rump/dev/lib/libpci_if_wm sys/rump/dev/lib/libpci_if_pcn
  sys/rump/dev/lib/libpci_if_re sys/rump/dev/lib/libpci_if_rge sys/rump/dev/lib/libpci_if_igc
  sys/rump/dev/lib/libpci_virtio sys/rump/dev/lib/libvirtio_if_vioif
  sys/rump/dev/lib/libusb .WAIT sys/rump/dev/lib/libpci_usbhc
  sys/rump/net/lib/libnet sys/rump/net/lib/libnetinet sys/rump/net/lib/libbridge
  sys/rump/net/lib/libvirtif sys/rump/net/lib/liblocal
  sys/rump/fs/lib/libnofifovfs
  sys/rump/dev/lib/libdisk sys/rump/fs/lib/libcd9660 sys/rump/fs/lib/libmsdos sys/rump/fs/lib/libudf)  # (rumpfs: 0126)
{
  echo "# tools/rump-build.sh: what drivers/rumpnic links against"
  printf 'SUBDIR='
  for d in "${dirs[@]}"; do [[ $d == .WAIT ]] && printf ' .WAIT' || printf ' %s' "$nb/$d"; done
  printf '\n.include <bsd.subdir.mk>\n'
} > "$out/obj/Makefile.rainyday"
{
  echo "# headers only"
  echo "SUBDIR= $nb/sys/rump/include"
  echo ".include <bsd.subdir.mk>"
} > "$out/obj/Makefile.includes"
# (virtio.c and if_vioif.c print bus sizes with PRIuBUSSIZE and friends,
#  which rump's sys/bus.h does not define: bus_size_t is unsigned long)
mk() { ( cd "$out/obj" && CC=$out/bin/cc CCLOG=$out/cc-commands.log nice -n 19 "$out/tools/bin/brrumpmake" -j "$jobs" \
  'COPTS=-DPRIuBUSSIZE="\"lu\"" -DPRIxBUSSIZE="\"lx\"" -DPRIxBUSADDR="\"lx\""' "$@" ); }
for step in obj includes dependall; do
  say "brrumpmake $step"
  {
    [[ $step == dependall ]] || mk -f Makefile.includes "$step"
    mk -f Makefile.rainyday "$step"
  } > "$out/logs/$step.log" 2>&1 \
    || { grep -n -E 'error:|Error code|don.t know' "$out/logs/$step.log" | head -20; echo "rump-build: $step failed, see $out/logs/$step.log" >&2; exit 1; }
done

# 7. Check: every archive drivers/Makefile names is there.
libs=$(sed -n '/^RUMP_LIBS :=/,/[^\\]$/p' "$here/../drivers/Makefile" | tr -d '\\' | sed 's/^RUMP_LIBS :=//')
miss=0
for a in $libs lib/librumpuser/librumpuser.a; do
  [[ -f $out/obj/$a ]] || { echo "rump-build: missing $a"; miss=1; }
done
[[ $miss == 0 ]] || exit 1
n=$(grep -c -E ' -c( |$)' "$out/cc-commands.log" || true)
say "done: $out/obj, $n compiles in $out/cc-commands.log"
