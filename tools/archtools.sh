#!/usr/bin/env bash
# Real programs of Alpine's on a port: nft, ip, iptables, tcpdump, strace,
# keyctl, fuse, python and others, what they print next to what the same
# commands print elsewhere (archtools.cmds: each line a command). Made for the
# 32-bit ports, where the structures programs hand the kernel differ.
#   tools/archtools.sh tree ARCH            make $RAINYDAY_ARCHES/ARCH/tools once (by its own apk; network)
#   tools/archtools.sh linux ARCH           the same machine and disk with Alpine's own Linux kernel (its package, in ARCH/linux)
#   tools/archtools.sh ARCH [KERNEL]        on Rainyday; both print the answers to stdout
#   tools/archtools.sh diff ARCH [KERNEL]   both and what differs
# CMDS=file: other commands. TIMEOUT: 600.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
arches=${RAINYDAY_ARCHES:-/scratch/rainyday}
packages="alpine-base busybox-static nftables iproute2 iptables ip6tables keyutils strace tcpdump python3 util-linux util-linux-misc attr acl libcap-utils
  ethtool iputils socat bubblewrap squashfuse squashfs-tools fuse3 fuse-overlayfs conntrack-tools e2fsprogs jq perl coreutils procps-ng psmisc lsof iperf3
  stress-ng fio ipset libseccomp nmap-ncat"
cmds=${CMDS:-$here/archtools.cmds}
if [[ ${1:-} == tree ]]; then
  arch=$2 d=$arches/$2; t=$d/tools.new
  rm -rf -- "$t"; cp -a "$d/root" "$t"
  emu="qemu-${arch/%armv[67]/arm}"; [[ $arch == i686 || $arch == x86_64 ]] && emu=env
  $emu ${emu:+$([[ $emu == env ]] || echo "-L $t")} "$t/lib/ld-musl-"*.so.1 --library-path "$t/lib:$t/usr/lib" "$t/sbin/apk" --root "$t" --keys-dir "$t/etc/apk/keys" \
    --repositories-file "$t/etc/apk/repositories" --usermode --no-scripts --no-cache add $packages > "$d/tools.log" 2>&1 || { tail -5 "$d/tools.log"; exit 1; }
  chmod -R u+rw "$t"; rm -rf -- "$d/tools"; mv "$t" "$d/tools"
  # Linux: a root of its own with the kernel and its modules (linux-virt, where there is one)
  t=$d/linux.new; rm -rf -- "$t"; mkdir -p "$t/etc/apk"; cp -r "$d/root/etc/apk/keys" "$d/root/etc/apk/repositories" "$d/root/etc/apk/arch" "$t/etc/apk/"
  for k in linux-virt linux-lts; do
    $emu ${emu:+$([[ $emu == env ]] || echo "-L $d/tools")} "$d/tools/lib/ld-musl-"*.so.1 --library-path "$d/tools/lib:$d/tools/usr/lib" "$d/tools/sbin/apk" --root "$t" --initdb \
      --usermode --no-scripts --no-cache add $k > "$d/linux.log" 2>&1 && break
  done
  compgen -G "$t/boot/vmlinu*" > /dev/null || { tail -3 "$d/linux.log"; echo "archtools: no Linux kernel for $arch"; exit 1; }
  chmod -R u+rw "$t"; rm -rf -- "$d/linux"; mv "$t" "$d/linux"
  echo "archtools: $d/tools is ready ($(du -sh "$d/tools" | cut -f1))"; exit 0
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-archtools.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
if [[ ${1:-} == diff ]]; then
  "$0" linux "$2" > "$work/linux" 2> "$work/e1" & "$0" "${@:2}" > "$work/rainyday" 2> "$work/e2"; wait
  cat "$work/e1" "$work/e2"; n=$(grep -c '^# ' "$work/linux")
  diff -U 1000 "$work/linux" "$work/rainyday" > "$work/d" && { echo "archtools: $n commands alike"; exit 0; }
  # (only the commands with a difference, each whole)
  awk '/^[ +-]?# /{ if (bad) printf "%s", b; b = ""; bad = 0 } { b = b $0 "\n" } /^[+-]/{ if ($0 !~ /^(\+\+\+|---)/) { bad = 1 } } END { if (bad) printf "%s", b }' "$work/d"
  echo "archtools: differences"; exit 1
fi
# the commands, each with its answer after it; the same script on both sides
{ cat <<'EOS'
#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root LC_ALL=C TERM=dumb
mount -t proc proc /proc 2>/dev/null; mount -t sysfs sysfs /sys 2>/dev/null; mount -t tmpfs tmpfs /tmp
[ -e /dev/fd ] || ln -s /proc/self/fd /dev/fd; mkdir -p /dev/shm /dev/pts /run; mount -t tmpfs tmpfs /run; mount -t tmpfs tmpfs /dev/shm 2>/dev/null; mount -t devpts devpts /dev/pts 2>/dev/null
cd /tmp; ip link set lo up
echo                                    # (after what the kernel or the firmware left on the line)
EOS
  while IFS= read -r c; do [[ -z $c || $c == '#'* ]] && continue
    printf 'echo %q\ntimeout 60 sh -c %q > /tmp/.o 2>&1 < /dev/null; r=$?; head -c 6000 /tmp/.o | tr -d "\\r"; [ -s /tmp/.o ] && [ "$(tail -c 1 /tmp/.o | wc -l)" = 0 ] && echo; [ $r = 0 ] || echo "(status $r)"\n' "# $c" "$c" | sed "s/^echo \\$'/echo '/"
  done < "$cmds"
  echo 'echo "# TOOLS-DONE"'; } > "$work/run.sh"
clean() { tr -d '\r' | sed -n '/^# /,$p' | sed '/^# TOOLS-DONE/,$d; /^rainyday: /d; /^ktest: /d'; }
linux=; [[ $1 == linux ]] && { linux=1; shift; }
arch=$1 kernel=${2:-$here/../kernel/build/gcc-$1/Image}; t=$arches/$arch/tools
qemu=${arch%le}; machine=virt; bus=pci; more=()
case $arch in
  x86_64) kernel=${2:-$here/../kernel/build/gcc/rainyday.elf}; machine=pc; more=(-enable-kvm -cpu host) ;;
  i686) kernel=${2:-${kernel%/Image}/rainyday.elf}; qemu=i386 machine=pc; more=(-enable-kvm -cpu host) ;;
  armv7) qemu=arm; more=(-cpu cortex-a15) ;;
  aarch64) more=(-cpu cortex-a57) ;;
  s390x) kernel=${2:-${kernel%/Image}/rainyday.elf}; machine=s390-ccw-virtio bus=ccw ;;
  ppc64le) more=(-cpu power9 -nodefaults); machine=pseries,cap-cfpc=broken,cap-sbbc=broken,cap-ibs=broken,cap-ccf-assist=off ;;
esac
if [[ $linux == 1 ]]; then              # (its modules in the tree; those for the disk in an initramfs that goes on to it)
  l=$arches/$arch/linux; kernel=$(compgen -G "$l/boot/vmlinu*" | head -1); v=$(ls "$l/lib/modules")
  mkdir -p "$work/ir/bin" "$work/ir/m" "$work/ir/new" "$work/ir/dev"; cp "$t/bin/busybox.static" "$work/ir/bin/busybox"
  for m in virtio_pci virtio_mmio virtio_blk ext4; do PATH=$PATH:/sbin:/usr/sbin modprobe -d "$l" -S "$v" --show-depends $m 2>/dev/null; done | awk '/^insmod/ && !seen[$2]++ { print $2 }' > "$work/mods"
  { echo '#!/bin/busybox sh'; while read -r m; do f=$(basename "$m"); f=${f%.gz}; case $m in *.gz) gzip -dc "$m" > "$work/ir/m/$f" ;; *) cp "$m" "$work/ir/m/$f" ;; esac; echo "/bin/busybox insmod /m/$f"; done < "$work/mods"
    echo '/bin/busybox mount -t devtmpfs dev /dev; i=0; while [ ! -b /dev/vda ] && [ $i -lt 100 ]; do /bin/busybox sleep 0.1; i=$((i+1)); done'
    echo '/bin/busybox mount -t ext4 /dev/vda /new && exec /bin/busybox switch_root /new /init'; } > "$work/ir/init"
  chmod +x "$work/ir/init"; (cd "$work/ir" && find . | cpio -o -H newc -R 0:0 --quiet) > "$work/ir.cpio"
  more+=(-initrd "$work/ir.cpio")
  [[ $arch == loongarch64 ]] && more+=(-bios "$arches/$arch/QEMU_EFI.fd")          # (its PCI bus is in ACPI's tables)
  [[ $arch == riscv64 ]] && { gzip -dc "$kernel" > "$work/Image"; kernel=$work/Image; }        # (QEMU unpacks others')
fi
con=; [[ $linux == 1 ]] && case $arch in aarch64|armv7) con=console=ttyAMA0 ;; ppc64le) con=console=hvc0 ;; s390x) con=console=ttysclp0 ;; loongarch64) con="console=ttyS0 initcall_blacklist=i8042_init" ;; *) con=console=ttyS0 ;; esac
printf '#!/bin/sh\nmount -t devtmpfs dev /dev 2>/dev/null\nsh /run.sh\nsync; mount -o remount,ro /; echo o > /proc/sysrq-trigger; exec /bin/busybox.static sleep 20\n' > "$work/init"
cp -a "$t" "$work/tree"; cp "$work/run.sh" "$work/tree/run.sh"; cp "$work/init" "$work/tree/init"; chmod +x "$work/tree/init"
[[ $linux == 1 ]] && { mkdir -p "$work/tree/lib/modules"; cp -a "$l/lib/modules/$v" "$work/tree/lib/modules/"; }
fakeroot sh -c 'chown -R 0:0 "$1"; mke2fs -q -t ext4 -d "$1" "$2" "$3"' - "$work/tree" "$work/disk" "$(($(du -sm "$work/tree" | cut -f1) + 300))M" || exit 1
rm -rf -- "$work/tree"
timeout -k 5 "${TIMEOUT:-600}" nice "qemu-system-$qemu" -machine "$machine" "${more[@]}" -m "${MEM:-1G}" -smp "${SMP:-2}" -kernel "$kernel" -append "root=/dev/vda rw init=/init ${con:+$con quiet loglevel=1 panic=-1} $([[ $linux == 1 ]] || echo ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off) ${KARGS:-}" \
  -drive "file=$work/disk,format=raw,if=none,id=d0,cache=unsafe" -device "virtio-blk-$bus,drive=d0" -netdev user,id=n0 -device "virtio-net-$bus,netdev=n0" \
  -serial "file:$work/console" -display none -no-reboot < /dev/null > "$work/err" 2>&1
grep -aq '^# TOOLS-DONE' "$work/console" || { echo "archtools: it did not get to the end" >&2; head -3 "$work/err" >&2; tail -"${TAIL:-5}" "$work/console" >&2; }
grep -aiE 'panic|outside uaccess|: (segmentation|bus error|undefined)' "$work/console" >&2
clean < "$work/console"
