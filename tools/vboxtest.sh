#!/bin/bash
# The live ISO in VirtualBox: boot it (UEFI), install to the VM's disk,
# then boot the disk by UEFI and by BIOS, logging in on the serial line
# and checking the root, the drivers and the network.
#   tools/vboxtest.sh LIVE.iso [sata|nvme]
# sata: an AHCI disk (sda); nvme: an NVMe one (nvme0n1; VirtualBox's BIOS
# cannot boot from NVMe, so its BIOS boot is expected to fail). The NIC is
# the Intel PRO/1000 MT Desktop (e1000) VirtualBox gives new machines.
# The VM (rainyday-test-BUS) and its files live in VBOX_DIR (default
# ~/vbox-rainyday) and are made afresh each run: a VM of that name is deleted
# first, and a running one is left alone (the run stops). Headless:
# nothing appears on the desktop.
set -u
here=$(cd "$(dirname "$0")" && pwd)
iso=$(realpath "$1") bus=${2:-sata}
W=${VBOX_DIR:-$HOME/vbox-rainyday}; V=rainyday-test-$bus
mkdir -p "$W"
if VBoxManage list runningvms | grep -q "^\"$V\" "; then
  echo "vboxtest: $V is running; not touching it"; exit 1
fi
VBoxManage unregistervm $V --delete >/dev/null 2>&1
VBoxManage closemedium disk "$W/$V.vdi" --delete >/dev/null 2>&1
VBoxManage createvm --name $V --ostype Linux_64 --basefolder "$W" --register >/dev/null
VBoxManage modifyvm $V --memory 1024 --cpus 2 --firmware efi --nic1 nat --nictype1 82540EM \
  --uart1 0x3F8 4 --uartmode1 server "$W/$V.sock" --audio-enabled off --graphicscontroller vmsvga
VBoxManage createmedium disk --filename "$W/$V.vdi" --size 2048 >/dev/null
VBoxManage storagectl $V --name SATA --add sata --controller IntelAhci --portcount 2
if [ "$bus" = nvme ]; then
  VBoxManage storagectl $V --name NVMe --add pcie --controller NVMe --portcount 1
  VBoxManage storageattach $V --storagectl NVMe --port 0 --type hdd --medium "$W/$V.vdi"
  dev=nvme0n1
else
  VBoxManage storageattach $V --storagectl SATA --port 0 --type hdd --medium "$W/$V.vdi"
  dev=sda
fi
VBoxManage storageattach $V --storagectl SATA --port 1 --type dvddrive --medium "$iso"
off() { VBoxManage showvminfo $V --machinereadable 2>/dev/null | grep -q 'VMState="poweroff"'; }
run() {   # NAME SECONDS STEPS...
  local name=$1 secs=$2; shift 2
  VBoxManage startvm $V --type headless >/dev/null
  python3 "$here/serdrive.py" "$W/$V.sock" "$secs" "$@" > "$W/$V-$name.log" 2>&1
  for _ in $(seq 60); do off && break; sleep 1; done
  VBoxManage controlvm $V poweroff >/dev/null 2>&1
  for _ in $(seq 20); do off && break; sleep 1; done
}
run install 400 "rainyday-live:~#" \
  "RAINYDAY_INSTALL_YES=yes RAINYDAY_INSTALL_PASSWORD=keep rainyday-install $dev; echo INSTALL-RC=\$?\r" \
  "INSTALL-RC=" "poweroff\r"
echo "install: $(tr -d '\033' < "$W/$V-install.log" | grep -aoE 'INSTALL-RC=[0-9]+|== done[^.]*' | tr '\n' ' ')"
VBoxManage storageattach $V --storagectl SATA --port 1 --type dvddrive --medium emptydrive
for fw in efi bios; do
  VBoxManage modifyvm $V --firmware $fw
  run boot-$fw 200 "login:" "root\r" "rainyday:~#" \
    "uname -sr; mount | grep ' / '; dmesg | grep -E 'ahci|nvme|e1000'; wget -qO- http://dl-cdn.alpinelinux.org/alpine/ | grep -c href; echo BOOTED-\$((6*7)); poweroff\r"
  echo "boot $fw: $(tr -d '\033\r' < "$W/$V-boot-$fw.log" | grep -aE '^Linux|on / type|^[0-9]+$|BOOTED-42|timed out|panic' | tr '\n' ' ')"
done
