#!/usr/bin/env bash
# Hibernation (S4, ticket 0067): the machine's state to a disk, off, and
# back. The first boot leaves a mark in tmpfs, starts a counter in the
# background and writes "disk" to /sys/power/state: the image goes to the
# resume disk (resume=/dev/vda) and the machine powers off. The second
# boot, the same kernel and command line, takes the image back before
# /init would start: the write returns there, the mark is there, the
# counter goes on, a new process runs; /init never starts a second time.
# A third boot finds no image (it is used once) and starts afresh.
#   tools/s4test.sh KERNEL.elf BUSYBOX    (MACHINE=pc|q35, SMP=n, MEM=MiB;
#   IOMMU=1: q35 with VT-d and interrupt remapping, on in both kernels;
#   GATE=1: an NVMe controller kept for the device gate, its driver in user
#   space (user/gatepm run): told SUSPEND before the image, it shuts its
#   controller down; after the image is back, RESUME (slept): set up again,
#   block 0 read; DAMAGE=1: a byte of the image flipped after the first
#   boot: the second finds it damaged, says so and starts afresh;
#   SWAP=1: the resume disk is a swap area (mkswap), in use: a process in a
#   16 MiB cgroup has 48 MiB, most of it out (some on the disk); the image
#   goes to the area's free slots, the swap header says so; after it the
#   process's pages are as written, the area still in use, its signature
#   back (swapoff and swapon again); the third boot's swapon takes it;
#   SWAP=2: the same, but a boot without resume= comes between: its swapon
#   drops the image, so the boot with resume= after it starts afresh;
#   SWAP=3: as SWAP=1, the swap area a file on the resume disk's ext2
#   (resume=/dev/vda resume_offset=its header's page, as Linux);
#   SWAP=4: that swap file, but resume_offset= one page off, then left
#   out: both refused, the mounted ext2 not written over (e2fsck clean);
#   FULL=1: a resume disk of 1 MiB, too small: refused half way, with the
#   other CPUs off and the devices quiet: all goes on as before;
#   TLS32=1: (x86-64) a program on the last CPU busy with a segment of its own
#   (%gs, as NOT's 32-bit code has) all the while: it goes on;
#   DEVS=pci, mmio or (s390x) ccw: a virtio network card and a keyboard too (mmio: they and
#   the disks over virtio-mmio): a ping answered and keys read before and after,
#   and a key held as it goes to sleep not down after;
#   KVM=1: (aarch64, MACHINE=virt,virtualization=on,gic-version=3) a guest of /dev/kvm run before and after;
#   TWICE=1: once back, it goes a second time, and the third boot brings it back;
#   ARCH=i686: as x86-64 (KERNEL its rainyday.elf); ARCH=armv6: on a raspi0, its SD card for both disks; ARCH=mips, s390x: that file too, on a Malta, on s390-ccw-virtio;
#   ARCH=aarch64, armv7, riscv64, riscv32, loongarch64: KERNEL is its Image, on QEMU's virt (MACHINE=virt,gic-version=3
#   or 2, virt,aia=aplic-imsic; CPU=cortex-a57; ARCH=ppc64le: on pseries), its busybox and programs as units.sh's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: s4test.sh KERNEL BUSYBOX}
arch=${ARCH:-x86_64}
payload=${RAINYDAY_ARCHES:-/scratch/rainyday}/$arch
bb=${2:-$payload/busybox}; libs=()
[[ $arch == x86_64 && -z ${2:-} ]] && bb=${BUSYBOX:-/usr/bin/busybox}
if [[ $arch == mips ]]; then            # (OpenWrt's busybox, with its libc; QEMU for it unpacked there, if it is not installed)
  bb=${2:-$payload/root/bin/busybox}; export BUSYBOX_LIST=$payload/applets MEM=${MEM:-256}
  libs=("lib/ld-musl-mips-sf.so.1=$payload/root/lib/libc.so" "lib/libgcc_s.so.1=$payload/root/lib/libgcc_s.so.1")
  if [[ -x $payload/qemu/usr/bin/qemu-system-mips ]]; then
    export QEMU_MODULE_DIR=$payload/qemu/usr/lib/x86_64-linux-gnu/qemu; PATH=$payload/qemu/usr/bin:$PATH; QEMU_EXTRA="-L /usr/share/qemu ${QEMU_EXTRA:-}"
  fi
fi
cc() { if [[ $arch == x86_64 ]]; then gcc -O2 -static "$@"; else ARCH=$arch "$here/arch-cc.sh" -O2 -w "$@"; fi; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-s4.XXXXXX") || exit 1
trap '[[ ${KEEP:-} == 1 ]] || rm -r -f "$work"' EXIT
truncate -s "$([[ -n ${FULL:-} ]] && echo 1M || echo 256M)" "$work/resume.img"
rdev=vda ddev=vdb; [[ $arch == armv6 ]] && rdev=mmcblk0p1 ddev=mmcblk0p2         # (a Raspberry Pi: its SD card)
mkdir "$work/fs"; head -c 300000 /dev/urandom > "$work/fs/data"; sum=$(md5sum < "$work/fs/data" | cut -c1-32)
truncate -s 16M "$work/data.img"; mke2fs -q -t ext2 -d "$work/fs" "$work/data.img"
printf '#include <sys/reboot.h>\n#include <unistd.h>\nint main(void) { sync(); return reboot(RB_POWER_OFF); }\n' > "$work/off.c"
cc -o "$work/poweroff" "$work/off.c" || exit 1
cat > "$work/oncpu.c" <<'EOC'
/* oncpu N: 0 if CPU N runs this process when asked, and shares its time
   between two that never let go of it (its timer ticks) */
#define _GNU_SOURCE
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    cpu_set_t s;
    int n = argc > 1 ? atoi(argv[1]) : 0, bad;
    volatile unsigned long *c = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CPU_ZERO(&s);
    CPU_SET(n, &s);
    pid_t p[2];
    for (int i = 0; i < 2; i++)
        if (!(p[i] = fork())) {
            if (sched_setaffinity(0, sizeof s, &s) || sched_getcpu() != n)
                _exit(1);
            for (;;)
                c[i]++;
        }
    struct timespec t = { 1, 500000000 };
    nanosleep(&t, 0);
    bad = !c[0] || !c[1];
    if (bad)
        printf("s4: CPU %d: two busy programs got to %lu and %lu\n", n, c[0], c[1]);
    kill(p[0], 9), kill(p[1], 9);
    while (wait(0) > 0)
        ;
    return bad;
}
EOC
cc -o "$work/oncpu" "$work/oncpu.c" || exit 1
extra=("bin/oncpu=$work/oncpu" "${libs[@]}"); gate=()
if [[ -n ${TLS32:-} ]]; then
  cat > "$work/tls32.c" <<'EOC'
/* tls32 N: on CPU N, a descriptor of its own (set_thread_area, as a 32-bit
   program's thread data and NOT's 32-bit code) in %gs: is it still there,
   can it be loaded again, does it lead to its data; now and then the count
   written to /tmp/tls32 */
#define _GNU_SOURCE
#include <asm/ldt.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    cpu_set_t s;
    CPU_ZERO(&s);
    CPU_SET(argc > 1 ? atoi(argv[1]) : 1, &s);
    sched_setaffinity(0, sizeof s, &s);
    unsigned *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    *p = 0x5AFE;
    struct user_desc d = { .entry_number = -1, .base_addr = (unsigned)(unsigned long)p, .limit = 0xFFFFF, .seg_32bit = 1,
                           .limit_in_pages = 1, .useable = 1 };
    if (syscall(SYS_set_thread_area, &d))
        return perror("set_thread_area"), 1;
    unsigned sel = d.entry_number << 3 | 3, now, got;
    __asm__ volatile ("movl %0, %%gs" : : "r"(sel));
    for (unsigned long n = 1; ; n++) {
        for (int i = 0; i < 10000000; i++) {
            __asm__ volatile ("movl %%gs, %0\n\tmovl %2, %%gs\n\tmovl %%gs:0, %1" : "=&r"(now), "=&r"(got) : "r"(sel));
            if (now != sel || got != 0x5AFE)
                return printf("s4: FAIL %%gs is %#x (not %#x), its data %#x\n", now, sel, got), 1;
        }
        char b[24];
        int k = snprintf(b, sizeof b, "%lu\n", n), f = open("/tmp/tls32", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        write(f, b, k);
        close(f);
    }
}
EOC
  cc -o "$work/tls32" "$work/tls32.c" || exit 1
  extra+=("bin/tls32=$work/tls32")
fi
if [[ -n ${DEVS:-} ]]; then
  cat > "$work/keydown.c" <<'EOC'
/* keydown CODE: 0 if some /dev/input/eventN has that key down now */
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    int code = argc > 1 ? atoi(argv[1]) : 0;
    for (int i = 0; i < 16; i++) {
        char n[32];
        unsigned long k[KEY_MAX / (8 * sizeof(long)) + 1] = { 0 };
        snprintf(n, sizeof n, "/dev/input/event%d", i);
        int f = open(n, O_RDONLY);
        if (f >= 0 && ioctl(f, EVIOCGKEY(sizeof k), k) >= 0 && k[code / (8 * sizeof(long))] >> code % (8 * sizeof(long)) & 1)
            return 0;
        close(f);
    }
    return 1;
}
EOC
  cc -o "$work/keydown" "$work/keydown.c" || exit 1
  extra+=("bin/keydown=$work/keydown")
fi
offset=
if [[ ${SWAP:-} == [34] ]]; then           # (an ext2 with a swap file: 160 MiB of 'Z's, no holes; its header written here)
  mkdir "$work/swf" && head -c $((160 << 20)) /dev/zero | tr '\0' Z > "$work/swf/swapfile" &&
    PATH=$PATH:/sbin:/usr/sbin mke2fs -q -F -t ext2 -b 4096 -d "$work/swf" "$work/resume.img" 256M || exit 1
  offset=$(PATH=$PATH:/sbin:/usr/sbin debugfs -R "bmap /swapfile 0" "$work/resume.img" 2>/dev/null | tail -1)
  [[ $offset =~ ^[0-9]+$ ]] || { echo "s4test: no block for the swap file ($offset)"; exit 1; }
  python3 -I - "$work/resume.img" "$offset" $((160 << 8)) <<'EOP'
import struct, sys
f = open(sys.argv[1], 'r+b'); at = int(sys.argv[2]) * 4096; pages = int(sys.argv[3])
h = bytearray(4096); h[1024:1032] = struct.pack('<II', 1, pages - 1); h[4086:4096] = b'SWAPSPACE2'
f.seek(at); f.write(h)
EOP
  printf '/sw/swapfile' > "$work/swapmode"
elif [[ -n ${SWAP:-} ]]; then
  # (mkswap's header, for a big-endian CPU too)
  python3 -I - "$work/resume.img" "$([[ $arch == mips || $arch == s390x ]] && echo '>' || echo '<')" <<'EOP' || exit 1
import os, struct, sys
f = open(sys.argv[1], 'r+b'); pages = os.path.getsize(sys.argv[1]) // 4096
h = bytearray(4096); h[1024:1032] = struct.pack(sys.argv[2] + 'II', 1, pages - 1); h[4086:4096] = b'SWAPSPACE2'
f.write(h)
EOP
fi
if [[ -n ${SWAP:-} ]]; then
  cat > "$work/swapctl.c" <<'EOC'
/* swapctl on|off DEV; swapctl hog: 48 MiB in cgroup /sys/fs/cgroup/h, then
   (once /tmp/check is there) its pages looked at */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/swap.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "on"))
        return swapon(argv[2], 0) ? (perror("swapon"), 1) : 0;
    if (argc > 2 && !strcmp(argv[1], "off"))
        return swapoff(argv[2]) ? (perror("swapoff"), 1) : 0;
    FILE *f = fopen("/sys/fs/cgroup/h/cgroup.procs", "w");
    if (!f || fprintf(f, "%d\n", getpid()) < 0 || fclose(f))
        return 2;
    size_t n = 48 << 20;
    unsigned *m = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (size_t i = 0; i < n / 4; i++)
        m[i] = (unsigned)(i * 2654435761u) >> ((i >> 10) & 7);   /* (some compresses, some not) */
    f = fopen("/tmp/hog.ready", "w");
    fclose(f);
    while (access("/tmp/check", F_OK))
        sleep(1);
    size_t bad = 0;
    for (size_t i = 0; i < n / 4; i++)
        bad += m[i] != (unsigned)(i * 2654435761u) >> ((i >> 10) & 7);
    printf(bad ? "s4: FAIL the swapped process's pages: %zu wrong\n" : "s4: the swapped process's pages as written\n", bad);
    return 0;
}
EOC
  cc -o "$work/swapctl" "$work/swapctl.c" || exit 1
  extra+=("bin/swapctl=$work/swapctl")
  [[ -e $work/swapmode ]] && extra+=("swapmode=$work/swapmode")
fi
if [[ -n ${GATE:-} ]]; then
  cc -I"$here/../include/uapi" -o "$work/gatepm" "$here/../user/gatepm.c" || exit 1
  extra+=("bin/gatepm=$work/gatepm")
  truncate -s 1M "$work/gate.img"; printf 'RAINYDAY-GATE-PM' | dd of="$work/gate.img" conv=notrunc 2>/dev/null
  gate=(-drive "file=$work/gate.img,format=raw,if=none,id=gate" -device nvme,serial=gate,drive=gate)
fi
if [[ -n ${KVM:-} ]]; then
  cc -static -pthread -o "$work/kvmrun" "$here/../user/kvmarmtest.c" || exit 1
  extra+=("bin/kvmrun=$work/kvmrun")
fi
cat > "$work/run.sh" <<'EOS'
#!/bin/ash
mount -t proc proc /proc 2>/dev/null
mkdir -p /sys /tmp; mount -t sysfs sysfs /sys
echo "s4: start"
if [ -x /bin/gatepm ]; then
  /bin/gatepm run & gate=$!
  i=0; while [ ! -e /tmp/gatepm.ready ] && [ $i -lt 20 ]; do sleep 1; i=$((i + 1)); done
  [ -e /tmp/gatepm.ready ] || echo "s4: FAIL gatepm not ready"
fi
echo "s4: states $(cat /sys/power/state), resume $(cat /sys/power/resume)"
echo "made before" > /tmp/mark
sw=/dev/vda
if [ -s /swapmode ]; then sw=$(cat /swapmode); mkdir -p /sw; mount -t ext2 /dev/vda /sw; fi
if [ -x /bin/swapctl ]; then
  /bin/swapctl on $sw && echo "s4: swap on"
  echo 1 > /sys/module/zswap/parameters/max_pool_percent
  mkdir -p /sys/fs/cgroup; mount -t cgroup2 none /sys/fs/cgroup
  echo +memory > /sys/fs/cgroup/cgroup.subtree_control; mkdir /sys/fs/cgroup/h
  echo 16M > /sys/fs/cgroup/h/memory.max
  /bin/swapctl hog & hog=$!
  i=0; while [ ! -e /tmp/hog.ready ] && [ $i -lt 60 ]; do sleep 1; i=$((i + 1)); done
  echo "s4: swap before: $(grep $sw /proc/swaps | tr -s ' \t' ' '), written to it $(grep zswpwb /proc/vmstat)"
fi
mkdir -p /mnt; mount -t ext2 /dev/vdb /mnt
( i=0; while true; do i=$((i+1)); echo $i > /tmp/count.new; mv /tmp/count.new /tmp/count; sleep 1; done ) &
[ -x /bin/tls32 ] && { /bin/tls32 $(($(grep -c ^processor /proc/cpuinfo) - 1)) & tls=$!; }
devs() {        # (keys are pressed all the time, outside)
  local k=$(wc -c < /tmp/keys) i=0
  ping -c 1 -W 10 10.0.2.2 > /dev/null 2>&1 && echo "s4: $1: the network answers" || echo "s4: FAIL $1: no answer from the network"
  while [ "$(wc -c < /tmp/keys)" -le "$k" ] && [ $i -lt 20 ]; do sleep 1; i=$((i + 1)); done
  [ "$(wc -c < /tmp/keys)" -gt "$k" ] && echo "s4: $1: keys come" || echo "s4: FAIL $1: no keys"
}
if grep -q s4devs /proc/cmdline; then
  ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up
  for e in /dev/input/event*; do grep -q -i virtio "/sys/class/input/${e##*/}/device/name" && cat $e >> /tmp/keys & done
  sleep 1; devs before
  /bin/keydown 48 && echo "s4: a key is held" || echo "s4: no key is held"
fi
[ -x /bin/kvmrun ] && echo "s4: a guest before: $(/bin/kvmrun)"
sleep 2
a=$(cat /tmp/count)
if echo disk > /sys/power/state; then
  sleep 2
  b=$(cat /tmp/count)
  echo 3 > /proc/sys/vm/drop_caches 2>/dev/null
  echo "s4: the disk after: $(md5sum < /mnt/data | cut -c1-32)"
  echo "s4: date $(date +%s)"
  echo "s4: back, mark '$(cat /tmp/mark)', counter $a then $b, $(echo new process)"
  [ "$b" -gt "$a" ] && echo "s4: the counter went on"
  n=$(grep -c ^processor /proc/cpuinfo); i=0; ok=0
  while [ $i -lt $n ]; do /bin/oncpu $i && ok=$((ok + 1)); i=$((i + 1)); done
  echo "s4: $ok of $n CPUs run programs"; [ $ok = $n ] || echo "s4: FAIL a CPU does not"
  if grep -q s4devs /proc/cmdline; then
    /bin/keydown 48 && echo "s4: FAIL the key held before still counts as down"
    devs after
  fi
  [ -x /bin/kvmrun ] && echo "s4: a guest after: $(/bin/kvmrun)"
  if [ -x /bin/tls32 ]; then
    i=$(cat /tmp/tls32); sleep 3
    if kill -0 $tls && [ "$(cat /tmp/tls32)" -gt "$i" ]; then echo "s4: the segment is still there"; else echo "s4: FAIL the program with a segment: $i, $(cat /tmp/tls32)"; fi
  fi
  if grep -q s4twice /proc/cmdline; then
    s=$(date +%s); up=$(cut -d. -f1 /proc/uptime)
    echo disk > /sys/power/state || echo "s4: FAIL the second time"
    a=$(cat /tmp/count); sleep 2; echo 3 > /proc/sys/vm/drop_caches
    echo "s4: back again, mark '$(cat /tmp/mark)', $(md5sum < /mnt/data | cut -c1-32), date $(($(date +%s) - s)) s on, uptime $(($(cut -d. -f1 /proc/uptime) - up))"
    [ "$(cat /tmp/count)" -gt $a ] || echo "s4: FAIL the counter stands"
  fi
  if [ -x /bin/swapctl ]; then
    echo "s4: swap after: $(grep $sw /proc/swaps | tr -s ' \t' ' ')"
    touch /tmp/check; wait $hog
    /bin/swapctl off $sw && /bin/swapctl on $sw && echo "s4: its signature back (swapoff, swapon)"
  fi
  if [ -x /bin/gatepm ]; then
    i=0; while [ "$(cat /tmp/gatepm.resumed 2>/dev/null)" != 1 ] && [ $i -lt 20 ]; do sleep 1; i=$((i + 1)); done
    if [ "$(cat /tmp/gatepm.resumed 2>/dev/null)" = 1 ] && kill -0 $gate 2>/dev/null; then echo "s4: the gated driver set its device up again"
    else echo "s4: FAIL the gated device's driver: resumed [$(cat /tmp/gatepm.resumed 2>/dev/null)]"; fi
  fi
elif grep -q s4full /proc/cmdline; then
  b=$(cat /tmp/count); sleep 2; [ "$(cat /tmp/count)" -gt $b ] && echo "s4: the counter goes on"
  echo 3 > /proc/sys/vm/drop_caches; echo "s4: the disk after: $(md5sum < /mnt/data | cut -c1-32)"
  n=$(grep -c ^processor /proc/cpuinfo); i=0; ok=0
  while [ $i -lt $n ]; do /bin/oncpu $i && ok=$((ok + 1)); i=$((i + 1)); done
  echo "s4: $ok of $n CPUs run programs"; [ $ok = $n ] && echo "s4: refused, and all goes on"
else
  echo "s4: FAIL the write to /sys/power/state failed"
fi
echo S4-DONE
/bin/off
EOS
[[ $arch == x86_64 ]] || export BUSYBOX_RUN=qemu-${arch/armv[67]/arm}
[[ $arch == i686 ]] && export BUSYBOX_RUN=env       # (this PC runs it)
sed -i "s|/dev/vda|/dev/$rdev|g; s|/dev/vdb|/dev/$ddev|g" "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/off=$work/poweroff" "${extra[@]}" >/dev/null || { echo "s4test: no initramfs (busybox: $bb)"; exit 1; }
machine=(-enable-kvm -machine "${MACHINE:-pc}")
case $arch in aarch64) machine=(-machine "${MACHINE:-virt,gic-version=3}" -cpu "${CPU:-cortex-a57}") ;;
  riscv64) machine=(-machine "${MACHINE:-virt}" -cpu "${CPU:-rv64}") ;;
  armv7) machine=(-machine "${MACHINE:-virt}" -cpu "${CPU:-cortex-a15}") ;;
  riscv32) machine=(-machine "${MACHINE:-virt}" -cpu "${CPU:-rv32}") ;;
  mips) machine=(-machine "${MACHINE:-malta}" -cpu "${CPU:-24Kf}") ;;
  armv6) machine=(-machine "${MACHINE:-raspi0}" -dtb "$payload/dtb/bcm2708-rpi-zero.dtb") ;;
  s390x) machine=(-machine "${MACHINE:-s390-ccw-virtio}" -cpu "${CPU:-qemu}") ;;
  loongarch64) machine=(-machine "${MACHINE:-virt}" -cpu "${CPU:-la464}") ;;
  ppc64le) machine=(-machine "${MACHINE:-pseries,cap-cfpc=broken,cap-sbbc=broken,cap-ibs=broken,cap-ccf-assist=off}" -cpu "${CPU:-power9}") ;; esac
qemu_arch=${arch/i686/i386}; qemu_arch=${qemu_arch%le}; qemu_arch=${qemu_arch/armv[67]/arm}
soft=0; [[ $arch == riscv* ]] && soft=33          # (its machine_halt ends by QEMU's test device)
[[ -n ${IOMMU:-} ]] && machine=(-enable-kvm -machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
drives=(-drive "file=$work/resume.img,format=raw,if=virtio" -drive "file=$work/data.img,format=raw,if=virtio")
if [[ $arch == armv6 ]]; then            # (partition 1 the resume disk, 2 the data disk; a card's size is a power of 2)
  truncate -s 512M "$work/sd.img"
  printf 'label: dos\nstart=2048,size=%d,type=82\nstart=591872,size=32768,type=83\n' $(($(stat -c %s "$work/resume.img") / 512)) |
    PATH=$PATH:/sbin:/usr/sbin sfdisk -q "$work/sd.img" || exit 1
  dd if="$work/resume.img" of="$work/sd.img" bs=1M seek=1 conv=notrunc,sparse status=none
  dd if="$work/data.img" of="$work/sd.img" bs=1M seek=289 conv=notrunc,sparse status=none
  # (QEMU 10.2.1's raspi0 now and then sleeps through its own timers and the
  # power off, until something asks it: keys does, every second)
  drives=(-drive "file=$work/sd.img,format=raw,if=sd" -qmp stdio)
fi
if [[ -n ${DEVS:-} ]]; then
  kind=pci; [[ $arch == s390x ]] && kind=ccw
  if [[ $DEVS == mmio ]]; then
    kind=device
    # (QEMU fills the slots from the last on; aarch64's tree has them in order, riscv64's the other way)
    resume=(-drive "file=$work/resume.img,format=raw,if=none,id=resume" -device virtio-blk-device,drive=resume)
    data=(-drive "file=$work/data.img,format=raw,if=none,id=data" -device virtio-blk-device,drive=data)
    drives=(-global virtio-mmio.force-legacy=false)
    if [[ $arch == riscv* ]]; then drives+=("${resume[@]}" "${data[@]}"); else drives+=("${data[@]}" "${resume[@]}"); fi
  fi
  drives+=(-netdev user,id=net -device "virtio-net-$kind,netdev=net" -device "virtio-keyboard-$kind" -qmp stdio)
fi
keys() {        # (a pressed every second; in the first boot b too, and never let go)
  if [[ $arch == armv6 ]]; then
    echo '{"execute":"qmp_capabilities"}'
    while sleep 1; do echo '{"execute":"query-status"}'; done
  fi
  [[ -z ${DEVS:-} ]] && return
  ev() { echo '{"execute":"input-send-event","arguments":{"events":[{"type":"key","data":{"down":'"$2"',"key":{"type":"qcode","data":"'"$1"'"}}}]}}'; }
  echo '{"execute":"qmp_capabilities"}'
  while sleep 1; do ev a true; ev a false; [[ $1 == 1 ]] && ev b true; done
}
qemu() {
  timeout -k 5 "${TIMEOUT:-$([[ $arch == x86_64 || $arch == i686 ]] && echo 120 || echo 400)}" "qemu-system-$qemu_arch" "${machine[@]}" -smp "${SMP:-1}" -m "${MEM:-512}M" \
    -kernel "$kernel" -initrd "$work/root.cpio" -append "$([[ $1 == 1b ]] || echo resume=/dev/$rdev${ro-${offset:+ resume_offset=$offset}})${GATE:+ vfio-pci.ids=1b36:0010}${TWICE:+ s4twice}${FULL:+ s4full}${DEVS:+ s4devs}${APPEND:+ $APPEND}" -display none -no-reboot $([[ -n ${DEVS:-} ]] || echo -nic none) \
    "${drives[@]}" "${gate[@]}" ${QEMU_EXTRA:-} -serial "file:$work/console$1" < <(keys "$1") >/dev/null 2>&1
}
if [[ ${SWAP:-} == 4 ]]; then           # (a wrong resume_offset=, then none: never the raw image over the ext2)
  ro=" resume_offset=$((offset + 1))" qemu w; ro= qemu m
  for i in w m; do echo "== boot $i"; grep -a '^s4:\|hibernat\|resum\|image\|swap area\|swap file\|panic' "$work/console$i"; done
  ok=1
  grep -aq 'vda holds a swap area, but not at resume_offset=[1-9]' "$work/consolew" || { echo "s4test: a wrong offset not refused"; ok=0; }
  grep -aq 'vda holds a swap area, but not at resume_offset=0' "$work/consolem" || { echo "s4test: no offset not refused"; ok=0; }
  grep -aq 'the image is written\|panic' "$work/consolew" "$work/consolem" && ok=0
  PATH=$PATH:/sbin:/usr/sbin e2fsck -fn "$work/resume.img" >"$work/fsck" 2>&1 || { echo "s4test: the ext2 damaged"; tail -5 "$work/fsck"; ok=0; }
  (( ok )) && { echo "s4test: ok (a wrong or no resume_offset= refused, the ext2 clean)"; exit 0; }
  echo "s4test: FAIL"; exit 1
fi
qemu 1; rc1=$?
if [[ -n ${FULL:-} ]]; then
  echo "== boot 1"; grep -a '^s4:\|hibernat\|image\|panic\|S4-DONE' "$work/console1"
  if (( rc1 == soft )) && grep -aq 'does not fit' "$work/console1" && grep -aq '^s4: the counter goes on' "$work/console1" &&
     grep -aq "^s4: the disk after: $sum" "$work/console1" && grep -aq '^s4: refused, and all goes on' "$work/console1" &&
     ! grep -aq 'FAIL\|panic' "$work/console1"; then echo "s4test: ok (no room: refused)"; exit 0; fi
  echo "s4test: FAIL (no room)"; exit 1
fi
if [[ ${SWAP:-} == 2 ]]; then           # (a boot without resume=: its swapon must drop the image)
  qemu 1b; qemu 2
  for i in 1 1b 2; do echo "== boot $i"; grep -a '^s4:\|hibernat\|resum\|image\|panic' "$work/console$i"; done
  ok=1
  grep -aq "the image into $rdev.s free swap slots" "$work/console1" || ok=0
  grep -aq 'a hibernation image nobody resumed from: dropped' "$work/console1b" || { echo "s4test: the swapon did not drop it"; ok=0; }
  grep -aq '^s4: start' "$work/console2" || { echo "s4test: the boot with resume= took a stale image back"; ok=0; }
  grep -aq 'resuming from' "$work/console2" && ok=0
  grep -aq panic "$work/console1b" "$work/console2" && ok=0
  (( ok )) && { echo "s4test: ok (a boot between: the image dropped)"; exit 0; }
  echo "s4test: FAIL"; exit 1
fi
if [[ -n ${DAMAGE:-} ]]; then           # (a byte in the page stream, 64 KiB on: past the header and extent list)
  python3 -I -c "import sys; f=open(sys.argv[1],'r+b'); at=65536+777+int(sys.argv[2]); f.seek(at); b=f.read(1); f.seek(at); f.write(bytes([b[0]^0x10]))" \
    "$work/$([[ $arch == armv6 ]] && echo sd || echo resume).img" "$([[ $arch == armv6 ]] && echo 1048576 || echo 0)"
  qemu 2; rc2=$?
  for i in 1 2; do echo "== boot $i"; grep -a '^s4:\|hibernat\|resum\|image\|panic' "$work/console$i"; done
  if grep -aq 'the image is damaged' "$work/console2" && grep -aq '^s4: start' "$work/console2" && ! grep -aq panic "$work/console2"; then
    echo "s4test: ok (damaged: refused, a fresh boot)"; exit 0
  fi
  echo "s4test: FAIL (damaged image)"; exit 1
fi
sleep 5                                 # (off long enough to be seen: the date after)
began=$(date +%s); qemu 2; rc2=$?; ended=$(date +%s)
qemu 3; rc3=$?
# (a Raspberry Pi has no clock that goes on)
date=$(tr -d '\r' < "$work/console2" | sed -n 's/^s4: date //p' | head -1)
[[ -z $date || $arch == armv6 ]] || (( date >= began && date <= ended + 1 )) || { echo "s4test: the date after is $date, not $began to $ended"; echo "s4: FAIL the date" >> "$work/console2"; }
if [[ -n ${TWICE:-} ]]; then
  for i in 1 2 3; do echo "== boot $i"; grep -a '^s4:\|hibernat\|resum\|image\|panic\|S4-DONE' "$work/console$i"; done
  grep -aq '^s4: start' "$work/console2" "$work/console3" || grep -aq 'FAIL\|panic' "$work"/console[123] ||
    ! grep -aq '^s4: back, ' "$work/console2" || ! grep -aq "^s4: back again, mark 'made before', $sum" "$work/console3" ||
    { echo "s4test: ok (twice)"; exit 0; }
  echo "s4test: FAIL (twice)"; exit 1
fi
for i in 1 2 3; do echo "== boot $i"; grep -a '^s4:\|hibernat\|resum\|image\|panic\|S4-DONE\|DMAR\|VT-d\|iommu' "$work/console$i"; done
ok=1
grep -aq 'the image is written' "$work/console1" || { echo "s4test: no image written"; ok=0; }
grep -aq '^s4: start' "$work/console2" && { echo "s4test: the second boot started afresh"; ok=0; }
[[ -z ${KVM:-} ]] || grep -aq '^s4: a guest after: kvmarmtest: ok.\{0,1\}$' "$work/console2" || { echo "s4test: no guest after"; ok=0; }
grep -aq "^s4: back, mark 'made before'" "$work/console2" || { echo "s4test: not back with the mark"; ok=0; }
grep -aq '^s4: the counter went on' "$work/console2" || ok=0
grep -aq "^s4: the disk after: $sum" "$work/console2" || { echo "s4test: the data disk not read right after"; ok=0; }
grep -aq 'new process' "$work/console2" || ok=0
[[ -n ${DEVS:-} ]] && { grep -aq '^s4: after: the network answers' "$work/console2" && grep -aq '^s4: after: keys come' "$work/console2" || ok=0; }
[[ -n ${DEVS:-} ]] && ! grep -aq '^s4: a key is held' "$work/console1" && { echo "s4test: the held key was not seen down"; ok=0; }
[[ -n ${GATE:-} ]] && { grep -aq '^s4: the gated driver set its device up again' "$work/console2" || ok=0; }
if [[ -n ${SWAP:-} ]]; then
  grep -aq "the image into $rdev.s free swap slots" "$work/console1" || { echo "s4test: the image not in the swap area"; ok=0; }
  grep -aq '^s4: the swapped process.s pages as written' "$work/console2" || ok=0
  grep -aq '^s4: swap after: /' "$work/console2" || { echo "s4test: swap not on after"; ok=0; }
  grep -aq '^s4: its signature back' "$work/console2" || ok=0
  grep -aq '^s4: swap on' "$work/console3" || { echo "s4test: the third boot's swapon"; ok=0; }
fi
grep -aq '^s4: start' "$work/console3" || { echo "s4test: the third boot did not start afresh (the image used twice?)"; ok=0; }
grep -aq 'FAIL\|panic' "$work/console1" "$work/console2" && ok=0
(( rc1 == 0 && rc2 == soft )) || { echo "s4test: QEMU status $rc1 $rc2 (no soft off)"; ok=0; }
(( ok )) && echo "s4test: ok" || { echo "s4test: FAIL"; exit 1; }
