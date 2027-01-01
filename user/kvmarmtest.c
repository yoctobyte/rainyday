/* /dev/kvm on aarch64 (ticket 0167), through the raw API as a VMM drives it.
   One guest of two CPUs, in assembly below, reports by stores to a device
   the VMM plays; each report is checked: a load the VMM answers (extended
   by its sign), a read-only slot, an ioeventfd, FP registers of its own,
   what the ID registers deny, two undefined instructions taken by its own
   vectors, PSCI, its timer's interrupt while it
   waits, a level line held up until it is served, a message to the second
   CPU, an irqfd. Then: a guest that loops stops for a signal; EL2's state
   is refused. No /dev/kvm: "skipped". */
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("kvmarmtest: FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

#define RAM   0x40000000UL
#define ROM   0x50000000UL
#define DEV   0x09000000UL              /* + 8 * n: report n; + 0x100: read; + 0x200: the ioeventfd */
#define DIST  0x08000000UL
#define REDIST 0x080A0000UL
#define CPUIF 0x08010000UL              /* (a GICv2's) */

/* x19 the device, x20 the distributor, x21 this CPU's redistributor; x23 not 0: a GICv2, x24 its CPU interface */
__asm__ (
"        .pushsection .rodata\n"
"        .balign 2048\n"
"        .globl  guest, guest_end, guest_loop\n"
"guest:  b       start\n"
"        .org    guest + 0x200\n"        /* its vectors: a synchronous exception at EL1 */
"        mrs     x0, esr_el1\n"
"        str     x0, [x19, #8 * 1]\n"
"        mrs     x0, elr_el1\n"
"        add     x0, x0, #4\n"
"        msr     elr_el1, x0\n"
"        eret\n"
"        .org    guest + 0x280\n"        /* an interrupt */
"        cbnz    x23, 3f\n"
"        mrs     x25, s3_0_c12_c12_0\n"  /* ICC_IAR1 */
"        b       4f\n"
"3:      ldr     w25, [x24, #0xC]\n"     /* GICC_IAR: a message's with the CPU it is from */
"4:      and     x0, x25, #0x3FF\n"
"        cmp     x0, #27\n"
"        b.ne    1f\n"
"        msr     cntv_ctl_el0, xzr\n"
"1:      str     x0, [x19, #8 * 2]\n"    /* (the VMM lowers its line here) */
"        cbnz    x23, 3f\n"
"        msr     s3_0_c12_c12_1, x25\n"  /* ICC_EOIR1 */
"        b       4f\n"
"3:      str     w25, [x24, #0x10]\n"    /* GICC_EOIR */
"4:\n"
"        add     x22, x22, #1\n"
"        eret\n"
"        .org    guest + 0x800\n"
"start:  movz    x19, #0x0900, lsl #16\n"
"        movz    x20, #0x0800, lsl #16\n"
"        movz    x21, #0x080A, lsl #16\n"
"        mov     x22, #0\n"
"        movz    x24, #0x0801, lsl #16\n"
"        ldr     w23, [x20, #0xFE8]\n"   /* a GICv2's PIDR2 is there; a GICv3 has nothing */
"        adr     x0, guest\n"
"        msr     vbar_el1, x0\n"
"        mov     x0, #3 << 20\n"
"        msr     cpacr_el1, x0\n"
"        isb\n"
"        mrs     x0, mpidr_el1\n"
"        and     x0, x0, #0xFF\n"
"        cbnz    x0, second\n"
"        mov     w0, #0x42\n"
"        strb    w0, [x19]\n"            /* 0: a byte */
"        ldrsh   x0, [x19, #0x100]\n"    /* 0x8001 answered */
"        str     x0, [x19, #8 * 3]\n"
"        movz    x1, #0x5000, lsl #16\n" /* the read-only slot */
"        ldr     w0, [x1, #4]\n"
"        str     x0, [x19, #8 * 4]\n"
"        str     w0, [x1, #8]\n"         /* (seen by the VMM) */
"        mov     w0, #7\n"
"        str     w0, [x19, #0x200]\n"    /* (not: an eventfd's) */
"        fmov    d8, #1.5\n"
"        str     xzr, [x19, #8 * 5]\n"   /* (the VMM changes its own d8 there) */
"        fmov    x0, d8\n"
"        str     x0, [x19, #8 * 6]\n"
"        mrs     x0, id_aa64pfr0_el1\n"
"        str     x0, [x19, #8 * 7]\n"
"        mrs     x0, id_aa64mmfr0_el1\n"
"        str     x0, [x19, #8 * 8]\n"
"        .inst   0x00000000\n"           /* udf: its own exception */
"        mrs     x0, s3_3_c9_c12_0\n"    /* PMCR_EL0: there is no PMU */
"        movz    x0, #0x8400, lsl #16\n" /* PSCI_VERSION */
"        hvc     #0\n"
"        str     x0, [x19, #8 * 9]\n"
/* the interrupt controller */
"        mov     w0, #0x13\n"
"        str     w0, [x20]\n"            /* on */
"        bl      cpu_on\n"
"        mov     w0, #1 << 8\n"          /* SPI 40, a level's; 41, an edge's */
"        orr     w0, w0, #1 << 9\n"
"        str     w0, [x20, #0x104]\n"
"        mov     w0, #0x0101\n"          /* ITARGETSR: both to this CPU (a GICv3: nothing there) */
"        str     w0, [x20, #0x828]\n"
"        mov     w0, #0x80000\n"         /* ICFGR2: 41 */
"        str     w0, [x20, #0xC08]\n"
/* its timer, waited for */
"        mrs     x0, cntfrq_el0\n"
"        lsr     x0, x0, #6\n"           /* 1/64 s */
"        msr     cntv_tval_el0, x0\n"
"        mov     x0, #1\n"
"        msr     cntv_ctl_el0, x0\n"
"        mov     x1, #1\n"
"        bl      wait_n\n"
"        str     xzr, [x19, #8 * 10]\n"  /* (the VMM raises 40) */
"        mov     x1, #2\n"
"        bl      wait_n\n"
"        str     xzr, [x19, #8 * 11]\n"  /* (and signals the irqfd of 41) */
"        mov     x1, #3\n"
"        bl      wait_n\n"
/* the second CPU: started, and sent a message */
"        movz    x0, #0xC400, lsl #16\n"
"        movk    x0, #3\n"
"        mov     x1, #1\n"
"        adr     x2, guest\n"
"        mov     x3, #0x77\n"
"        hvc     #0\n"
"        str     x0, [x19, #8 * 12]\n"
"1:      ldr     w0, [x20, #0x18]\n"     /* (a look at nothing) */
"        adr     x1, flag\n"
"        ldar    w0, [x1]\n"
"        cbz     w0, 1b\n"
"        mov     x0, #2\n"               /* SGI 0 to the CPU of affinity 1 */
"        dsb     sy\n"
"        cbnz    x23, 3f\n"
"        msr     s3_0_c12_c11_5, x0\n"
"        b       4f\n"
"3:      lsl     w0, w0, #16\n"
"        str     w0, [x20, #0xF00]\n"    /* GICD_SGIR */
"4:\n"
"        isb\n"
"1:      wfi\n"
"        b       1b\n"
"wait_n: msr     daifset, #2\n"         /* (none comes between the look and the wait) */
"        cmp     x22, x1\n"
"        b.hs    2f\n"
"        wfi\n"
"        msr     daifclr, #2\n"
"        isb\n"
"        b       wait_n\n"
"2:      msr     daifclr, #2\n"
"        ret\n"
"cpu_on: add     x2, x21, #0x10000\n"    /* its own interrupts: 27 and 0 */
"        cbz     x23, 3f\n"
"        mov     x2, x20\n"
"3:\n"
"        mov     w0, #1 << 27\n"
"        str     w0, [x2, #0x100]\n"
"        mov     x0, #0xF0\n"
"        cbz     x23, 3f\n"
"        str     w0, [x24, #4]\n"        /* GICC_PMR, GICC_CTLR */
"        mov     w0, #1\n"
"        str     w0, [x24]\n"
"        b       4f\n"
"3:\n"
"        msr     s3_0_c4_c6_0, x0\n"     /* ICC_PMR */
"        mov     x0, #1\n"
"        msr     s3_0_c12_c12_7, x0\n"   /* ICC_IGRPEN1 */
"4:\n"
"        isb\n"
"        msr     daifclr, #2\n"
"        ret\n"
"second: add     x21, x21, #0x20000\n"
"        cbnz    x23, 3f\n"
"        ldr     w0, [x21, #8]\n"        /* GICR_TYPER: its number, and that it is the last */
"        b       4f\n"
"3:      ldr     w0, [x20, #0x800]\n"    /* a GICv2: its own bit, four times */
"4:\n"
"        str     x0, [x19, #8 * 13]\n"
"        bl      cpu_on\n"
"        mov     w0, #1\n"
"        adr     x1, flag\n"
"        stlr    w0, [x1]\n"
"        mov     x1, #1\n"
"        bl      wait_n\n"
"        movz    x0, #0x8400, lsl #16\n" /* SYSTEM_OFF */
"        movk    x0, #8\n"
"        hvc     #0\n"
"        b       .\n"
"flag:   .word   0\n"
"        .balign 16\n"
"guest_loop: add x0, x0, #1\n"
"        b       guest_loop\n"
"guest_end:\n"
"        .popsection\n");
extern const char guest[], guest_end[], guest_loop[];

static int vm, irqev, ioev, v2;
static volatile int over;
static int seen[32], irqs[1024];

static int mk_vcpu(int kvm, int id, struct kvm_run **run, int off)
{
    int c = ioctl(vm, KVM_CREATE_VCPU, id);
    CHECK(c >= 0, "vCPU %d: %s", id, strerror(errno));
    *run = mmap(0, (size_t)ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0), PROT_READ | PROT_WRITE, MAP_SHARED, c, 0);
    CHECK(*run != MAP_FAILED, "kvm_run");
    CHECK(ioctl(c, KVM_RUN, 0) == -1 && errno == ENOEXEC, "KVM_RUN before KVM_ARM_VCPU_INIT");
    struct kvm_vcpu_init in;
    CHECK(ioctl(vm, KVM_ARM_PREFERRED_TARGET, &in) == 0, "preferred target");
    in.features[0] = 1u << KVM_ARM_VCPU_PSCI_0_2 | (off ? 1u << KVM_ARM_VCPU_POWER_OFF : 0);
    CHECK(ioctl(c, KVM_ARM_VCPU_INIT, &in) == 0, "init: %s", strerror(errno));
    return c;
}

#define CORE(f) (KVM_REG_ARM64 | KVM_REG_SIZE_U64 | KVM_REG_ARM_CORE | offsetof(struct kvm_regs, f) / 4)
static int put_reg(int c, uint64_t id, uint64_t x)
{
    struct kvm_one_reg r = { id, (uintptr_t)&x };
    return ioctl(c, KVM_SET_ONE_REG, &r);
}
static uint64_t get_reg(int c, uint64_t id)
{
    uint64_t x = ~0UL;
    struct kvm_one_reg r = { id, (uintptr_t)&x };
    CHECK(ioctl(c, KVM_GET_ONE_REG, &r) == 0, "register %#lx: %s", (unsigned long)id, strerror(errno));
    return x;
}

static void line(int irq, int up)
{
    struct kvm_irq_level l = { .irq = KVM_ARM_IRQ_TYPE_SPI << KVM_ARM_IRQ_TYPE_SHIFT | (unsigned)irq, .level = (unsigned)up };
    CHECK(ioctl(vm, KVM_IRQ_LINE, &l) == 0, "line %d: %s", irq, strerror(errno));
}

static void report(int cpu, int n, uint64_t x)
{
    if (n < 32)
        seen[n]++;
    switch (n) {
    case 0: CHECK(x == 0x42, "a byte: %#lx", (long)x); break;
    case 1:                             /* its exceptions, in turn */
        if (seen[1] <= 2)
            CHECK(x >> 26 == 0, "undefined instruction %d: ESR %#lx", seen[1], (long)x);
        else
            CHECK(0, "an exception more: ESR %#lx", (long)x);
        break;
    case 2:
        CHECK(x < 1024, "interrupt %lu", (long)x);
        irqs[x & 1023]++;
        CHECK(cpu == (x == 0), "interrupt %lu on CPU %d", (long)x, cpu);
        if (x == 40)
            line(40, 0);
        break;
    case 3: CHECK(x == 0xFFFFFFFFFFFF8001, "a load by its sign: %#lx", (long)x); break;
    case 4: CHECK(x == 0x12345678, "the read-only slot: %#lx", (long)x); break;
    case 5: __asm__ volatile ("fmov d8, #3.0" ::: "d8"); break;
    case 6: CHECK(x == 0x3FF8000000000000, "its FP register: %#lx", (long)x); break;
    case 7: CHECK((x & 0xFF) == 0x11 && (x >> 24 & 15) == (v2 ? 0 : 1) && !(x >> 32 & 15), "ID_AA64PFR0_EL1 %#lx", (long)x); break;
    case 8: CHECK((x & 15) == 2, "ID_AA64MMFR0_EL1 %#lx", (long)x); break;
    case 9: CHECK(x == 0x10000, "PSCI's version: %#lx", (long)x); break;
    case 10: line(40, 1); break;
    case 11: { uint64_t one = 1; CHECK(write(irqev, &one, 8) == 8, "the irqfd"); break; }
    case 12: CHECK(x == 0, "CPU_ON: %ld", (long)x); break;
    case 13: CHECK(cpu == 1 && x == (v2 ? 0x02020202 : 1 << 8 | 1 << 4), "who it is, to its GIC: %#lx", (long)x); break;
    default: CHECK(0, "report %d, %#lx", n, (long)x);
    }
}

struct one { int fd, cpu; struct kvm_run *run; pthread_t t; };
static struct one a = { .cpu = 0 }, b = { .cpu = 1 };

static void stop_all(void)              /* both out of KVM_RUN, or not in again */
{
    over = 1;
    a.run->immediate_exit = b.run->immediate_exit = 1;
    pthread_kill(a.t, SIGUSR1);
    pthread_kill(b.t, SIGUSR1);
}

static pthread_mutex_t born = PTHREAD_MUTEX_INITIALIZER;
static void *run_cpu(void *arg)
{
    struct one *o = arg;
    pthread_mutex_lock(&born);          /* (b.t is there) */
    pthread_mutex_unlock(&born);
    while (!over) {
        int r = ioctl(o->fd, KVM_RUN, 0);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            CHECK(0, "KVM_RUN on CPU %d: %s", o->cpu, strerror(errno));
            break;
        }
        struct kvm_run *k = o->run;
        if (k->exit_reason == KVM_EXIT_MMIO) {
            uint64_t x = 0, at = k->mmio.phys_addr;
            memcpy(&x, k->mmio.data, 8);
            if (!k->mmio.is_write) {
                CHECK(at == DEV + 0x100 && k->mmio.len == 2, "a read of %#lx, %u", (long)at, k->mmio.len);
                k->mmio.data[0] = 1, k->mmio.data[1] = 0x80;
            } else if (at == ROM + 8) {
                seen[20]++;
            } else {
                CHECK(at >= DEV && at < DEV + 0x100, "a write to %#lx", (long)at);
                report(o->cpu, (int)(at - DEV) / 8, x);
            }
        } else if (k->exit_reason == KVM_EXIT_SYSTEM_EVENT) {
            CHECK(k->system_event.type == KVM_SYSTEM_EVENT_SHUTDOWN && o->cpu == 1, "event %u", k->system_event.type);
            seen[21]++;
            break;
        } else {
            CHECK(0, "exit %u", k->exit_reason);
            break;
        }
    }
    stop_all();
    return 0;
}

static struct kvm_run *looping;
static void alarmed(int s) { (void)s; if (looping) looping->immediate_exit = 1; }

int main(void)
{
    int kvm = open("/dev/kvm", O_RDWR);
    if (kvm < 0) {
        printf("kvmarmtest: ok (skipped: no /dev/kvm: %s)\n", strerror(errno));
        return 0;
    }
    CHECK(ioctl(kvm, KVM_GET_API_VERSION, 0) == 12, "version");
    vm = ioctl(kvm, KVM_CREATE_VM, 0);
    CHECK(vm >= 0, "KVM_CREATE_VM: %s", strerror(errno));
    char *ram = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint32_t *rom = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(ram, guest, (size_t)(guest_end - guest));
    rom[1] = 0x12345678;
    struct kvm_userspace_memory_region m = { 0, 0, RAM, 1 << 20, (uintptr_t)ram };
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &m) == 0, "memory");
    struct kvm_userspace_memory_region ro = { 1, KVM_MEM_READONLY, ROM, 4096, (uintptr_t)rom };
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &ro) == 0, "read-only memory");
    ro.slot = 2;
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &ro) == -1 && errno == EEXIST, "overlapping memory");
    ioev = eventfd(0, 0);
    struct kvm_ioeventfd io = { .datamatch = 7, .addr = DEV + 0x200, .len = 4, .fd = ioev, .flags = KVM_IOEVENTFD_FLAG_DATAMATCH };
    CHECK(ioctl(vm, KVM_IOEVENTFD, &io) == 0, "ioeventfd: %s", strerror(errno));

    a.fd = mk_vcpu(kvm, 0, &a.run, 0);
    b.fd = mk_vcpu(kvm, 1, &b.run, 1);
    CHECK(put_reg(a.fd, CORE(regs.pc), RAM) == 0, "pc");
    CHECK(put_reg(a.fd, CORE(regs.pstate), 0x3C9) == -1 && errno == EINVAL, "EL2's state taken");
    CHECK(put_reg(a.fd, CORE(regs.pstate), 0x1D3) == -1 && errno == EINVAL, "a 32-bit state taken");
    CHECK(get_reg(a.fd, CORE(regs.pc)) == RAM && get_reg(a.fd, CORE(regs.pstate)) == 0x3C5, "pc, pstate");
    CHECK((get_reg(b.fd, ARM64_SYS_REG(3, 0, 0, 0, 5)) & 0xFF) == 1, "MPIDR_EL1");
    struct kvm_mp_state mp;
    CHECK(ioctl(b.fd, KVM_GET_MP_STATE, &mp) == 0 && mp.mp_state == KVM_MP_STATE_STOPPED, "the second CPU on");
    struct { uint64_t n, reg[512]; } list = { .n = 0 };
    CHECK(ioctl(a.fd, KVM_GET_REG_LIST, &list) == -1 && errno == E2BIG && list.n > 50 && list.n <= 512, "how many registers");
    CHECK(ioctl(a.fd, KVM_GET_REG_LIST, &list) == 0, "the registers");
    for (uint64_t i = 0; i < list.n; i++) {     /* each is there, and takes its own value back */
        uint64_t x[2];
        struct kvm_one_reg r = { list.reg[i], (uintptr_t)x };
        CHECK(ioctl(a.fd, KVM_GET_ONE_REG, &r) == 0, "listed register %#lx", (long)r.id);
        CHECK(ioctl(a.fd, KVM_SET_ONE_REG, &r) == 0, "listed register %#lx set", (long)r.id);
    }

    struct kvm_create_device d = { .type = KVM_DEV_TYPE_ARM_VGIC_V3 };
    int made = ioctl(vm, KVM_CREATE_DEVICE, &d);
    if (made < 0 && errno == ENODEV) {  /* (the machine has a GICv2) */
        d.type = KVM_DEV_TYPE_ARM_VGIC_V2;
        made = ioctl(vm, KVM_CREATE_DEVICE, &d);
        v2 = 1;
    }
    CHECK(made == 0, "vGIC: %s", strerror(errno));
    uint64_t at[2] = { DIST, v2 ? CPUIF : REDIST };
    uint32_t n = 64;
    struct kvm_device_attr s[] = {
        { 0, KVM_DEV_ARM_VGIC_GRP_NR_IRQS, 0, (uintptr_t)&n },
        { 0, KVM_DEV_ARM_VGIC_GRP_ADDR, v2 ? KVM_VGIC_V2_ADDR_TYPE_DIST : KVM_VGIC_V3_ADDR_TYPE_DIST, (uintptr_t)&at[0] },
        { 0, KVM_DEV_ARM_VGIC_GRP_ADDR, v2 ? KVM_VGIC_V2_ADDR_TYPE_CPU : KVM_VGIC_V3_ADDR_TYPE_REDIST, (uintptr_t)&at[1] },
        { 0, KVM_DEV_ARM_VGIC_GRP_CTRL, KVM_DEV_ARM_VGIC_CTRL_INIT, 0 } };
    for (int i = 0; i < 4; i++)
        CHECK(ioctl((int)d.fd, KVM_SET_DEVICE_ATTR, &s[i]) == 0, "vGIC setting %d: %s", i, strerror(errno));
    for (int c = 0; v2 && c < 2; c++) { /* the state a VMM sets at a reset, and reads back */
        static const struct { uint32_t group, reg, val; } r[] = {
            { KVM_DEV_ARM_VGIC_GRP_DIST_REGS, 0x400, 0x50A0B0C0 }, { KVM_DEV_ARM_VGIC_GRP_DIST_REGS, 0xF20, 0x00000200 },
            { KVM_DEV_ARM_VGIC_GRP_CPU_REGS, 0, 1 }, { KVM_DEV_ARM_VGIC_GRP_CPU_REGS, 4, 0x1E }, { KVM_DEV_ARM_VGIC_GRP_CPU_REGS, 8, 3 } };
        for (unsigned i = 0; i < sizeof r / sizeof r[0]; i++) {
            uint32_t x = r[i].val;
            struct kvm_device_attr t = { 0, r[i].group, (uint64_t)c << 32 | r[i].reg, (uintptr_t)&x };
            CHECK(ioctl((int)d.fd, KVM_SET_DEVICE_ATTR, &t) == 0, "state %u %#x: %s", t.group, r[i].reg, strerror(errno));
            x = 0;
            CHECK(ioctl((int)d.fd, KVM_GET_DEVICE_ATTR, &t) == 0 && x == r[i].val, "state %u %#x read: %#x", t.group, r[i].reg, x);
            x = r[i].reg == 0xF20 ? r[i].val : 0;       /* (as it was) */
            t.attr = (uint64_t)c << 32 | (r[i].reg == 0xF20 ? 0xF10 : r[i].reg);
            CHECK(ioctl((int)d.fd, KVM_SET_DEVICE_ATTR, &t) == 0, "state %u %#x put back", t.group, r[i].reg);
        }
    }
    irqev = eventfd(0, 0);
    struct kvm_irqfd q = { .fd = (unsigned)irqev, .gsi = 41 - 32 };
    CHECK(ioctl(vm, KVM_IRQFD, &q) == 0, "irqfd: %s", strerror(errno));

    if (!fails) {
        alarm(60);                      /* (a guest that hangs ends the test) */
        struct sigaction sa = { .sa_handler = alarmed };
        sigaction(SIGUSR1, &sa, 0);
        a.t = pthread_self();
        pthread_mutex_lock(&born);
        pthread_create(&b.t, 0, run_cpu, &b);
        pthread_mutex_unlock(&born);
        run_cpu(&a);
        pthread_join(b.t, 0);
        for (int i = 0; i <= 13; i++)
            CHECK(seen[i], "no report %d", i);
        CHECK(seen[1] == 2, "%d exceptions", seen[1]);
        CHECK(seen[20] == 1 && seen[21] == 1, "the write to read-only memory %d, the end %d", seen[20], seen[21]);
        CHECK(irqs[27] == 1 && irqs[40] == 1 && irqs[41] == 1 && irqs[0] == 1,
              "interrupts: the timer's %d, 40 %d, 41 %d, 0 %d", irqs[27], irqs[40], irqs[41], irqs[0]);
        uint64_t c = 0;
        CHECK(read(ioev, &c, 8) == 8 && c == 1, "the ioeventfd: %lu", (long)c);
        CHECK(rom[2] == 0, "the read-only slot was written");

        /* a loop without an exit: a signal ends it, and it went on */
        struct kvm_vcpu_init in;
        ioctl(vm, KVM_ARM_PREFERRED_TARGET, &in);
        CHECK(ioctl(a.fd, KVM_ARM_VCPU_INIT, &in) == 0, "init again");
        put_reg(a.fd, CORE(regs.pc), RAM + (uint64_t)(guest_loop - guest));
        a.run->immediate_exit = 0;
        looping = a.run;
        sigaction(SIGALRM, &sa, 0);
        alarm(1);
        CHECK(ioctl(a.fd, KVM_RUN, 0) == -1 && errno == EINTR, "the loop: %s", strerror(errno));
        CHECK(get_reg(a.fd, CORE(regs.regs[0])) > 1000, "the loop did not run");
    }
    close(a.fd), close(b.fd), close((int)d.fd), close(vm);
    printf(fails ? "kvmarmtest: %d FAIL\n" : "kvmarmtest: ok\n", fails);
    return fails != 0;
}
