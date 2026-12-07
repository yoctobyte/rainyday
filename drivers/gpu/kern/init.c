/* drivers/gpu/kern: the kernel side's start (bsd_init, called once by the
   host side before anything else): FreeBSD's SYSINITs, in the order
   mi_startup runs them (subsystem, then order), which makes the locks
   (SI_SUB_LOCK), starts the clock, and loads the modules (DECLARE_MODULE:
   module_register_init, here straight to the module's MOD_LOAD; the DRM
   core, LinuxKPI and the driver are modules). bsd_fini runs the
   SYSUNINITs, the other way round.

   Also: the sysctl tree's roots (FreeBSD's kern_mib.c has them, with far
   more), and the rest of the small names FreeBSD's kernel defines. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/linker.h>
#include <sys/linker_set.h>
#include <sys/module.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/malloc.h>
#include <sys/sysctl.h>
#include <sys/capsicum.h>
#include <sys/resourcevar.h>
#include <sys/uio.h>
#include <sys/eventfd.h>
#include <vm/vm.h>
#include <vm/vm_page.h>
#include <vm/uma.h>
#include "../host/hc.h"
#include "kern.h"

SET_DECLARE(sysinit_set, struct sysinit);
SET_DECLARE(sysuninit_set, struct sysinit);

static int before(const struct sysinit *a, const struct sysinit *b)
{
    return a->subsystem < b->subsystem || (a->subsystem == b->subsystem && a->order < b->order);
}

/* the set's entries, sorted (stable: the link's order within one rank) */
static struct sysinit **sorted(struct sysinit **start, struct sysinit **stop, size_t *np)
{
    size_t n = stop - start;
    struct sysinit **v = hc_malloc((n ? n : 1) * sizeof *v);
    if (!v)
        hc_panic("bsd_init: no memory");
    for (size_t i = 0; i < n; i++) {
        size_t j = i;
        while (j > 0 && before(start[i], v[j - 1])) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = start[i];
    }
    *np = n;
    return v;
}

void bsd_init(void)
{
    static int done;
    if (done)
        return;
    done = 1;
    extern long physmem;
    physmem = hc_physmem_pages();       /* (before the modules' loads: i915's memory regions are sized by it) */
    extern int bootverbose;
    if (hc_getenv("GPU_VERBOSE"))
        bootverbose = 1;
    size_t n;
    struct sysinit **v = sorted(SET_BEGIN(sysinit_set), SET_LIMIT(sysinit_set), &n);
    for (size_t i = 0; i < n; i++)
        if (v[i]->subsystem != SI_SUB_DUMMY)
            v[i]->func(v[i]->udata);
    hc_free(v);
}

void bsd_fini(void)
{
    size_t n;
    struct sysinit **v = sorted(SET_BEGIN(sysuninit_set), SET_LIMIT(sysuninit_set), &n);
    for (size_t i = n; i-- > 0;)
        if (v[i]->subsystem != SI_SUB_DUMMY)
            v[i]->func(v[i]->udata);
    hc_free(v);
}

void module_register_init(const void *arg)
{
    const moduledata_t *data = arg;
    if (data->evhand) {
        int e = data->evhand(NULL, MOD_LOAD, data->priv);
        if (e)
            printf("module %s: MOD_LOAD error %d\n", data->name, e);
    }
}

/* ---- the sysctl tree's roots ---- */

SYSCTL_ROOT_NODE(0, sysctl, CTLFLAG_RW | CTLFLAG_MPSAFE, 0, "Sysctl internal magic");
SYSCTL_ROOT_NODE(CTL_KERN, kern, CTLFLAG_RW | CTLFLAG_MPSAFE, 0, "High kernel, proc, limits &c");
SYSCTL_ROOT_NODE(CTL_DEBUG, debug, CTLFLAG_RW | CTLFLAG_MPSAFE, 0, "Debugging");
SYSCTL_ROOT_NODE(CTL_HW, hw, CTLFLAG_RW | CTLFLAG_MPSAFE, 0, "hardware");
SYSCTL_ROOT_NODE(OID_AUTO, compat, CTLFLAG_RW | CTLFLAG_MPSAFE, 0, "Compatibility code");
SYSCTL_ROOT_NODE(OID_AUTO, security, CTLFLAG_RW | CTLFLAG_MPSAFE, 0, "Security");
SYSCTL_NODE(_debug, OID_AUTO, fail_point, CTLFLAG_RW | CTLFLAG_MPSAFE, 0, "fail points");
SYSCTL_NODE(_security, OID_AUTO, bsd, CTLFLAG_RW | CTLFLAG_MPSAFE, 0, "BSD security policy");

/* ---- the rest ---- */

bool scheduler_stopped;
uintptr_t dpcpu_off[MAXCPU];            /* (0: the set itself is CPU 0's) */
linker_file_t __this_linker_file;
const cap_rights_t cap_no_rights;
MALLOC_DEFINE(M_IOV, "iov", "large iov's");
size_t iosize_max(void) { return SSIZE_MAX; }
size_t devfs_iosize_max(void) { return SSIZE_MAX; }
rlim_t lim_max(struct thread *td, int which) { (void)td; (void)which; return RLIM_INFINITY; }
void maybe_yield(void) {}

int linuxkpi_skip_ddb;
int linux_alloc_current_noop(struct thread *td, int flags) { (void)td; (void)flags; return 0; }
int (*lkpi_alloc_current)(struct thread *, int) = linux_alloc_current_noop;

/* user words: copyin, copyout */
int fueword(volatile const void *base, long *val) { return copyin((const void *)(uintptr_t)base, val, sizeof *val) ? -1 : 0; }
int fueword32(volatile const void *base, int32_t *val) { return copyin((const void *)(uintptr_t)base, val, sizeof *val) ? -1 : 0; }
int fueword64(volatile const void *base, int64_t *val) { return copyin((const void *)(uintptr_t)base, val, sizeof *val) ? -1 : 0; }
int suword(volatile void *base, long word) { return copyout(&word, (void *)(uintptr_t)base, sizeof word) ? -1 : 0; }
int casueword32(volatile uint32_t *base, uint32_t oldval, uint32_t *oldvalp, uint32_t newval)
{
    (void)base; (void)oldval; (void)oldvalp; (void)newval;
    return -1;
}
int casueword(volatile u_long *p, u_long oldval, u_long *oldvalp, u_long newval)
{
    (void)p; (void)oldval; (void)oldvalp; (void)newval;
    return -1;
}

/* pages to and from a uio: the direct map */
int uiomove_fromphys(vm_page_t ma[], vm_offset_t offset, int n, struct uio *uio)
{
    while (n > 0 && uio->uio_resid) {
        vm_offset_t pg = offset >> PAGE_SHIFT, off = offset & PAGE_MASK;
        int cnt = MIN(n, (int)(PAGE_SIZE - off));
        int e = uiomove((char *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(ma[pg])) + off, cnt, uio);
        if (e)
            return e;
        offset += cnt;
        n -= cnt;
    }
    return 0;
}

uma_zone_t uma_zcache_create(const char *name, int size, uma_ctor ctor, uma_dtor dtor, uma_init zinit,
                             uma_fini zfini, uma_import zimport, uma_release zrelease, void *arg, int flags)
{
    (void)zimport; (void)zrelease; (void)arg;
    return uma_zcreate(name, size, ctor, dtor, zinit, zfini, UMA_ALIGN_PTR, flags);
}

/* Linux eventfds (amdgpu's): none from a client yet */
struct eventfd *eventfd_get(struct file *fp) { (void)fp; return NULL; }
void eventfd_put(struct eventfd *efd) { (void)efd; }
void eventfd_signal(struct eventfd *efd) { (void)efd; }
