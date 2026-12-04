#!/usr/bin/env bash
# Rainyday's set before a commit (about 40 minutes on a busy host; the full
# one is tools/regress.sh, for the end of a batch). Both kernels, as built
# (kernel/build/{gcc,pxx}); one VM at a time (the tests take $LOCK).
#   tools/precommit.sh            each line "NAME: ... PASS/ok" or FAIL; PRE-DONE last
#   BB=...    busybox (default $RAINYDAY_PAYLOAD/busybox-pxx2829)
#   PXX=...   for make test (default ~/pxx-frozen/latest/compiler/pascal26)
#   LOCK=...  the VM lock (default ${TMPDIR:-/tmp}/rainyday-vm.lock)
# The rumpnic lines need drivers/build/rumpnic (make -C drivers RUMP=...).
set -uo pipefail
cd "$(dirname "$0")/.."
BB=${BB:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx2829}
PXX=${PXX:-$HOME/pxx-frozen/latest/compiler/pascal26}
LOCK=${LOCK:-${TMPDIR:-/tmp}/rainyday-vm.lock}
vm() { flock "$LOCK" nice "$@"; }
for k in gcc pxx; do
  K=kernel/build/$k/rainyday.elf
  echo "== units $k"; QEMU_EXTRA="-smp 4" vm tools/units.sh $K 2>&1 | grep -aE "FAIL|panic|units:"
  echo "== speed $k"; APPEND="" vm tools/units.sh $K speedtest 2>&1 | grep -aE "speedtest: (ok|FAIL)"
  for m in "" 1 ir; do echo -n "vfio $k ${m:-none}: "; IOMMU=$m vm tools/vfiotest.sh $K 2>&1 | grep -a "vfiotest: \(PASS\|FAIL\)" | tail -1; done
  echo -n "vga gate $k: "; vm tools/vgagatetest.sh $K 2>&1 | grep -a "vgagatetest: \(PASS\|FAIL\)" | tail -1
  echo -n "vga gate none $k: "; NONE=1 vm tools/vgagatetest.sh $K 2>&1 | grep -a "vgagatetest: \(PASS\|FAIL\)" | tail -1
  echo -n "gate giveback $k: "; GIVEBACK=1 IOMMU=1 vm tools/vgagatetest.sh $K 2>&1 | grep -a "vgagatetest: \(PASS\|FAIL\)" | tail -1
  echo -n "vfio lib $k: "; LIB=1 vm tools/vfiotest.sh $K 2>&1 | grep -a "PASS\|FAIL" | tail -1
  echo -n "intx $k: "; IOMMU=ir ARGS=intx vm tools/vfiotest.sh $K 2>&1 | grep -a "vfiotest: \(PASS\|FAIL\)" | tail -1
  echo "== gated display $k"; QEMU_EXTRA="-device bochs-display" APPEND="invariants=1 vfio-pci.ids=1234:1111" vm tools/units.sh $K wctest 2>&1 | grep -aE "FAIL|panic|units:"
  if [[ -x drivers/gpu/build/drmhost ]]; then   # (Linux's bochs served by a process; needs ~/gpu-ref to build)
    echo -n "drm $k: "; vm tools/drmtest.sh $K "${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx2829}" 2>&1 | grep -a "drmtest: \(PASS\|FAIL\)" | tail -1
    if [[ -x drivers/gpu/build/drmhost-virtio ]]; then   # (Linux's virtio-gpu on Linux's virtio core, through VT-d)
      echo -n "drm virtio $k: "; GPU=virtio IOMMU=1 vm tools/drmtest.sh $K "${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx2829}" 2>&1 | grep -a "drmtest: \(PASS\|FAIL\)" | tail -1
    fi
    if [[ -x ${GFXROOT:-$HOME/.cache/rainyday-gfx/root}/usr/bin/weston ]]; then   # (tools/gfxroot.sh)
      echo -n "weston $k: "; vm tools/westontest.sh $K 2>&1 | grep -a "westontest: \(ok\|FAIL\)" | tail -1
      [[ -x drivers/gpu/build/drmhost-virtio ]] && { echo -n "weston virtio $k: "; GPU=virtio IOMMU=1 vm tools/westontest.sh $K 2>&1 | grep -a "westontest: \(ok\|FAIL\)" | tail -1; }
    fi
    echo -n "gpud $k: "; vm tools/gpudtest.sh $K "${BUSYBOX:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx2829}" 2>&1 | grep -a "gpudtest: \(PASS\|FAIL\)" | tail -1
  fi
  if [[ -x drivers/build/rumpnic ]]; then
    for v in e1000:-:-:- igb:-:150:- pcnet:-:-:- e1000:1:150:- pcnet:1:150:bind rtl8139:-:150:bind; do
      IFS=: read -r nic io u bind <<< "$v"
      echo -n "rumpnic $k $v: "
      ( export NIC=$nic; [[ $io == 1 ]] && export IOMMU=1; [[ $u != - ]] && export DRIVER_ARGS="-u $u"; [[ $bind == bind ]] && export BIND=1
        vm tools/rumpnictest.sh $K "$BB" 2>&1 | grep -a "rumpnictest: \(PASS\|FAIL\)" | tail -1 )
    done
  fi
  if [[ -x ${SDROOT:-$HOME/.cache/rainyday-systemd/x/root.x86_64}/usr/lib/systemd/systemd ]]; then   # (Arch's bootstrap root, unpacked)
    echo -n "systemd $k: "; vm tools/systemdtest.sh $K 2>&1 | grep -a "systemdtest: \(PASS\|FAIL\)" | tail -1
  fi
  echo -n "smash $k: "; vm tools/smashtest.sh $K 2>&1 | grep -a "smashtest: \(PASS\|FAIL\)" | tail -1
  for hc in "" uhci ohci companion; do echo -n "usb $k ${hc:-xhci}: "; HC=$hc vm tools/usbtest.sh $K "$BB" 2>&1 | grep -a "usbtest: \(PASS\|FAIL\)" | tail -1; done
done
echo "== make test"; (cd kernel && vm make test test-sh TOOLCHAIN=gcc 2>&1 | grep -a "PASS\|FAIL"; vm make test test-sh PXX="$PXX" 2>&1 | grep -a "PASS\|FAIL")
echo "== esp32"; vm tools/esp32-hello.sh 2>&1 | grep -ac "hello from a program"
echo "== alpine"; vm tools/alpineboot.sh kernel/build/gcc/rainyday.elf 2>&1 | grep -ac DONE-42
echo PRE-DONE
