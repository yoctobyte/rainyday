#!/usr/bin/env bash
# Rainyday full regression, for the end of a batch (not after every change:
# the quick check is one build and tools/units.sh). Builds the kernels,
# then boots each test on each, one VM at a time, niced. About 40 boots.
#   PXX_ALLOW_FULL_SUITE=1 tools/regress.sh [SECTION...]
# SECTION: uapi model prove fuzz sysrq units suites disks alpine blk devices virtio1 vmms nvme profiles
#          usb acpi (default: all, in that order)
# KS="gcc pxx"   the kernels (kernel/build/K); PXX=... the pxx compiler
#                (default ~/pxx-gbx/compiler/pascal26)
# Each check prints "regress: NAME ok" or "regress: NAME FAIL" (with the
# lines that matter); the last line counts them. Needs the Alpine root
# tools/alpineboot.sh uses, ~/vmm/{cloud-hypervisor,firecracker}, and
# $RAINYDAY_PAYLOAD/busybox-pxx2829 (pixx's busybox, built by pxx 28292a07c7;
# BB=...: another). No internet: the NIC checks fetch a file from a web
# server on the host.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cd "$here/.."
PXX=${PXX:-$HOME/pxx-gbx/compiler/pascal26}
KS=${KS:-gcc pxx}
BB=${BB:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx53fd}
export TMPDIR=${TMPDIR:-/tmp}
export LOGIN_WAIT=${LOGIN_WAIT:-120}   # (Alpine's login prompt: generous, for a loaded host)
work=$(mktemp -d "$TMPDIR/rainyday-regress.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"; [[ -n ${web:-} ]] && kill "$web" 2>/dev/null' EXIT
pass=0 fail=0

# check NAME LOG MARKER...: ok when the log holds every marker (extended regexps)
check() {
  local name=$1 log=$2 ok=1 m
  shift 2
  for m in "$@"; do grep -aqE -- "$m" "$log" || ok=0; done
  grep -av ': ok$' "$log" | grep -aqE '(^|[^a-z])panic[:(]|Kernel panic|trap [0-9]+ at|timed out' && ok=0   # (not "panictest: ok", "downtest panic: ok")
  if [[ $ok == 1 ]]; then pass=$((pass + 1)); echo "regress: $name ok"
  else fail=$((fail + 1)); echo "regress: $name FAIL (log: $TMPDIR/regress-fail-$fail.log)"
    cp "$log" "$TMPDIR/regress-fail-$fail.log"; grep -aE 'FAIL|(^|[^a-z])panic[:(]|trap|timed out|error' "$log" | head -5 | sed 's/^/    /'; fi
}
# fsck_clean LOG: what e2fsck -fn said beyond its summary line, if anything
fsck_noise() {
  awk '/^--- e2fsck -fn:/{on=1;next} on&&/^(---|sparse|work dir)/{on=0} on' "$1" |
    grep -vE '^Pass|files \(|^$|narrower|Optimize|^e2fsck [0-9]' | sed 's/^/    FSCK: /'
}
kname() { echo "kernel/build/$1/rainyday.elf"; }
# a web server for the NIC checks (one file, on the host's loopback: QEMU's
# user network reaches it as 10.0.2.2)
webserve() {
  [[ -n ${web:-} ]] && return
  mkdir -p "$work/www" && echo RAINYDAY-NET-OK > "$work/www/ok.txt"
  port=$(( 20000 + RANDOM % 20000 ))
  python3 -I -m http.server --bind 127.0.0.1 --directory "$work/www" "$port" >/dev/null 2>&1 &
  web=$!
}
fetch() { echo "wget -q -O - http://10.0.2.2:$port/ok.txt | sed s/^/NET:/"; }

build() {
  echo "== build"
  (cd kernel && nice make -s -j3 TOOLCHAIN=gcc >/dev/null && nice make -s -j3 TOOLCHAIN=pxx PXX="$PXX" >/dev/null) ||
    { echo "regress: build FAIL"; exit 1; }
  nice make -s -C drivers >/dev/null || { echo "regress: drivers build FAIL"; exit 1; }
  # pxx's build of them: a failure counts (and its checks fail), the rest goes on
  pxx_drivers=1
  nice make -s -j3 -C drivers PXX="$PXX" > "$work/pd.log" 2>&1 || pxx_drivers=0
  echo "pxx drivers built: $pxx_drivers" >> "$work/pd.log"
  check "drivers built by pxx" "$work/pd.log" 'pxx drivers built: 1'
  gcc -O2 -static -o "$work/falloctest" user/falloctest.c && gcc -O2 -static -o "$work/xattrtest" user/xattrtest.c &&
    gcc -O2 -static -o "$work/fstimetest" user/fstimetest.c
    gcc -O2 -static -o "$work/tmpfiletest" user/tmpfiletest.c
}

s_uapi() {
  PXX="$PXX" tools/uapicheck.sh > "$work/h.log" 2>&1
  check "include/uapi equal to Linux's ABI (gcc and pxx)" "$work/h.log" '^uapicheck: ok'
}
# the device gate's model (docs/assurance/gate-model.py, ticket 0053): every
# state of the code's rules ok, and each bug planted in them found
s_model() {
  { python3 -I docs/assurance/gate-model.py && python3 -I docs/assurance/gate-model.py --plant && echo "model: ok"; } > "$work/m.log" 2>&1
  check "the device gate's model: the rules hold, each planted bug found" "$work/m.log" '^model: ok'
}
# the small functions' contracts (tools/prove.sh, ticket 0052; CBMC from
# $RAINYDAY_PAYLOAD/cbmc): each verified, each planted bug found
s_prove() {
  if [[ ! -x ${CBMC:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/cbmc/x/usr/bin/cbmc} ]]; then
    echo "  (no CBMC: the contracts not checked)"; return
  fi
  { nice tools/prove.sh && nice tools/prove.sh --plant && echo "prove: all"; } > "$work/pv.log" 2>&1
  check "the small functions' contracts: verified, each planted bug found" "$work/pv.log" '^prove: all'
}
# random system calls (tools/fuzz.sh, ticket 0055): 3 minutes a kernel, a
# seed of the day's, under the invariants
s_fuzz() {
  local seed=$(( $(date +%s) / 86400 ))
  for k in $KS; do
    tools/fuzz.sh "$seed" 3 "$(kname "$k")" > "$work/fz.log" 2>&1
    check "fuzz $k (seed $seed, 3 min)" "$work/fz.log" '^fuzz: PASS'
  done
}
# Magic SysRq from the PS/2 keyboard and a serial BREAK (tools/sysrqcheck.sh, 0062)
s_sysrq() {
  for k in $KS; do
    tools/sysrqcheck.sh "$(kname "$k")" > "$work/sq.log" 2>&1; check "sysrq $k (keyboard, serial BREAK, mask)" "$work/sq.log" '^sysrqcheck: ok'
  done
}
s_units() {
  for k in $KS; do
    tools/units.sh "$(kname "$k")" > "$work/u.log" 2>&1; check "units $k" "$work/u.log" 'units: ([0-9]+)/\1 ok$'
    QEMU_EXTRA="-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on -smp 4" \
      tools/units.sh "$(kname "$k")" > "$work/u.log" 2>&1
    check "units $k, smp 4, IOMMU and interrupt remapping" "$work/u.log" 'units: ([0-9]+)/\1 ok$' 'interrupt remapping on'
    # the core's invariants checked as it runs (ticket 0054: every 50th return
    # to user mode all of it, every return the returning process's own)
    APPEND="kmalloc.poison=1 uaccess.strict=1 selftest.probe=1 invariants=50" QEMU_EXTRA="-smp 4" \
      tools/units.sh "$(kname "$k")" > "$work/u.log" 2>&1
    check "units $k, the invariants checked as it runs" "$work/u.log" 'units: ([0-9]+)/\1 ok$'
    APPEND="" tools/units.sh "$(kname "$k")" speedtest > "$work/u.log" 2>&1     # (its checks: without the debug options)
    check "speedtest $k, a plain boot" "$work/u.log" '^speedtest: ok'
  done
}
s_suites() {
  for k in $KS; do
    if [[ $k == gcc ]]; then a=(TOOLCHAIN=gcc); else a=(TOOLCHAIN=pxx PXX="$PXX"); fi
    (cd kernel && PXX_ALLOW_FULL_SUITE=1 nice make "${a[@]}" test test-sh) > "$work/s.log" 2>&1
    check "suites $k (make test test-sh)" "$work/s.log" 'PASS'
    grep -aq FAIL "$work/s.log" && { fail=$((fail + 1)); echo "regress: suites $k: a FAIL in the log"; }
  done
}
s_disks() {
  for k in $KS; do
    for cfg in "ext2 1024" "ext4 4096"; do set -- $cfg
      UNITS="$work/falloctest $work/fstimetest $work/tmpfiletest" FSTYPE=$1 timeout 500 nice tools/disktest.sh "$(kname "$k")" "$BB" "$2" > "$work/d.log" 2>&1
      check "disk $k $1/$2" "$work/d.log" DISK-DONE 'falloctest: ok' 'fstimetest: ok' 'tmpfiletest: ok'; fsck_noise "$work/d.log"
    done
    # the same ext4 disk served by Alpine's fuse2fs, a process (0057); and
    # fuse2fs and ntfs-3g in Alpine (their packages fetched once)
    FUSE=1 UNITS="$work/falloctest $work/xattrtest" FSTYPE=ext4 timeout 500 nice tools/disktest.sh "$(kname "$k")" "$BB" 4096 > "$work/d.log" 2>&1
    check "disk $k ext4/4096 through fuse2fs" "$work/d.log" DISK-DONE 'falloctest: ok' 'xattrtest: ok'; fsck_noise "$work/d.log"
    timeout 500 nice tools/fuse-alpine.sh "$(kname "$k")" > "$work/f.log" 2>&1
    check "fuse2fs and ntfs-3g in Alpine $k" "$work/f.log" 'fuse-alpine: PASS'
    timeout 500 nice tools/roottest.sh "$(kname "$k")" "$BB" > "$work/r.log" 2>&1
    check "root on disk $k" "$work/r.log" ROOT-DONE; fsck_noise "$work/r.log"
    FUZZ=100 timeout 500 nice tools/ext-hostile.sh "$(kname "$k")" > "$work/h.log" 2>&1
    check "hostile ext images $k" "$work/h.log" HOSTILE-DONE '^exthostile: ok'
  done
}
s_alpine() {
  for k in $KS; do
    SPACE=600 CMDS='apk --version | sed s/^/APK:/; echo ALP-DONE' WAIT=200 timeout 400 nice tools/alpineboot.sh "$(kname "$k")" > "$work/a.log" 2>&1
    check "alpine $k" "$work/a.log" '^APK:apk' '^ALP-DONE'
  done
}
s_blk() {
  for k in $KS; do
    timeout 400 nice tools/blktest.sh "$(kname "$k")" "$BB" > "$work/b.log" 2>&1
    check "block devices $k" "$work/b.log" BLK-DONE 'loop image: e2fsck: clean' 'raw write seen: RAW-OK!'
  done
}
s_devices() {
  webserve
  for k in $KS; do
    DISK=ahci MACHINE=q35 FSTYPE=ext4 timeout 400 nice tools/disktest.sh "$(kname "$k")" /bin/busybox 4096 > "$work/d.log" 2>&1
    check "AHCI disk $k" "$work/d.log" DISK-DONE; fsck_noise "$work/d.log"
    timeout 200 nice tools/hwreporttest.sh "$(kname "$k")" "$BB" > "$work/h.log" 2>&1
    check "PCI in /sys, lspci -k and rainyday-hwreport $k" "$work/h.log" 'hwreporttest: PASS'
    # (pxx's busybox for these since 28292a07c7: before it, a child exec'd
    # after putenv/setenv lost the variables, so udhcpc's script ran
    # without $interface and $ip, and ping had no FEATURE_FANCY_PING, so
    # no -c; netlink and packet sockets bind since 89ec512880)
    timeout 200 nice tools/multinictest.sh "$(kname "$k")" "$BB" > "$work/m.log" 2>&1
    check "three NICs, DHCP and a fetch on each $k" "$work/m.log" 'multinictest: PASS'
    timeout 300 nice tools/ipparamtest.sh "$(kname "$k")" "$BB" > "$work/i.log" 2>&1
    check "ip= on the command line; no address without it $k" "$work/i.log" '^ipparamtest: ok'
    NIC=igb timeout 200 nice tools/carriertest.sh "$(kname "$k")" "$BB" > "$work/c.log" 2>&1
    check "the link pulled and back: carrier apart from up $k" "$work/c.log" 'carriertest: PASS'
    timeout 200 nice tools/tuntest.sh "$(kname "$k")" "$BB" > "$work/t.log" 2>&1
    check "TUN and TAP made by a process, ping through each $k" "$work/t.log" 'tuntest: PASS'
    # RULSW (0083): NT calls to NOT, a PE through peload; with ReactOS's
    # DLLs (its ISO or ROS_SYSTEM32) also M2 and M3, else said skipped
    timeout 300 nice tools/rulswtest.sh "$(kname "$k")" "$BB" > "$work/r.log" 2>&1
    check "NT processes: RULSW and NOT (rulswtest) $k" "$work/r.log" 'rulswtest: PASS'
    # NetBSD's wm, pcn, re and vioif as a process (drivers/rumpnic: built only with a
    # rump build, make -C drivers RUMP=..., docs/rump-nic.md)
    if [[ -x drivers/build/rumpnic ]]; then
      # (NIC:IOMMU:USER:BIND; with a user, it gives up root under seccomp;
      # bind: the card gated after boot, through sysfs, as the live image does;
      # virtio without the IOMMU: QEMU's virtio passes by a vIOMMU unless
      # iommu_platform=on, which NetBSD's virtio does not negotiate: 0090)
      for v in e1000:-:-:- igb:-:150:- pcnet:-:-:- e1000:1:150:- pcnet:1:150:bind rtl8139:-:150:bind virtio:-:150:-; do
        IFS=: read -r nic io u b <<< "$v"; [[ $io == - ]] && io=; [[ $u == - ]] && u=; [[ $b == - ]] && b=
        NIC=$nic IOMMU=$io BIND=$b DRIVER_ARGS=${u:+"-u $u"} timeout 300 nice tools/rumpnictest.sh "$(kname "$k")" "$BB" > "$work/r.log" 2>&1
        check "NetBSD's driver for $nic as a process (IOMMU=${io:-none}${u:+, as $u}${b:+, gated after boot}) $k" "$work/r.log" 'rumpnictest: PASS'
      done
    else
      echo "regress: rumpnic not built (no rump build): skipped"
    fi
    # the same with its rump kernel compiled by pxx (tools/rump-pxx-build.sh,
    # from the gcc rump tree RUMP_TREE; built once a run: ~6 minutes)
    if [[ -f ${RUMP_TREE:=${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/rump-gcc}/cc-commands.log ]]; then
      if [[ ! -e $work/rumppxx ]]; then
        PXX="$PXX" ALLPXX=1 tools/rump-pxx-build.sh "$RUMP_TREE" "$work/rumppxx" > "$work/rpb.log" 2>&1
        check "rumpnic's rump kernel compiled by pxx, and all of it by pxx (tools/rump-pxx-build.sh)" "$work/rpb.log" '^rump-pxx-build: done: .*/rumpnic.pxx'
      fi
      if [[ -x $work/rumppxx/rumpnic ]]; then
        for v in e1000:-:- rtl8139:1:150 virtio:-:-; do
          IFS=: read -r nic io u <<< "$v"; [[ $io == - ]] && io=; [[ $u == - ]] && u=
          NIC=$nic IOMMU=$io DRIVER_ARGS=${u:+"-u $u"} timeout 300 nice tools/rumpnictest.sh "$(kname "$k")" "$BB" "$work/rumppxx/rumpnic" > "$work/r.log" 2>&1
          check "NetBSD's driver for $nic, its rump kernel by pxx (IOMMU=${io:-none}${u:+, as $u}) $k" "$work/r.log" 'rumpnictest: PASS'
        done
        # (and with nothing of gcc's: librumpuser and rumpnic's own files by pxx, linked by pxx)
        for v in e1000:-:- rtl8139:1:150 virtio:-:-; do
          IFS=: read -r nic io u <<< "$v"; [[ $io == - ]] && io=; [[ $u == - ]] && u=
          NIC=$nic IOMMU=$io DRIVER_ARGS=${u:+"-u $u"} timeout 300 nice tools/rumpnictest.sh "$(kname "$k")" "$BB" "$work/rumppxx/rumpnic.pxx" > "$work/r.log" 2>&1
          check "NetBSD's driver for $nic, all by pxx (IOMMU=${io:-none}${u:+, as $u}) $k" "$work/r.log" 'rumpnictest: PASS'
        done
      fi
    else
      echo "regress: no gcc rump tree at $RUMP_TREE (tools/rump-build.sh): the pxx rumpnic skipped"
    fi
    for nic in e1000 e1000e igb; do
      NIC=$nic DISK=ahci SPACE=600 CMDS="$(fetch); echo ALP-DONE" QEMU_EXTRA="-smp 4 -machine q35" WAIT=60 \
        timeout 400 nice tools/alpineboot.sh "$(kname "$k")" > "$work/a.log" 2>&1
      check "$nic $k" "$work/a.log" '^NET:RAINYDAY-NET-OK' '^ALP-DONE'
    done
  done
}
s_virtio1() {
  webserve
  for k in $KS; do
    DISK=virtio1 FSTYPE=ext4 timeout 400 nice tools/disktest.sh "$(kname "$k")" /bin/busybox 4096 > "$work/d.log" 2>&1
    check "virtio 1.x disk $k" "$work/d.log" DISK-DONE
    NIC=virtio-net-pci,disable-legacy=on SPACE=600 WAIT=200 CMDS="$(fetch)"'; lk() { i=0; while [ $i -lt 500 ]; do ( : ); echo x > /tmp/lk; rm /tmp/lk; i=$((i+1)); done; sleep 1; grep KmallocSmall /proc/meminfo | tr -s " " | cut -d" " -f2; }; lk >/dev/null; a=$(lk); b=$(lk); echo "LEAK: $a $b"; [ $((b - a)) -lt 64 ] && echo LEAK-FLAT; echo ALP-DONE' \
      timeout 400 nice tools/alpineboot.sh "$(kname "$k")" > "$work/a.log" 2>&1
    tr -d '\r' < "$work/a.log" > "$work/a2.log"
    check "virtio-net 1.x and leak check $k" "$work/a2.log" '^NET:RAINYDAY-NET-OK' '^LEAK-FLAT' '^ALP-DONE'
  done
}
s_vmms() {
  webserve
  for k in $KS; do
    VMM=cloud-hypervisor CH_CPUS=4 SPACE=200 WAIT=60 CMDS='cat /etc/alpine-release; nproc; echo CHOK' \
      timeout 300 tools/alpineboot.sh "$(kname "$k")" > "$work/v.log" 2>&1
    check "cloud-hypervisor $k" "$work/v.log" '^CHOK' '^4'
    VMM=microvm QEMU_EXTRA="-smp 4" SPACE=600 WAIT=60 CMDS="dmesg | grep -ac 'at mmio'; $(fetch); echo MVOK" \
      timeout 400 tools/alpineboot.sh "$(kname "$k")" > "$work/v.log" 2>&1
    check "microvm $k" "$work/v.log" '^MVOK' '^NET:RAINYDAY-NET-OK'
    VMM=firecracker CH_CPUS=4 SPACE=200 WAIT=60 CMDS='nproc; echo FCOK' \
      timeout 300 tools/alpineboot.sh "$(kname "$k")" > "$work/v.log" 2>&1
    check "firecracker $k" "$work/v.log" '^FCOK' '^4'
    SPACE=200 WAIT=30 CMDS='date -u +%Y | sed s/^/YEAR:/; echo DTOK' timeout 300 tools/alpineboot.sh "$(kname "$k")" > "$work/v.log" 2>&1
    check "the CMOS clock $k" "$work/v.log" "^YEAR:$(date -u +%Y)" '^DTOK'
  done
}
s_nvme() {
  for k in $KS; do
    DISK=nvme UNITS="$work/falloctest $work/xattrtest" FSTYPE=ext4 timeout 500 nice tools/disktest.sh "$(kname "$k")" "$BB" 4096 > "$work/d.log" 2>&1
    check "NVMe disk $k" "$work/d.log" DISK-DONE 'falloctest: ok' 'xattrtest: ok'; fsck_noise "$work/d.log"
  done
}
s_profiles() {
  (cd kernel && PXX_ALLOW_FULL_SUITE=1 nice make -s check-units) > "$work/p.log" 2>&1
  check "kernel check-units" "$work/p.log" '^check-units: ok'
  nice tools/wcryptotest.sh 300 > "$work/p.log" 2>&1
  check "WPA crypto on the host, against Python's (lib/wcrypto.c)" "$work/p.log" '^wcryptotest: ok'
  for k in $KS; do
    if [[ $k == gcc ]]; then a=(TOOLCHAIN=gcc); else a=(TOOLCHAIN=pxx PXX="$PXX"); fi
    # the 32-bit no-MMU profile (Xtensa, 0004): builds, no warnings
    (cd kernel && nice make -s -j3 "${a[@]}" PROFILE=esp32s3) > "$work/p.log" 2>&1 && ! grep -qi 'warning' "$work/p.log" &&
      echo "esp32s3: built" >> "$work/p.log"
    check "profile esp32s3 $k: 32-bit, no MMU, warnings clean" "$work/p.log" '^esp32s3: built'
    # booted in Espressif's QEMU: each tests/xtensa program as /init (0014)
    env "${a[@]}" timeout 900 nice tools/esp32test.sh > "$work/p.log" 2>&1
    check "ESP32-S3 in QEMU $k: the 32-bit ABI, mmap, signals, vfork + exec, files and programs from flash" "$work/p.log" '^esp32test: PASS'
    # Wi-Fi's WPA crypto (lib/wcrypto.c, 0068), on the S3 as this compiler built it (with the libraries, when fetched)
    if wb=$(tools/esp32-wifi-blobs.sh 2>/dev/null | tail -1) && [[ -d $wb ]]; then
      env "${a[@]}" WIFI_BLOBS="$wb" CMDLINE=ktest=wcrypto SECS=60 UNTIL='ktest: wcrypto' timeout 300 nice \
        tools/esp32-exec.sh init=tests/xtensa/idle.c > "$work/p.log" 2>&1
      check "ESP32-S3 WPA crypto $k" "$work/p.log" 'ktest: wcrypto ok'
    fi
    (cd kernel && nice make -s -j3 "${a[@]}" PROFILE=microvm) > "$work/p.log" 2>&1 ||
      { fail=$((fail + 1)); echo "regress: profile microvm $k: build FAIL"; continue; }
    VMM=microvm QEMU_EXTRA="-smp 4" SPACE=600 WAIT=60 CMDS='nproc; echo MVOK' \
      timeout 400 tools/alpineboot.sh "kernel/build/$k-microvm/rainyday.elf" > "$work/v.log" 2>&1
    check "profile microvm $k, in microvm" "$work/v.log" '^MVOK' '^4'
    VMM=firecracker CH_CPUS=4 SPACE=200 WAIT=60 CMDS='nproc; echo FCOK' \
      timeout 300 tools/alpineboot.sh "kernel/build/$k-microvm/rainyday.elf" > "$work/v.log" 2>&1
    check "profile microvm $k, in Firecracker" "$work/v.log" '^FCOK' '^4'
  done
}
s_acpi() {
  (cd tools/amltest && nice make -s && nice make -s PXX="$PXX") > "$work/m.log" 2>&1
  for t in build build-pxx; do
    tools/amltest/$t/amltest -q -e '\MAIN' tests/acpi/semantics.aml > "$work/m.log" 2>&1
    check "AML interpreter on the host ($t), its tests" "$work/m.log" '^\\MAIN .* = 0$' '^errors: 0'
    tools/amltest/$t/amltest -q -e '\MAIN' tests/acpi/fields.aml > "$work/m.log" 2>&1
    check "AML fields over emulated hardware ($t)" "$work/m.log" '^\\MAIN .* = 0$' '^errors: 0'
    tools/amltest/$t/amltest -q -Q 0x42 -e '\MAIN' -e '\QCHK' tests/acpi/ec.aml > "$work/m.log" 2>&1
    check "AML embedded controller, emulated ($t)" "$work/m.log" '^\\MAIN .* = 0$' '^\\QCHK .* = 0x42$' '^errors: 0'
    tools/amltest/$t/amltest -q -e '\MAIN' tests/acpi/routing.aml > "$work/m.log" 2>&1
    check "AML PCI routing, an unset link set by _SRS ($t)" "$work/m.log" '00:01 INTA -> GSI 5 level low' '00:02 INTB -> GSI 18 ' '^\\MAIN .* = 0$'
    # (a method calling itself twice, 40 deep: 2^40 calls in a shallow stack; stopped
    #  by the 30 s budget or the stack's, not left to hold the big lock: 0067)
    timeout 90 tools/amltest/$t/amltest -q -e '\MAIN' tests/acpi/explode.aml > "$work/m.log" 2>&1; echo "exit $?" >> "$work/m.log"
    check "AML: an evaluation that does not end is stopped ($t)" "$work/m.log" '^errors: 1' '^exit 1$'   # (amltest exits 1 when it counted errors; 124 would be the timeout)
  done
  for k in $KS; do
    tools/cpiocattest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "initramfs: several archives one after another, a later file replacing $k" "$work/a.log" '^cpiocattest: PASS'
    tools/initrdadopttest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "initramfs: page-aligned files kept where they lay (64 MiB in 150 MiB, given back when removed) $k" "$work/a.log" '^initrdadopttest: PASS'
    for m in q35 pc microvm,acpi=on,rtc=on; do   # (microvm: hardware-reduced ACPI, the power button through the GED)
      MACHINE=$m tools/acpitest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "ACPI on $m (routing, power button, soft off) $k" "$work/a.log" '^acpitest: ok'
    done
    POWER=1 tools/acpitest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "ACPI power supplies and lid (tests/acpi/power.aml: power_supply BAT0 and AC, SW_LID) $k" "$work/a.log" '^acpitest: ok'
    for m in pc q35; do   # (q35: the slot behind a PCIe root port, its BARs in the port's window)
      MACHINE=$m tools/hotplugtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "PCI hotplug on $m (ACPI: device_add, the uevents and sysfs, e1000 takes it and lets go, handed to the gate, ejected, twice) $k" "$work/a.log" '^hotplugtest: ok'
      MACHINE=$m NIC=virtio-net-pci tools/hotplugtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "PCI hotplug on $m, virtio-net (taken, unbound, released at the eject) $k" "$work/a.log" '^hotplugtest: ok'
      MACHINE=$m tools/diskhotplugtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "disk hotplug on $m (virtio-blk added, mounted, ejected while mounted: EIO, unmounted, added again) $k" "$work/a.log" '^diskhotplugtest: ok'
      MACHINE=$m DISK=nvme tools/diskhotplugtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "disk hotplug on $m, NVMe (the same: shut down at the eject) $k" "$work/a.log" '^diskhotplugtest: ok'
      MACHINE=$m DISK=ahci tools/diskhotplugtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "disk hotplug on $m, AHCI (in the slot from boot: ejected while mounted) $k" "$work/a.log" '^diskhotplugtest: ok'
      MACHINE=$m BRIDGE=1 tools/diskhotplugtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "bridge hotplug on $m (a bridge and the disk behind it at once: numbered, windows sized, ejected together) $k" "$work/a.log" '^diskhotplugtest: ok'
      MACHINE=$m BRIDGE=1 NESTED=1 tools/diskhotplugtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "nested bridge hotplug on $m (a bridge behind a hot-added bridge gets a bus number) $k" "$work/a.log" '^diskhotplugtest: ok'
      MACHINE=$m SMP=$([[ $m == q35 ]] && echo 4 || echo 1) tools/s4test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "hibernation on $m (an image to disk, off, back: tmpfs, a running counter, a mounted disk; used once) $k" "$work/a.log" '^s4test: ok'
      if [[ $m == q35 ]]; then   # (RAM past 4 GiB: the stub's tables over it, the block cache left out)
        MACHINE=$m SMP=4 MEM=6144 tools/s4test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
        check "hibernation on $m with 6 GiB (RAM past 4 GiB) $k" "$work/a.log" '^s4test: ok'
        GATE=1 IOMMU=1 SMP=4 tools/s4test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
        check "hibernation on $m with VT-d and interrupt remapping on, a gated NVMe's driver across it (reset, set up again) $k" "$work/a.log" '^s4test: ok'
      else
        GATE=1 MACHINE=$m tools/s4test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
        check "hibernation on $m, a gated NVMe's driver across it (no IOMMU) $k" "$work/a.log" '^s4test: ok'
        DAMAGE=1 MACHINE=$m tools/s4test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
        check "hibernation on $m, a damaged image refused (a fresh boot) $k" "$work/a.log" '^s4test: ok'
      fi
    done
    for m in pc q35; do   # (q35: the chipset's own registers put back, its ACPI block among them)
      MACHINE=$m tools/s3test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "suspend to RAM on $m (ACPI S3, woken twice by QEMU: the timer, the clock, serial input after) $k" "$work/a.log" '^s3test: ok'
    done
    DISK=virtio NIC=virtio-net-pci tools/s3test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "suspend to RAM with virtio-blk and virtio-net (legacy): a reader through the sleep, the disk and a fetch after $k" "$work/a.log" '^s3test: ok'
    DISK=virtio1 NIC=virtio1 IOMMU=1 SMP=4 tools/s3test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "suspend to RAM with virtio 1.x disk and card (MSI-X, VT-d, 4 CPUs) $k" "$work/a.log" '^s3test: ok'
    WAKE=rtc MACHINE=q35 tools/s3test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "suspend to RAM woken by the clock's alarm (sysfs wakealarm, then BusyBox's rtcwake: its ioctls) $k" "$work/a.log" '^s3test: ok'
    DISK="nvme ahci virtio1" NIC=e1000e IOMMU=1 SMP=4 tools/s3test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "suspend to RAM with every driver at once (NVMe, AHCI, virtio-blk, e1000e: each quieted, readers through the sleep, set up again; VT-d, 4 CPUs) $k" "$work/a.log" '^s3test: ok'
    GATE=1 IOMMU=1 SMP=4 tools/s3test.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "suspend to RAM with a user-space driver (the gate's NVMe: one not handling sleep refused, one not answering called off, one shutting down and setting up again; VT-d, 4 CPUs) $k" "$work/a.log" '^s3test: ok'
    MACHINE=q35 NATIVE=1 tools/hotplugtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "PCIe native hotplug (pciehp: the root port's slot, its MSI, power off to eject) $k" "$work/a.log" '^hotplugtest: ok'
    tools/downtest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "power off and restart as a PC needs them (caches flushed, CPUs stopped, each way to restart, panic=, the power button) $k" "$work/a.log" '^downtest: PASS'
    VMM=ch tools/acpitest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
    check "ACPI on cloud-hypervisor (hardware-reduced: the GED's power button, soft off) $k" "$work/a.log" '^acpitest: ok'
    for fw in bios uefi; do
      FW=$fw timeout 400 nice tools/netboottest.sh "$(kname "$k")" "$BB" > "$work/a.log" 2>&1
      check "network boot by PXE ($fw), a machine told by its MAC $k" "$work/a.log" 'netboottest: PASS'
    done
  done
}
s_usb() {
  for k in $KS; do
    IOMMU=ir HUB=1 HOTPLUG=1 DRIVER_ARGS="-u 150" timeout 300 nice tools/usbtest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB (usbhid: hub, hotplug, uid 150, interrupt remapping) $k" "$work/x.log" 'usbtest: PASS'
    timeout 300 nice tools/usbtest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB without an IOMMU $k" "$work/x.log" 'usbtest: PASS'
    timeout 300 nice tools/consoletest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "typing into the screen's console: a USB keyboard through usbhid, the PS/2 one $k" "$work/x.log" '^consoletest: PASS'
    IOMMU=ir DRIVER_ARGS="-u 150" timeout 300 nice tools/usbstoragetest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB storage as nbd (uid 150, interrupt remapping) $k" "$work/x.log" 'usbstoragetest: PASS'
    BSIZE=4096 timeout 300 nice tools/usbstoragetest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB storage, 4096-byte blocks $k" "$work/x.log" 'usbstoragetest: PASS'
    CARD=1 timeout 300 nice tools/usbstoragetest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB card reader: two units, a disc in and out $k" "$work/x.log" 'usbstoragetest: PASS'
    timeout 300 nice tools/usbnettest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB network adapter (CDC-ECM, uid 150): DHCP, ping, fetch, unplugged $k" "$work/x.log" 'usbnettest: PASS'
    HC=ehci HOTPLUG=1 DRIVER_ARGS="-u 150" timeout 300 nice tools/usbtest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB on EHCI (hotplug, uid 150) $k" "$work/x.log" 'usbtest: PASS'
    HC=ehci CARD=1 IOMMU=ir DRIVER_ARGS="-u 150" timeout 300 nice tools/usbstoragetest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB storage on EHCI (card reader, INTx, interrupt remapping) $k" "$work/x.log" 'usbstoragetest: PASS'
    HC=uhci HUB=1 DRIVER_ARGS="-u 150" timeout 300 nice tools/usbtest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB on UHCI (behind a hub, uid 150) $k" "$work/x.log" 'usbtest: PASS'
    HC=uhci DRIVER_ARGS="-u 150" timeout 300 nice tools/usbstoragetest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB storage on UHCI $k" "$work/x.log" 'usbstoragetest: PASS'
    HC=ohci HUB=1 HOTPLUG=1 IOMMU=ir DRIVER_ARGS="-u 150" timeout 300 nice tools/usbtest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB on OHCI (hub, hotplug, uid 150, interrupt remapping) $k" "$work/x.log" 'usbtest: PASS'
    HC=ohci CARD=1 DRIVER_ARGS="-u 150" timeout 300 nice tools/usbstoragetest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB storage on OHCI (card reader) $k" "$work/x.log" 'usbstoragetest: PASS'
    HC=companion HOTPLUG=1 IOMMU=ir DRIVER_ARGS="-u 150" timeout 300 nice tools/usbtest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB: EHCI hands full speed to its UHCI companion (two usbhid, hotplug) $k" "$work/x.log" 'usbtest: PASS'
    for io in "" 1 ir; do
      IOMMU=$io LIB=1 timeout 300 nice tools/vfiotest.sh "$(kname "$k")" > "$work/x.log" 2>&1
      check "device gate (IOMMU=${io:-none}) $k" "$work/x.log" 'vfiotest: PASS'
    done
    IOMMU=ir ARGS=intx timeout 300 nice tools/vfiotest.sh "$(kname "$k")" > "$work/x.log" 2>&1
    check "device gate, INTx, interrupt remapping $k" "$work/x.log" 'vfiotest: PASS'
    QEMU_EXTRA="-device bochs-display" APPEND="invariants=1 vfio-pci.ids=1234:1111" timeout 300 nice tools/units.sh "$(kname "$k")" wctest > "$work/x.log" 2>&1
    check "a gated display's VRAM write-combining (the WC alias) $k" "$work/x.log" '^wctest: ok \(VRAM'
    # the drivers as pxx built them (not built: failed, not run with what was left)
    if ((!pxx_drivers)); then
      echo "not built" > "$work/x.log"
      check "USB, usbhid built by pxx $k" "$work/x.log" 'usbtest: PASS'
      check "device gate, the library test built by pxx $k" "$work/x.log" 'vfiotest: PASS'
      check "USB storage, usbhid built by pxx $k" "$work/x.log" 'usbstoragetest: PASS'
      check "USB on UHCI, usbhid built by pxx $k" "$work/x.log" 'usbtest: PASS'
      check "USB network adapter, usbhid built by pxx $k" "$work/x.log" 'usbnettest: PASS'
      continue
    fi
    DRIVERS=build-pxx IOMMU=ir HUB=1 HOTPLUG=1 DRIVER_ARGS="-u 150" timeout 300 nice tools/usbtest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB, usbhid built by pxx $k" "$work/x.log" 'usbtest: PASS'
    DRIVERS=build-pxx IOMMU=1 LIB=1 timeout 300 nice tools/vfiotest.sh "$(kname "$k")" > "$work/x.log" 2>&1
    check "device gate, the library test built by pxx $k" "$work/x.log" 'vfiotest: PASS'
    DRIVERS=build-pxx DRIVER_ARGS="-u 150" timeout 300 nice tools/usbstoragetest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB storage, usbhid built by pxx $k" "$work/x.log" 'usbstoragetest: PASS'
    DRIVERS=build-pxx HC=uhci HOTPLUG=1 DRIVER_ARGS="-u 150" timeout 300 nice tools/usbtest.sh "$(kname "$k")" "$BB" > "$work/x.log" 2>&1
    check "USB on UHCI, usbhid built by pxx $k" "$work/x.log" 'usbtest: PASS'
    timeout 300 nice tools/usbnettest.sh "$(kname "$k")" "$BB" drivers/build-pxx/usbhid > "$work/x.log" 2>&1
    check "USB network adapter, usbhid built by pxx $k" "$work/x.log" 'usbnettest: PASS'
  done
}

[[ ${PXX_ALLOW_FULL_SUITE:-} == 1 ]] || { echo "regress: the full suite; PXX_ALLOW_FULL_SUITE=1 to run it"; exit 2; }
sections=("$@")
[[ ${#sections[@]} -gt 0 ]] || sections=(uapi model prove fuzz sysrq units suites disks alpine blk devices virtio1 vmms nvme profiles usb acpi)
build
for s in "${sections[@]}"; do echo "== $s"; "s_$s"; done
echo "regress: $pass ok, $fail failed"
[[ $fail == 0 ]]
