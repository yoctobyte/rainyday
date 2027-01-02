#!/usr/bin/env bash
# Rainyday unit tests: each user/TEST.c built with gcc (static), all booted in
# one busybox initrd (as root, cwd a tmpfs /tmp), their output lines shown.
#   tools/units.sh KERNEL.elf [TEST...]     (no TEST: the quick list below)
# QEMU_EXTRA=...  more for QEMU (e.g. "-smp 4", or a q35 with an IOMMU)
# SERIAL=...      the console's QEMU options instead of a file (it must still log to WORK's console:
#                 WORK=DIR KEEP=1 to know where; tools/sysrqcheck.sh)
# APPEND=...      the kernel's command line (default kmalloc.poison=1 uaccess.strict=1
#                 selftest.probe=1: a use after free shows; so does a kernel access to user
#                 memory outside uaccess; smaptest gets its probe)
# QEMU_CPU=...    (default "-enable-kvm -cpu host"; "-accel tcg -cpu max" emulates SMAP,
#                 which this machine's CPU lacks: every stray user access then shows)
# UNITENV="A=1 B=2"  variables the tests get (DURATION=3600 tcpstresstest: a soak)
# MEM=1           what /proc/meminfo says after each test (a leak: a test asked for twice)
# MEMWAIT=S       ... S seconds after it (connections still to time out hold some)
# TIMEOUT=...     seconds for the whole run (default 900: the full list takes
#                 7 minutes on a loaded machine; TCG wants more)
# BUSYBOX=...     (default $RAINYDAY_PAYLOAD/busybox)
# ISO=1           booted from an ISO by GRUB (a framebuffer: fbtest maps /dev/fb0)
# UEFI=1          that ISO under UEFI (OVMF): GRUB's EFI way in (boot.S efi_start64), which
#                 real PCs take and -kernel never does (ticket 0109: CR0.WP was left off there)
# UNITCC=pxx     the tests built by pxx (its own C library) instead of gcc's
#                 (PXX=... default ~/pxx-frozen/latest/compiler/pascal26)
# ARCH=aarch64    (or armv7, armv6, i686, mips, riscv64, riscv32, loongarch64, ppc64le, s390x) KERNEL is that arch's Image: the tests built by clang with glibc, run on
#                 QEMU's virt (MACHINE=..., QEMU_CPU="-cpu max"); tools/arch-fetch.sh ARCH first.
#                 No list: the quick one, less what is x86's alone
# Prints "units: N/M ok" last; exits 1 unless all passed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1"); shift
quick="timextest oldcalltest pollwaketest cowwritetest zeropagetest kproftest ttyhosttest pivottest mntwatchtest mqtest seccomptest confinetest captest ptracetest misctest splicetest pidtest sigbustest tcpretrytest unixfromtest devnumtest usersocktest ipctest
inotest timertest sigtest evtest systest memtest locktest credtest limtest threads futextest madvtest
numatest randtest altstacktest avxtest cputimetest txtbsytest aslrtest maptest falloctest xattrtest
fcaptest acltest nstest exemnttest netnstest mnttest looptest blkcachetest partscantest fiemaptest extpartest rulswbatchtest privfuzz rulswfuzz nbdtest scmtest newmnttest pidnstest smptest inputtest fbtest vfiotest vfioplattest bigmemtest sealtest shmsharetest vttest peerfdtest reservetest spawntest mmaptest mprottest proctabletest panictest stringtest reftest rangetest martiantest selecttest kbmaptest closetest efaulttest smaptest hardentest mincoretest vmatest micetest speedtest tcptest proctcptest conntest socktimeotest sockopttest ttyperm accesstest fsperm dmaforktest grouptest nxtest dritest dribuftest devhosttest fusetest kindrwtest rlimittest nfiletest overlaytest bpfdevtest bpfskbtest dotnametest epollnesttest epolledgetest cgrouptest memcgtest cpumaxtest cpuweighttest psitest iotest cpusettest freezetest swaptest swapprottest discardtest smapstest tcpclosetest orphantest shutpolltest syscall32test genltest seccompnotif landlocktest cmdlinetest pagemaptest handletest autofstest sigpipetest pipesztest mapsbigtest threadnametest ueventtest keystest listmounttest nfttest fstimetest tmpfiletest kmsgtest proptest unixqtest rtsigtest rtnltest unixdiagtest vdsotest oomtest thptest sleeptest ptyfulltest bwraptest sigiotest tunvnettest tunpersisttest inet6test unixgonetest fibtest brtest packettest futexstress kvmtest asidtest lfsofftest srtest sysctltest addrgentest addr4test ruletest nexthoptest vlantest coretest interptest routemtutest tcplosstest tcpcopytest sockerrtest unicastiftest udpspeedtest udpdisctest tcpdisctest bigmsgtest nlbigtest tcpfuzztest stealtest dirpostest goneplacetest keeptest shmemtest nomemtest wow64test efifwtest"
arch=${ARCH:-x86_64}
extra=()
# (speedtest: minutes under emulation; name it to run it)
x86only=" kvmtest swapprottest discardtest altstacktest avxtest rulswbatchtest rulswfuzz panictest syscall32test vfiotest speedtest wow64test "
if [[ $arch != x86_64 ]]; then
  payload=${RAINYDAY_ARCHES:-/scratch/rainyday}/$arch
  quick=$(for t in $quick; do [[ $x86only == *" $t "* ]] || echo "$t"; done)
  [[ $arch == riscv64 ]] && quick+=" vectortest"
  # (nxtest: QEMU 10.2.1 does not enforce it there, ticket 0177; name it to run it)
  [[ $arch == loongarch64 ]] && quick="$(grep -vx nxtest <<< "$quick") lasxtest"
  # (QEMU 10.2.1 ignores the no-execute bit before ARMv7: get_S1prot; no counter for a vDSO, no huge pages, no network)
  [[ $arch == armv6 ]] && quick=$(grep -vxE 'nxtest|vdsotest|thptest|inet6test' <<< "$quick")
  # (riscv32's vDSO has no clock; its huge pages would be of 4 MiB: none)
  [[ $arch == riscv32 ]] && quick=$(grep -vxE 'vdsotest' <<< "$quick")
  # (its emulated CPUs have no large pages)
  [[ $arch == s390x ]] && quick=$(grep -vxE 'thptest' <<< "$quick")
  # (a no-execute bit: UNIT_CPU='-cpu P5600')
  [[ $arch == mips && ${QEMU_CPU:-} != *P5600* ]] && quick=$(grep -vxE 'nxtest' <<< "$quick")
  # (and there no shell: see unitinit.c)
  [[ $arch == mips && ${QEMU_CPU:-} == *P5600* ]] && quick=$(grep -vxE 'extpartest|fsperm|memcgtest|overlaytest' <<< "$quick")
  [[ $arch == mips ]] && quick+=" mipsfptest colourtest"
  [[ $arch == aarch64 ]] && quick+=" simdkeeptest kvmarmtest"   # (kvmarmtest: skipped, but with MACHINE=virt,virtualization=on,gic-version=3 or 2)
  [[ $arch == i686 ]] && quick+=" altstacktest avxtest i386test"
  BUSYBOX=${BUSYBOX:-$payload/busybox}
  export BUSYBOX_RUN=${BUSYBOX_RUN:-env -u QEMU_CPU qemu-$arch}
  case $arch in
    aarch64) QEMU_CPU=${QEMU_CPU:--cpu cortex-a57} ;;
    ppc64le) QEMU_CPU=${QEMU_CPU:--cpu power9} MACHINE=${MACHINE:-pseries,cap-cfpc=broken,cap-sbbc=broken,cap-ibs=broken,cap-ccf-assist=off}
      QEMU_EXTRA="-nodefaults ${QEMU_EXTRA:-}" ;;
    armv7) QEMU_CPU=${QEMU_CPU:--cpu cortex-a15} BUSYBOX_RUN=${BUSYBOX_RUN/%qemu-armv7/qemu-arm} ;;
    armv6) MACHINE=${MACHINE:-raspi0}; mem=512M; BUSYBOX_RUN=${BUSYBOX_RUN/%qemu-armv6/qemu-arm}      # (no PCI, no virtio: no network)
      QEMU_EXTRA="-dtb $payload/dtb/bcm2708-rpi-zero.dtb ${QEMU_EXTRA:-}" ;;
    i686) QEMU_CPU=${QEMU_CPU:--enable-kvm -cpu host} MACHINE=${MACHINE:-pc} BUSYBOX_RUN=env
      QEMU_EXTRA="-device isa-debug-exit,iobase=0xf4,iosize=0x04 ${QEMU_EXTRA:-}" ;;
    # (the busybox is OpenWrt's, with its libc; no huge pages of a program's own checked yet)
    mips) QEMU_CPU=${QEMU_CPU:--cpu 24Kf} MACHINE=${MACHINE:-malta} BUSYBOX=$payload/root/bin/busybox mem=256M
      export BUSYBOX_LIST=$payload/applets; extra=("lib/ld-musl-mips-sf.so.1=$payload/root/lib/libc.so" "lib/libgcc_s.so.1=$payload/root/lib/libgcc_s.so.1")
      # (QEMU for it unpacked there, if it is not installed)
      if [[ -x $payload/qemu/usr/bin/qemu-system-mips ]]; then
        export QEMU_MODULE_DIR=$payload/qemu/usr/lib/x86_64-linux-gnu/qemu; PATH=$payload/qemu/usr/bin:$PATH; QEMU_EXTRA="-L /usr/share/qemu ${QEMU_EXTRA:-}"
      fi ;;
    s390x) QEMU_CPU=${QEMU_CPU:-} MACHINE=${MACHINE:-s390-ccw-virtio} ;;
    *) QEMU_CPU=${QEMU_CPU:-} ;;
  esac
fi
tests=("$@")
[[ ${#tests[@]} -gt 0 ]] || read -r -a tests <<< "$(echo $quick)"
[[ ${LIST:-} == 1 ]] && { printf '%s\n' "${tests[@]}"; exit 0; }      # LIST=1: their names only
work=${WORK:-$(mktemp -d "${TMPDIR:-/tmp}/rainyday-units.XXXXXX")}
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
printf '#!/bin/ash\nmount -t tmpfs tmpfs /tmp 2>/dev/null\nmkdir -p /sys; mount -t sysfs sysfs /sys 2>/dev/null\ncd /tmp\n' > "$work/run.sh"
[[ -n ${UNITENV:-} ]] && printf 'export %s\n' $UNITENV >> "$work/run.sh"
[[ $arch == armv6 ]] && echo "date -s @$(date +%s) >/dev/null" >> "$work/run.sh"      # (a Raspberry Pi has no clock)
small=; [[ $arch == armv[67] || $arch == i686 || $arch == mips || $arch == riscv32 ]] && small="-D_FILE_OFFSET_BITS=64 -include $here/ilp32-tests.h"     # (a 32-bit arch)
for t in "${tests[@]}"; do
  if [[ ${UNITCC:-gcc} == pxx ]]; then
    "${PXX:-$HOME/pxx-frozen/latest/compiler/pascal26}" --threadsafe -I"$here/../include/uapi" "$here/../user/$t.c" "$work/$t" >"$work/$t.cc" 2>&1 ||
      { grep -m1 error "$work/$t.cc"; exit 1; }
  elif [[ $arch != x86_64 ]]; then
    ARCH=$arch "$here/arch-cc.sh" -O2 -w -pthread $small -idirafter "$here/../include/uapi" -o "$work/$t" "$here/../user/$t.c" || exit 1
    # (mips: its glibc asks for an executable stack, which lld insists on and nxtest looks at: PT_GNU_STACK's PF_X off)
    [[ $arch == mips && $t == nxtest ]] && python3 - "$work/$t" <<'EOF'
import struct, sys
d = bytearray(open(sys.argv[1], 'rb').read())
at, = struct.unpack_from('>I', d, 28)
size, n = struct.unpack_from('>HH', d, 42)
for p in range(at, at + n * size, size):
    if struct.unpack_from('>I', d, p)[0] == 0x6474e551:
        struct.pack_into('>I', d, p + 24, 6)
open(sys.argv[1], 'wb').write(d)
EOF
  else
    gcc -O2 -Wall -static -pthread -idirafter "$here/../include/uapi" -o "$work/$t" "$here/../user/$t.c" || exit 1
  fi
  printf '/bin/%s\n' "$t" >> "$work/run.sh"
  [[ ${MEM:-} == 1 ]] && printf "sleep ${MEMWAIT:-0}; awk -v t=%s '/^(MemFree|MemAvailable|Shmem|Slab|SwapFree)/{s=s\" \"\$1\$2} END{print \"mem after test\", t s}' /proc/meminfo\n" "$t" >> "$work/run.sh"
  extra+=("bin/$t=$work/$t")
done
if [[ " ${tests[*]} " == *" swaptest "* ]] && PATH=$PATH:/sbin:/usr/sbin command -v mke2fs >/dev/null; then
  # (swaptest's swap file: an ext2 with one, 40 MiB of 'Z's; busybox here has no mke2fs)
  mkdir -p "$work/swe" && head -c $((40 << 20)) /dev/zero | tr '\0' Z > "$work/swe/swapfile" &&
    PATH=$PATH:/sbin:/usr/sbin mke2fs -q -F -t ext2 -b 4096 -d "$work/swe" "$work/swe.img" 48M &&
    extra+=("swe.img=$work/swe.img")
fi
if [[ $arch == x86_64 && " ${tests[*]} " == *" swapprottest "* ]]; then
  # (a swap disk whose reads sleep: a loop device's file is in RAM)
  rm -f "$work/swap.img" && truncate -s 32M "$work/swap.img"
  QEMU_EXTRA="${QEMU_EXTRA:-} -drive file=$work/swap.img,format=raw,if=virtio"
fi
if [[ $arch == x86_64 && " ${tests[*]} " == *" discardtest "* ]]; then
  # (a disk of each kind that is told: discard=unmap, holes in the images; found by their sizes)
  for d in dtv:24 dtn:20 dts:28; do rm -f "$work/${d%:*}.img" && truncate -s "${d#*:}M" "$work/${d%:*}.img"; done
  QEMU_EXTRA="${QEMU_EXTRA:-} -drive file=$work/dtv.img,format=raw,if=virtio,discard=unmap"
  QEMU_EXTRA+=" -drive file=$work/dtn.img,format=raw,if=none,id=dtn,discard=unmap -device nvme,drive=dtn,serial=dt0"
  QEMU_EXTRA+=" -drive file=$work/dts.img,format=raw,if=none,id=dts,discard=unmap -device ahci,id=dtahci"
  QEMU_EXTRA+=" -device ide-hd,drive=dts,bus=dtahci.0,discard_granularity=512"
fi
if [[ " ${tests[*]} " == *" discardtest "* || " ${tests[*]} " == *" flushtest "* || " ${tests[*]} " == *" readcachetest "* ]]; then
  # (FITRIM's: an ext4 of 16 MiB, an 8 MiB file to delete, one to keep; flushtest's and readcachetest's disk)
  if PATH=$PATH:/sbin:/usr/sbin command -v mke2fs >/dev/null; then
    mkdir -p "$work/dtfs" && head -c $((8 << 20)) /dev/zero | tr '\0' Q > "$work/dtfs/big" &&
      head -c 65536 /dev/zero | tr '\0' K > "$work/dtfs/keep" &&
      PATH=$PATH:/sbin:/usr/sbin mke2fs -q -F -t ext4 -b 4096 -d "$work/dtfs" "$work/dtfs.img" 16M &&
      extra+=("dtfs.img=$work/dtfs.img")
  fi
fi
printf 'echo UNITS-DONE\n' >> "$work/run.sh"
init=$work/run.sh
if [[ ${BARE:-} == 1 || ${QEMU_CPU:-} == *P5600* ]]; then       # (no busybox that runs there: unitinit.c)
  ARCH=$arch "$here/arch-cc.sh" -O2 $small -o "$work/unitinit" "$here/unitinit.c" || exit 1
  printf '/bin/%s\n' "${tests[@]}" > "$work/tests"
  init=$work/unitinit; extra+=("tests=$work/tests")
fi
"$here/mkroot-busybox.sh" "$work/u.cpio" "${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox}" "$init" "${extra[@]}" >/dev/null
cl=${APPEND-kmalloc.poison=1 uaccess.strict=1 selftest.probe=1}
[[ $arch == armv6 ]] || cl="ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off $cl"   # (QEMU's network, as the tests know it)
if [[ ${ISO:-} == 1 || ${UEFI:-} == 1 ]]; then   # booted by GRUB: a framebuffer, the screen's console
  "$here/mkiso.sh" "$kernel" "$work/u.cpio" "$work/u.iso" "$cl" >/dev/null || exit 1
  boot=(-cdrom "$work/u.iso")
  if [[ ${UEFI:-} == 1 ]]; then
    ovmf=${OVMF:-/usr/share/OVMF}
    cp "$ovmf/OVMF_VARS_4M.fd" "$work/vars.fd"
    boot+=(-machine q35 -drive "if=pflash,format=raw,readonly=on,file=$ovmf/OVMF_CODE_4M.fd"
           -drive "if=pflash,format=raw,file=$work/vars.fd")
  fi
else
  boot=(-kernel "$kernel" -initrd "$work/u.cpio" -append "$cl")
fi
if [[ $arch != x86_64 ]]; then
  # shellcheck disable=SC2086
  timeout -k 5 "${TIMEOUT:-900}" nice "qemu-system-$( case $arch in armv[67]) echo arm ;; i686) echo i386 ;; *) echo "${arch%le}" ;; esac)" -machine "${MACHINE:-virt}" ${QEMU_CPU:-} -m "${mem:-1G}" ${QEMU_EXTRA:-} \
    ${SERIAL:--serial file:$work/console} -display none -no-reboot $([[ $arch == aarch64 || $arch == armv[67] ]] && echo "-semihosting-config enable=on,target=native") \
    $([[ $arch == i686 || $arch == mips || $arch == s390x ]] || echo "-global virtio-mmio.force-legacy=false") $([[ $arch == armv6 ]] || echo "-netdev user,id=n0 -device virtio-net-$([[ $arch == loongarch64 || $arch == ppc64le || $arch == i686 || $arch == mips ]] && echo pci || { [[ $arch == s390x ]] && echo ccw || echo device; }),netdev=n0") "${boot[@]}" </dev/null >/dev/null 2>&1
else
# shellcheck disable=SC2086
timeout "${TIMEOUT:-900}" nice qemu-system-x86_64 ${QEMU_CPU:--enable-kvm -cpu host} -m "${mem:-1G}" ${QEMU_EXTRA:-} \
  ${SERIAL:--serial file:$work/console} -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  "${boot[@]}" </dev/null >/dev/null 2>&1
fi
grep -aE 'test|: ok|UNITS-DONE|panic|FAIL|trap|[re]ip|SMEP|SMAP|uaccess|rainyday: (iommu|APIC)' "$work/console" | grep -av '^/bin'
# each test once for each time it was asked for, by its last word on itself:
# "NAME: ok" (not the lines a test prints on its way), and no FAIL of its own
ok=0
for t in $(printf '%s\n' "${tests[@]}" | sort -u); do
  asked=$(printf '%s\n' "${tests[@]}" | grep -cx -- "$t")
  said=$(tr -d '\r' < "$work/console" | grep -acE "^$t: ok( [^ ]|\$)")
  if grep -aqE "^$t: .*FAIL" "$work/console"; then said=0; fi
  if ((said < asked)); then echo "units: not ok: $t"; else said=$asked; fi
  ok=$((ok + said))
done
echo "units: $ok/${#tests[@]} ok$(grep -aq UNITS-DONE "$work/console" || echo ' (did not finish)')"
[[ $ok == "${#tests[@]}" ]]
