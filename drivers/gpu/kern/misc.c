/* drivers/gpu/kern: FreeBSD's odds and ends, as a driver process has them.
   The console is stderr. The CPU's feature words are cpuid's. rmlocks are
   sx locks (readers shared). A software interrupt (swi) is a thread that
   runs its handler when scheduled. User memory (copyin and the like) is
   reached through the calling thread's hook (bsd_uaccess, set by the
   bridge for a client's ioctl): none set, no user memory (EFAULT).
   Preloaded modules, hints, fail points, rendezvous: none. */
#include <sys/param.h>
#include <sys/firmware.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/rmlock.h>
#include <sys/proc.h>
#include <sys/bus.h>
#include <sys/interrupt.h>
#include <sys/malloc.h>
#include <machine/stdarg.h>
#include <vm/uma.h>
#include <sys/cons.h>
#include <sys/msgbuf.h>
#include <sys/tty.h>
#include <sys/linker.h>
#include <sys/smp.h>
#include <sys/cpuset.h>
#include <sys/domainset.h>
#include <sys/counter.h>
#include <sys/sysctl.h>
#include <sys/fail.h>
#include <sys/random.h>
#include <sys/epoch.h>
#include <sys/kthread.h>
#include <machine/cpufunc.h>
#include <machine/fpu.h>
#include <machine/md_var.h>
#include <machine/specialreg.h>
#include <x86/x86_var.h>
#include <machine/cputypes.h>
#include "../host/hc.h"
#include "kern.h"

/* ---- the console, the message buffer ---- */

int cn_mute;
struct tty *constty;
struct msgbuf consmsgbuf;
struct mtx msgbuf_lock;
int log_open;
int bootverbose;  /* (GPU_VERBOSE: bsd_init sets it) */
const char osrelease[] = "15.0-rainyday";
char const hex2ascii_data[] = "0123456789abcdefghijklmnopqrstuvwxyz";
char static_env[1], static_hints[1];

void cnputc(int c)
{
    char ch = (char)c;
    hc_write(&ch, 1);
}

void cnputs(const char *s)
{
    hc_write(s, strlen(s));
}

int tty_putchar(struct tty *tp, char c) { (void)tp; (void)c; return -1; }
int tty_checkoutq(struct tty *tp) { (void)tp; return 0; }

/* ---- the CPU ---- */

uint64_t tsc_freq;
u_int cpu_feature, cpu_feature2, cpu_stdext_feature, cpu_id, cpu_vendor_id, cpu_clflush_line_size = 64;

static void cpu_init(void *arg)
{
    u_int r[4];
    (void)arg;
    do_cpuid(0, r);
    cpu_vendor_id = r[1] == 0x756e6547 ? CPU_VENDOR_INTEL : r[1] == 0x68747541 ? CPU_VENDOR_AMD : 0;
    do_cpuid(1, r);
    cpu_id = r[0];
    cpu_feature = r[3];
    cpu_feature2 = r[2];
    cpu_clflush_line_size = ((r[1] >> 8) & 0xff) * 8;
    cpuid_count(7, 0, r);
    cpu_stdext_feature = r[1];
    /* the TSC's rate (i915 sizes its LLC use by the CPU's clock): counted
       over 20 ms of the host's clock */
    long long t0 = hc_now_ns();
    uint64_t c0 = rdtsc();
    while (hc_now_ns() - t0 < 20000000)
        ;
    tsc_freq = (rdtsc() - c0) * 1000000000ULL / (uint64_t)(hc_now_ns() - t0);
}
SYSINIT(rainyday_cpu, SI_SUB_CPU, SI_ORDER_FIRST, cpu_init, NULL);

/* the kernel's FPU use: a process's is always there */
void fpu_kern_enter(struct thread *td, struct fpu_kern_ctx *ctx, u_int flags) { (void)td; (void)ctx; (void)flags; }
int fpu_kern_leave(struct thread *td, struct fpu_kern_ctx *ctx) { (void)td; (void)ctx; return 0; }

struct domainset domainset_prefer[MAXMEMDOM], domainset_roundrobin;
int cpuset_setthread(lwpid_t id, cpuset_t *set) { (void)id; (void)set; return 0; }
void smp_no_rendezvous_barrier(void *arg) { (void)arg; }
void smp_rendezvous(void (*setup)(void *), void (*action)(void *), void (*teardown)(void *), void *arg)
{
    if (setup && setup != smp_no_rendezvous_barrier)
        setup(arg);
    if (action)
        action(arg);
    if (teardown && teardown != smp_no_rendezvous_barrier)
        teardown(arg);
}

/* ---- rmlocks: sx ---- */

void rm_init_flags(struct rmlock *rm, const char *name, int opts)
{
    (void)opts;
    memset(rm, 0, sizeof *rm);
    rm->lock_object.lo_name = name;
    sx_init_flags(&rm->rm_lock_sx, name, SX_RECURSE);
}

void rm_destroy(struct rmlock *rm) { sx_destroy(&rm->rm_lock_sx); }
void _rm_wlock_debug(struct rmlock *rm, const char *file, int line) { (void)file; (void)line; sx_xlock(&rm->rm_lock_sx); }
void _rm_wunlock_debug(struct rmlock *rm, const char *file, int line) { (void)file; (void)line; sx_xunlock(&rm->rm_lock_sx); }
int _rm_rlock_debug(struct rmlock *rm, struct rm_priotracker *t, int trylock, const char *file, int line)
{
    (void)t; (void)file; (void)line;
    if (trylock)
        return sx_try_slock(&rm->rm_lock_sx);
    sx_slock(&rm->rm_lock_sx);
    return 1;
}
void _rm_runlock_debug(struct rmlock *rm, struct rm_priotracker *t, const char *file, int line)
{
    (void)t; (void)file; (void)line;
    sx_sunlock(&rm->rm_lock_sx);
}
void rms_init(struct rmslock *rms, const char *name) { (void)rms; (void)name; panic("rms_init: no rmslocks here"); }
void rms_destroy(struct rmslock *rms) { (void)rms; }

/* ---- epochs: the network's (net_epoch_preempt) is only named ---- */

epoch_t net_epoch_preempt;
void _epoch_enter_preempt(epoch_t epoch, epoch_tracker_t et EPOCH_FILE_LINE) { (void)epoch; (void)et; }
void _epoch_exit_preempt(epoch_t epoch, epoch_tracker_t et EPOCH_FILE_LINE) { (void)epoch; (void)et; }

/* ---- software interrupts ---- */

struct swi {
    driver_intr_t *handler;
    void *arg;
    volatile int pending;
};

static void swi_thread(void *arg)
{
    struct swi *s = arg;
    for (;;) {
        while (!atomic_readandclear_int((volatile u_int *)&s->pending))
            hc_wait(&s->pending, 0, -1);
        s->handler(s->arg);
    }
}

int swi_add(struct intr_event **eventp, const char *name, driver_intr_t handler, void *arg, int pri,
            enum intr_type flags, void **cookiep)
{
    (void)eventp; (void)pri; (void)flags;
    struct swi *s = hc_malloc(sizeof *s);
    if (!s)
        return ENOMEM;
    s->handler = handler;
    s->arg = arg;
    s->pending = 0;
    if (cookiep)
        *cookiep = s;
    kthread_add(swi_thread, s, NULL, NULL, 0, 0, "swi %s", name);
    return 0;
}

void swi_sched(void *cookie, int flags)
{
    struct swi *s = cookie;
    (void)flags;
    atomic_store_rel_int((volatile u_int *)&s->pending, 1);
    hc_wake(&s->pending, 1);
}

/* the boot's interrupt hooks: we are booted */
void config_intrhook_oneshot(ich_func_t func, void *arg) { func(arg); }

/* ---- processes, credentials: one process, no one to check against ---- */

struct proc *initproc = &proc0;
struct sx proctree_lock;
SX_SYSINIT(proctree_sx, &proctree_lock, "proctree");
void kern_yield(int prio) { (void)prio; hc_yield(); }
int securelevel_gt(struct ucred *cr, int level) { (void)cr; (void)level; return 0; }
void sess_hold(struct session *s) { (void)s; }
void sess_release(struct session *s) { (void)s; }
void pwd_ensure_dirs(void) {}
struct vnode *rootvnode;
uma_zone_t namei_zone;
int kcmp_cmp(uintptr_t a, uintptr_t b) { return a < b ? 1 : a > b ? 2 : 0; }

void vpanic(const char *fmt, va_list ap)
{
    static char b[512];
    vsnprintf(b, sizeof b, fmt, ap);
    hc_panic(b);
}

int eventratecheck(struct timeval *lasttime, int *cureps, int maxeps)
{
    (void)lasttime; (void)cureps; (void)maxeps;
    return 1;
}

void explicit_bzero(void *b, size_t n)
{
    memset(b, 0, n);
    __asm__ __volatile__("" : : "r"(b) : "memory");
}

/* entropy: none taken from a driver */
u_int hc_source_mask;
void random_harvest_direct_(const void *p, u_int n, enum random_entropy_source s) { (void)p; (void)n; (void)s; }

/* counters: one CPU, a word as zpcpu memory (an offset from the one pcpu:
   fbsd/machine/pcpu.h's zpcpu_* in C) */
counter_u64_t counter_u64_alloc(int flags)
{
    void *p = malloc(sizeof(uint64_t), M_DEVBUF, (flags & M_WAITOK) | M_ZERO);
    return p ? zpcpu_base_to_offset(p) : NULL;
}
void counter_u64_free(counter_u64_t c) { if (c) free(zpcpu_offset_to_base(c), M_DEVBUF); }
int sysctl_handle_counter_u64(SYSCTL_HANDLER_ARGS)
{
    uint64_t v = *zpcpu_get(*(counter_u64_t *)arg1);
    return sysctl_handle_64(oidp, &v, 0, req);
}

/* ---- modules, hints, fail points: none ---- */

/* a "module" asked for is a firmware image (subr_firmware's loadimage:
   the only caller): the host's file of that name (GPU_FIRMWARE, default
   /lib/firmware: "radeon/bonaire_mc.bin"), registered as firmware(9)
   would have it from a module. The file stays loaded. */
static int fw_token;

int linker_reference_module(const char *modname, struct mod_depend *verinfo, linker_file_t *result)
{
    (void)verinfo;
    size_t len;
    void *data = hc_firmware(modname, &len);
    if (!data)
        return ENOENT;
    if (!firmware_register(modname, data, len, 0, NULL)) {
        hc_free(data);
        return ENOENT;
    }
    if (bootverbose)
        printf("firmware: %s, %zu bytes, from the host\n", modname, len);
    *result = (linker_file_t)&fw_token;
    return 0;
}
int linker_release_module(const char *modname, struct mod_depend *verinfo, linker_file_t lf)
{
    (void)modname; (void)verinfo; (void)lf;
    return 0;
}
void *preload_fetch_addr(caddr_t mod) { (void)mod; return NULL; }
size_t preload_fetch_size(caddr_t mod) { (void)mod; return 0; }
caddr_t preload_search_info(caddr_t mod, int inf) { (void)mod; (void)inf; return NULL; }
caddr_t preload_search_next_name(caddr_t base) { (void)base; return NULL; }
enum fail_point_return_code fail_point_eval_nontrivial(struct fail_point *fp, int *ret)
{
    (void)fp; (void)ret;
    return FAIL_POINT_RC_CONTINUE;
}
int fail_point_sysctl(SYSCTL_HANDLER_ARGS) { (void)oidp; (void)arg1; (void)arg2; (void)req; return ENXIO; }
int fail_point_sysctl_status(SYSCTL_HANDLER_ARGS) { (void)oidp; (void)arg1; (void)arg2; (void)req; return ENXIO; }
void devctl_notify(const char *system, const char *subsystem, const char *type, const char *data)
{
    (void)system; (void)subsystem; (void)type; (void)data;
}

/* ---- user memory: the calling thread's client's, through its hook ---- */

int copyin(const void *uaddr, void *kaddr, size_t len)
{
    struct bsd_tdx *x = bsd_tdx(curthread);
    return x->uaccess ? x->uaccess(x->uctx, (void *)(uintptr_t)uaddr, kaddr, len, 0) : EFAULT;
}

int copyout(const void *kaddr, void *uaddr, size_t len)
{
    struct bsd_tdx *x = bsd_tdx(curthread);
    return x->uaccess ? x->uaccess(x->uctx, uaddr, (void *)(uintptr_t)kaddr, len, 1) : EFAULT;
}


int copyinstr(const void *uaddr, void *kaddr, size_t len, size_t *done)
{
    char *k = kaddr;
    const char *u = uaddr;
    for (size_t i = 0; i < len; i++) {
        int e = copyin(u + i, k + i, 1);
        if (e)
            return e;
        if (!k[i]) {
            if (done)
                *done = i + 1;
            return 0;
        }
    }
    return ENAMETOOLONG;
}

int subyte(volatile void *base, int byte)
{
    char c = (char)byte;
    return copyout(&c, (void *)(uintptr_t)base, 1) ? -1 : 0;
}

int suword64(volatile void *base, int64_t word)
{
    return copyout(&word, (void *)(uintptr_t)base, sizeof word) ? -1 : 0;
}

void rm_init(struct rmlock *rm, const char *name) { rm_init_flags(rm, name, 0); }
int rm_wowned(const struct rmlock *rm) { return sx_xlocked(&rm->rm_lock_sx); }
void rm_sysinit(const void *arg)
{
    const struct rm_args *a = arg;
    rm_init_flags(a->ra_rm, a->ra_desc, a->ra_flags);
}
