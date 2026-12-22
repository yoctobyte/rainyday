/* /dev/kvm (ticket 0166): a real-mode guest through the raw API, as a VMM
   drives it. Its exits checked one by one: OUT, IN (the value given back),
   an MMIO write and read outside its memory, a string OUTS, an OUT an
   ioeventfd takes (no exit), HLT; a read-only slot (writes are MMIO);
   CPUID through the table set; and a guest whose loop exits nothing still
   stops for a signal (immediate_exit). No VT-x: "skipped". */
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("kvmtest: FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static const uint8_t code[] = {
    0xB0, 0x42,             /* mov al, 0x42 */
    0xE6, 0x10,             /* out 0x10, al */
    0xBA, 0x11, 0x00,       /* mov dx, 0x11 */
    0xEC,                   /* in al, dx         (the VMM: 0x99) */
    0xE6, 0x12,             /* out 0x12, al      (0x99) */
    0xB8, 0x00, 0x10,       /* mov ax, 0x1000 */
    0x8E, 0xD8,             /* mov ds, ax        (0x10000: no memory there) */
    0xC6, 0x06, 0x00, 0x00, 0x5A,   /* mov byte [0], 0x5a   (MMIO write) */
    0xA0, 0x04, 0x00,       /* mov al, [4]       (MMIO read: 0x77) */
    0xE6, 0x13,             /* out 0x13, al      (0x77) */
    0x31, 0xC0,             /* xor ax, ax */
    0x8E, 0xD8,             /* mov ds, ax */
    0xBE, 0x00, 0x11,       /* mov si, 0x1100 */
    0xB9, 0x03, 0x00,       /* mov cx, 3 */
    0xBA, 0x15, 0x00,       /* mov dx, 0x15 */
    0xF3, 0x6E,             /* rep outsb         ("abc") */
    0xB0, 0x01,             /* mov al, 1 */
    0xE6, 0x16,             /* out 0x16, al      (the ioeventfd's: no exit) */
    0xB8, 0x00, 0x20,       /* mov ax, 0x2000 */
    0x8E, 0xD8,             /* mov ds, ax        (0x20000: the read-only slot) */
    0xA0, 0x00, 0x00,       /* mov al, [0]       (read: memory, 0xC3) */
    0xE6, 0x17,             /* out 0x17, al */
    0xC6, 0x06, 0x08, 0x00, 0x11,   /* mov byte [8], 0x11   (a write: MMIO) */
    0x66, 0x31, 0xC0,       /* xor eax, eax */
    0x0F, 0xA2,             /* cpuid             (the table's: ebx 0x1234) */
    0x89, 0xD8,             /* mov ax, bx */
    0xE6, 0x18,             /* out 0x18, al      (0x34) */
    0xF4,                   /* hlt */
    0xEB, 0xFE,             /* jmp $             (forever: only a signal stops it) */
};

static struct kvm_run *run;
static void on_alarm(int s) { (void)s; run->immediate_exit = 1; }

static int step(int vcpu, const char *what)
{
    int r = ioctl(vcpu, KVM_RUN, 0);
    if (r < 0) {
        printf("kvmtest: FAIL KVM_RUN (%s): %s\n", what, strerror(errno));
        fails++;
        return -1;
    }
    return 0;
}

static void want_out(int vcpu, int port, int val, const char *what)
{
    if (step(vcpu, what) < 0)
        return;
    uint8_t *data = (uint8_t *)run + run->io.data_offset;
    CHECK(run->exit_reason == KVM_EXIT_IO && run->io.direction == KVM_EXIT_IO_OUT && run->io.port == port &&
          run->io.size == 1 && run->io.count == 1 && data[0] == val,
          "%s: exit %u port %#x value %#x", what, run->exit_reason, run->io.port, data[0]);
}

/* the split irqchip (QEMU's kernel-irqchip=split): local APICs in the
   kernel; MSIs into their IRRs, by KVM_SIGNAL_MSI and by an irqfd over an
   MSI route. No guest code: the APIC page is looked at with KVM_GET_LAPIC. */
static uint32_t lapic_reg(struct kvm_lapic_state *l, int off)
{
    uint32_t x;
    memcpy(&x, l->regs + off, 4);
    return x;
}

static void split_irqchip(int kvm)
{
    int vm = ioctl(kvm, KVM_CREATE_VM, 0);
    if (vm < 0) {
        CHECK(0, "split: KVM_CREATE_VM: %s", strerror(errno));
        return;
    }
    CHECK(ioctl(vm, KVM_CREATE_IRQCHIP, 0) < 0 && errno == EINVAL, "KVM_CREATE_IRQCHIP refused (no in-kernel PIC/IOAPIC)");
    struct kvm_enable_cap cap = { .cap = KVM_CAP_SPLIT_IRQCHIP, .args = { 24 } };
    CHECK(ioctl(vm, KVM_ENABLE_CAP, &cap) == 0, "enable SPLIT_IRQCHIP: %s", strerror(errno));
    int vcpu = ioctl(vm, KVM_CREATE_VCPU, 0);
    CHECK(vcpu >= 0, "split: vcpu: %s", strerror(errno));
    if (vcpu < 0)
        goto out;
    CHECK(ioctl(vm, KVM_ENABLE_CAP, &cap) < 0 && errno == EINVAL, "SPLIT_IRQCHIP after a vCPU refused");
    static struct kvm_lapic_state l;
    CHECK(ioctl(vcpu, KVM_GET_LAPIC, &l) == 0, "GET_LAPIC: %s", strerror(errno));
    CHECK((lapic_reg(&l, 0x30) & 0xFF) == 0x14 && lapic_reg(&l, 0xF0) == 0xFF && (lapic_reg(&l, 0x350) & 0x10000),
          "APIC at reset: version %#x SVR %#x LINT0 %#x", lapic_reg(&l, 0x30), lapic_reg(&l, 0xF0), lapic_reg(&l, 0x350));
    /* enabled (SVR bit 8), the APIC base's enable bit set by the MSR */
    uint32_t svr = 0x1FF;
    memcpy(l.regs + 0xF0, &svr, 4);
    CHECK(ioctl(vcpu, KVM_SET_LAPIC, &l) == 0, "SET_LAPIC");
    struct { struct kvm_msrs h; struct kvm_msr_entry e; } m = { { .nmsrs = 1 }, { .index = 0x1B, .data = 0xFEE00900 } };
    CHECK(ioctl(vcpu, KVM_SET_MSRS, &m) == 1, "APIC_BASE");
    struct kvm_msi msi = { .address_lo = 0xFEE00000, .data = 0x41 };    /* to APIC 0, fixed, vector 0x41 */
    CHECK(ioctl(vm, KVM_SIGNAL_MSI, &msi) == 1, "SIGNAL_MSI delivered");
    msi.address_lo = 0xFEE05000;                                        /* to APIC 5: nobody */
    CHECK(ioctl(vm, KVM_SIGNAL_MSI, &msi) == 0, "SIGNAL_MSI to no APIC");
    CHECK(ioctl(vcpu, KVM_GET_LAPIC, &l) == 0 && (lapic_reg(&l, 0x200 + 0x20) & 2), "vector 0x41 in the IRR: %#x",
          lapic_reg(&l, 0x220));
    /* an irqfd on GSI 3, routed as an MSI for vector 0x62 */
    static struct { struct kvm_irq_routing h; struct kvm_irq_routing_entry e; } rt;
    rt.h.nr = 1;
    rt.e.gsi = 3;
    rt.e.type = KVM_IRQ_ROUTING_MSI;
    rt.e.u.msi.address_lo = 0xFEE00000;
    rt.e.u.msi.data = 0x62;
    CHECK(ioctl(vm, KVM_SET_GSI_ROUTING, &rt) == 0, "GSI routing: %s", strerror(errno));
    int ev = eventfd(0, EFD_CLOEXEC);
    struct kvm_irqfd fd = { .fd = (uint32_t)ev, .gsi = 3 };
    CHECK(ioctl(vm, KVM_IRQFD, &fd) == 0, "IRQFD: %s", strerror(errno));
    CHECK(ioctl(vm, KVM_IRQFD, &fd) < 0 && errno == EBUSY, "the same eventfd twice refused");
    uint64_t one = 1;
    CHECK(write(ev, &one, 8) == 8, "eventfd write");
    CHECK(ioctl(vcpu, KVM_GET_LAPIC, &l) == 0 && (lapic_reg(&l, 0x200 + 0x30) & 4), "irqfd: vector 0x62 in the IRR: %#x",
          lapic_reg(&l, 0x230));
    fd.flags = KVM_IRQFD_FLAG_DEASSIGN;
    CHECK(ioctl(vm, KVM_IRQFD, &fd) == 0, "IRQFD deassign");
    close(ev);
    close(vcpu);
out:
    close(vm);
}

int main(void)
{
    int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm < 0) {
        printf("kvmtest: skipped (no /dev/kvm: %s)\n", strerror(errno));
        return 0;
    }
    CHECK(ioctl(kvm, KVM_GET_API_VERSION, 0) == 12, "api version");
    CHECK(ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_USER_MEMORY) == 1, "USER_MEMORY");
    CHECK(ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_IRQCHIP) == 1, "IRQCHIP (the split one)");
    CHECK(ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_SPLIT_IRQCHIP) == 1, "SPLIT_IRQCHIP");
    CHECK(ioctl(kvm, KVM_CHECK_EXTENSION, KVM_CAP_IRQFD) == 1, "IRQFD");
    int vm = ioctl(kvm, KVM_CREATE_VM, 0);
    if (vm < 0) {
        printf("kvmtest: FAIL KVM_CREATE_VM: %s\n", strerror(errno));
        return 0;
    }
    uint8_t *mem = mmap(0, 0x10000, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    uint8_t *rom = mmap(0, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(mem + 0x1000, code, sizeof code);
    memcpy(mem + 0x1100, "abc", 3);
    rom[0] = 0xC3;
    struct kvm_userspace_memory_region m = { .slot = 0, .guest_phys_addr = 0, .memory_size = 0x10000,
                                             .userspace_addr = (uint64_t)(uintptr_t)mem };
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &m) == 0, "slot 0: %s", strerror(errno));
    struct kvm_userspace_memory_region ro = { .slot = 1, .flags = KVM_MEM_READONLY, .guest_phys_addr = 0x20000,
                                              .memory_size = 0x1000, .userspace_addr = (uint64_t)(uintptr_t)rom };
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &ro) == 0, "slot 1: %s", strerror(errno));
    struct kvm_userspace_memory_region over = m;
    over.slot = 2;
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &over) < 0 && errno == EEXIST, "overlap refused");
    int ev = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    struct kvm_ioeventfd ie = { .addr = 0x16, .len = 1, .fd = ev, .flags = KVM_IOEVENTFD_FLAG_PIO };
    CHECK(ioctl(vm, KVM_IOEVENTFD, &ie) == 0, "ioeventfd: %s", strerror(errno));

    int vcpu = ioctl(vm, KVM_CREATE_VCPU, 0);
    CHECK(vcpu >= 0, "KVM_CREATE_VCPU: %s", strerror(errno));
    int sz = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
    run = mmap(0, (size_t)sz, PROT_READ | PROT_WRITE, MAP_SHARED, vcpu, 0);
    CHECK(run != MAP_FAILED, "mmap kvm_run");
    if (fails)
        goto done;

    struct { struct kvm_cpuid2 h; struct kvm_cpuid_entry2 e[1]; } cp;
    memset(&cp, 0, sizeof cp);
    cp.h.nent = 1;
    cp.e[0].function = 0;
    cp.e[0].ebx = 0x1234;
    CHECK(ioctl(vcpu, KVM_SET_CPUID2, &cp) == 0, "SET_CPUID2");
    struct { struct kvm_cpuid2 h; struct kvm_cpuid_entry2 e[128]; } sup;
    sup.h.nent = 128;
    CHECK(ioctl(kvm, KVM_GET_SUPPORTED_CPUID, &sup) == 0 && sup.h.nent > 4, "GET_SUPPORTED_CPUID");

    struct kvm_sregs s;
    CHECK(ioctl(vcpu, KVM_GET_SREGS, &s) == 0, "GET_SREGS");
    s.cs.base = 0;
    s.cs.selector = 0;
    CHECK(ioctl(vcpu, KVM_SET_SREGS, &s) == 0, "SET_SREGS");
    struct kvm_regs r;
    memset(&r, 0, sizeof r);
    r.rip = 0x1000;
    r.rflags = 2;
    CHECK(ioctl(vcpu, KVM_SET_REGS, &r) == 0, "SET_REGS");

    want_out(vcpu, 0x10, 0x42, "out");
    if (step(vcpu, "in") == 0) {
        CHECK(run->exit_reason == KVM_EXIT_IO && run->io.direction == KVM_EXIT_IO_IN && run->io.port == 0x11,
              "in: exit %u", run->exit_reason);
        ((uint8_t *)run + run->io.data_offset)[0] = 0x99;
    }
    want_out(vcpu, 0x12, 0x99, "in's value");
    if (step(vcpu, "mmio write") == 0)
        CHECK(run->exit_reason == KVM_EXIT_MMIO && run->mmio.is_write && run->mmio.phys_addr == 0x10000 &&
              run->mmio.len == 1 && run->mmio.data[0] == 0x5A,
              "mmio write: exit %u at %#llx", run->exit_reason, (unsigned long long)run->mmio.phys_addr);
    if (step(vcpu, "mmio read") == 0) {
        CHECK(run->exit_reason == KVM_EXIT_MMIO && !run->mmio.is_write && run->mmio.phys_addr == 0x10004 &&
              run->mmio.len == 1, "mmio read: exit %u", run->exit_reason);
        run->mmio.data[0] = 0x77;
    }
    want_out(vcpu, 0x13, 0x77, "mmio read's value");
    if (step(vcpu, "outsb") == 0) {
        uint8_t *data = (uint8_t *)run + run->io.data_offset;
        CHECK(run->exit_reason == KVM_EXIT_IO && run->io.port == 0x15 && run->io.count == 3 &&
              memcmp(data, "abc", 3) == 0, "outsb: exit %u count %u", run->exit_reason, run->io.count);
    }
    want_out(vcpu, 0x17, 0xC3, "read-only slot read");
    if (step(vcpu, "read-only slot write") == 0)
        CHECK(run->exit_reason == KVM_EXIT_MMIO && run->mmio.is_write && run->mmio.phys_addr == 0x20008 &&
              run->mmio.data[0] == 0x11, "ro write: exit %u at %#llx", run->exit_reason,
              (unsigned long long)run->mmio.phys_addr);
    CHECK(rom[8] == 0, "read-only slot written");
    uint64_t cnt = 0;
    CHECK(read(ev, &cnt, 8) == 8 && cnt == 1, "ioeventfd count %llu", (unsigned long long)cnt);
    want_out(vcpu, 0x18, 0x34, "cpuid");
    if (step(vcpu, "hlt") == 0)
        CHECK(run->exit_reason == KVM_EXIT_HLT, "hlt: exit %u", run->exit_reason);
    /* jmp $: only a signal stops it */
    signal(SIGALRM, on_alarm);
    alarm(1);
    int rr = ioctl(vcpu, KVM_RUN, 0);
    CHECK(rr < 0 && errno == EINTR && run->exit_reason == KVM_EXIT_INTR, "a loop stopped by a signal: %d %s", rr,
          strerror(errno));
    CHECK(ioctl(vcpu, KVM_GET_REGS, &r) == 0 && r.rip >= 0x1000 && r.rip < 0x1000 + sizeof code,
          "rip %#llx", (unsigned long long)r.rip);
done:
    close(vcpu);
    close(vm);
    split_irqchip(kvm);
    close(kvm);
    if (!fails)
        printf("kvmtest: ok\n");
    return 0;
}
