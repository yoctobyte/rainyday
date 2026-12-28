#!/usr/bin/env bash
# Rainyday userland USB check (ticket 0011): drivers/usbhid drives QEMU's xHCI
# through the device gate, with a USB keyboard and tablet on it; user/inputtest
# finds them in /dev/input and sees a key, motion and a click (sent through
# QMP). The driver is then killed (SIGKILL) and started again, and the same
# check runs once more; at the end SIGTERM stops it cleanly.
#   tools/usbtest.sh KERNEL.elf BUSYBOX [QEMU ARGS...]
# make -C drivers first. BUSYBOX needs kill and sleep.
#   IOMMU=1    q35 with an Intel IOMMU (the driver confined to its own memory);
#   IOMMU=ir   the same with interrupt remapping (its interrupts checked too)
#   ARCH=aarch64, riscv64: KERNEL.elf the port's Image on QEMU's virt, BUSYBOX a static one of its own, the driver in
#              drivers/build-ARCH (or DRIVERS=); IOMMU=1: SMMUv3 with an ITS, the RISC-V IOMMU; IOMMU=v2m (GICv2), imsic
#   HUB=1      the keyboard and tablet behind a hub
#   HOTPLUG=1  also unplug the tablet and plug a new one in, under the first driver
#   DRIVER_ARGS=...  more for usbhid (e.g. -u 150: as uid 150, under seccomp)
#   LINUX=VMLINUZ:MODULES  boot Linux instead (KERNEL.elf ignored), with the
#              modules of that kernel (lib/modules/VERSION); the xHCI is given
#              to vfio-pci, with an Intel IOMMU (type1), as on Rainyday
#   DRIVERS=build-pxx  the driver as pxx built it (make -C drivers PXX=...)
#   HC=uhci    UHCI instead (QEMU's piix3-usb-uhci: USB 1.1, full speed)
#   HC=ohci    OHCI instead (QEMU's pci-ohci: USB 1.1, full speed)
#   HC=companion  Intel's EHCI with a UHCI companion (ich9-usb-ehci1 and
#              ich9-usb-uhci1 on its ports 1-2): the EHCI hands the full
#              speed devices to the UHCI; two usbhid, one per controller
#   HC=ehci    an EHCI controller instead (QEMU's usb-ehci; the devices at
#              high speed: no HUB, QEMU's hub being full speed)
#   KEEP=1     keep the work directory (console log in it)
#   GATE=...   the kernel's command line (default vfio-pci.ids=1b36:000d; e.g. the
#              class form the live image uses, which gates every xHCI)
#   CMDLINE=...  more for it (e.g. invariants=20)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") bb=$2
shift 2
arch=${ARCH:-}
drv=$here/../drivers/${DRIVERS:-build${arch:+-$arch}}/usbhid
[[ -f $drv && -x $drv ]] || { echo "usbtest: no $drv (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-usb.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cc=(gcc -static); [[ -n $arch ]] && cc=("$here/arch-cc.sh")
"${cc[@]}" -O2 -Wall -o "$work/inputtest" "$here/../user/inputtest.c" || exit 1
extra=()
if [[ -n ${LINUX:-} ]]; then
  kernel=$(realpath "${LINUX%%:*}") mods=${LINUX#*:}
  mkdir -p "$work/mod"
  for m in virt/lib/irqbypass drivers/vfio/vfio drivers/vfio/vfio_iommu_type1 drivers/vfio/pci/vfio-pci-core \
           drivers/vfio/pci/vfio-pci drivers/input/misc/uinput drivers/input/evdev; do
    f=$(ls "$mods/kernel/$m".ko* | head -1)
    case $f in *.gz) gzip -dc "$f" ;; *.zst) zstd -dcq "$f" ;; *.xz) xz -dc "$f" ;; *) cat "$f" ;; esac > "$work/mod/${m##*/}.ko"
    extra+=("mod/${m##*/}.ko=$work/mod/${m##*/}.ko")
  done
  IOMMU=1
  GATE=${GATE:-console=ttyS0 intel_iommu=on quiet}
fi
cat > "$work/run.sh" <<'EOF'
#!/bin/ash
cd /
if [ -e /mod/vfio.ko ]; then            # Linux: its devices, modules, and the xHCI given to vfio-pci
  mkdir -p /dev /sys
  mount -t devtmpfs dev /dev
  exec </dev/console >/dev/console 2>&1
  mount -t proc proc /proc
  mount -t sysfs sys /sys
  for m in irqbypass vfio vfio_iommu_type1 vfio-pci-core vfio-pci uinput evdev; do insmod /mod/$m.ko; done
  echo 1b36 000d > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 8086 24cd > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 8086 7020 > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 106b 003f > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 8086 293a > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 8086 2934 > /sys/bus/pci/drivers/vfio-pci/new_id
  echo "usbtest: Linux $(uname -r), $(ls /dev/vfio | tr '\n' ' ')"
fi
/bin/usbhid -v DRIVER-ARGS &
D=$!
true # SECOND-DRIVER
/bin/inputtest usb
grep -E "^(Uid|Seccomp):" /proc/$D/status | sed "s/^/usbtest: driver /"
true # HOTPLUG-SLEEP
kill -9 $D $D2
wait $D $D2
echo "usbtest: driver killed"
/bin/usbhid -v DRIVER-ARGS &
D=$!
true # SECOND-DRIVER
/bin/inputtest usb
kill $D $D2
wait $D $D2
echo "usbtest: driver stopped ($?)"
echo USB-DONE
[ -e /mod/vfio.ko ] && poweroff -f
EOF
sed -i "s/DRIVER-ARGS/${DRIVER_ARGS:-}/" "$work/run.sh"
[[ -n ${HOTPLUG:-} ]] && sed -i 's/^true # HOTPLUG-SLEEP/sleep 5/' "$work/run.sh"
[[ ${HC:-} == companion ]] && sed -i "s|^true # SECOND-DRIVER|/bin/usbhid -v ${DRIVER_ARGS:-} \& D2=\$!|" "$work/run.sh"
${arch:+env BUSYBOX_RUN=qemu-$arch} "$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/inputtest=$work/inputtest" "bin/usbhid=$drv" "${extra[@]}" >/dev/null
hc=(-device qemu-xhci,id=hc)
[[ ${HC:-} == ehci ]] && hc=(-device usb-ehci,id=hc)
[[ ${HC:-} == uhci ]] && hc=(-device piix3-usb-uhci,id=hc)
[[ ${HC:-} == ohci ]] && hc=(-device pci-ohci,id=hc)
[[ ${HC:-} == companion ]] && hc=(-device ich9-usb-ehci1,id=hc -device ich9-usb-uhci1,masterbus=hc.0,firstport=0)
usb=(-device usb-kbd,bus=hc.0,id=ukbd -device usb-tablet,bus=hc.0,id=utab)
[[ -n ${HUB:-} ]] && usb=(-device usb-hub,bus=hc.0,port=1,id=uhub -device usb-kbd,bus=hc.0,port=1.1,id=ukbd
                          -device usb-tablet,bus=hc.0,port=1.2,id=utab)
machine=(-machine pc,i8042=off)        # (no PS/2 keyboard to take QMP's keys)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35,i8042=off -device intel-iommu,intremap=off)
[[ ${IOMMU:-} == ir ]] && machine=(-machine q35,i8042=off,kernel-irqchip=split -device intel-iommu,intremap=on)
# (Linux refuses type1 without interrupt remapping, so that a device cannot forge interrupts)
[[ -n ${LINUX:-} ]] && machine=(-machine q35,i8042=off,kernel-irqchip=split -device intel-iommu,intremap=on)
mem=512M; [[ -n ${LINUX:-} ]] && mem=1G     # (Linux unpacks the initramfs: room for it)
qemu=(qemu-system-x86_64 -enable-kvm -cpu host "${machine[@]}" -device isa-debug-exit,iobase=0xf4,iosize=0x04)
if [[ $arch == aarch64 ]]; then
  gic=3; [[ ${IOMMU:-} == v2m ]] && gic=2
  qemu=(qemu-system-aarch64 -machine "virt,gic-version=$gic${IOMMU:+,iommu=smmuv3}" -cpu cortex-a57 -smp 2)
elif [[ $arch == riscv64 ]]; then
  aia=; [[ ${IOMMU:-} == imsic ]] && aia=,aia=aplic-imsic
  qemu=(qemu-system-riscv64 -machine "virt$aia${IOMMU:+,iommu-sys=on}" -cpu rv64 -smp 2)
fi
timeout -k 5 "${TIMEOUT:-120}" nice "${qemu[@]}" -kernel "$kernel" -m "$mem" \
  -serial "file:$work/console" -display none -no-reboot \
  -qmp "unix:$work/qmp,server,nowait" -initrd "$work/root.cpio" \
  "${hc[@]}" "${usb[@]}" \
  -append "${GATE:-vfio-pci.ids=1b36:000d,8086:24cd,8086:7020,106b:003f,8086:293a,8086:2934} ${CMDLINE:-}" "$@" </dev/null >/dev/null 2>&1 &
python3 -I - "$work" <<'EOF'
import socket, sys, time, json, os
w = sys.argv[1]
def log():
    try: return open(w + '/console', 'rb').read()
    except FileNotFoundError: return b''
for _ in range(300):
    try:
        s = socket.socket(socket.AF_UNIX); s.connect(w + '/qmp'); break
    except OSError: time.sleep(0.1)
f = s.makefile('rw')
f.readline()
def cmd(c, **a):
    if b'USB-DONE' in log(): return {}
    f.write(json.dumps({'execute': c, 'arguments': a} if a else {'execute': c}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
cmd('qmp_capabilities')
def ev(*e): cmd('input-send-event', events=list(e))
for rnd in (1, 2):
    for _ in range(1500):
        if log().count(b'inputtest: ready') >= rnd or b'USB-DONE' in log(): break
        time.sleep(0.1)
    time.sleep(0.3)
    ev({'type': 'key', 'data': {'down': True, 'key': {'type': 'qcode', 'data': 'a'}}}); time.sleep(0.2)
    ev({'type': 'key', 'data': {'down': False, 'key': {'type': 'qcode', 'data': 'a'}}}); time.sleep(0.2)
    ev({'type': 'abs', 'data': {'axis': 'x', 'value': 10000}}, {'type': 'abs', 'data': {'axis': 'y', 'value': 20000}}); time.sleep(0.2)
    ev({'type': 'btn', 'data': {'down': True, 'button': 'left'}}); time.sleep(0.2)
    ev({'type': 'btn', 'data': {'down': False, 'button': 'left'}}); time.sleep(0.2)
    if rnd == 1 and os.environ.get('HOTPLUG'):
        time.sleep(1); cmd('device_del', id='utab'); time.sleep(1.5)
        more = {'port': '1.3'} if os.environ.get('HUB') else {}
        cmd('device_add', driver='usb-tablet', bus='hc.0', id='utab2', **more); time.sleep(1.5)
for _ in range(200):
    if b'USB-DONE' in log(): break
    time.sleep(0.1)
cmd('quit')
EOF
wait
grep -aE 'usbhid|usbtest|inputtest|vfio|panic|trap|FAIL|USB-DONE' "$work/console" | grep -avE 'field page|ep [0-9]+:'
ok=$(grep -ac 'inputtest: ok' "$work/console")
gone=$(grep -ac 'usbhid: port [0-9]*: gone' "$work/console")
want_gone=2; [[ -n ${HOTPLUG:-} ]] && want_gone=3
if [[ $ok == 2 ]] && grep -aq 'driver stopped (0)' "$work/console" && [[ $gone -ge $want_gone ]]; then
  echo "usbtest: PASS"
else
  echo "usbtest: FAIL (inputtest ok $ok/2, devices removed $gone/$want_gone)"; exit 1
fi
