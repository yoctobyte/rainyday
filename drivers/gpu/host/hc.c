/* drivers/gpu: the hypercalls on glibc (host/hc.h) */
#define _GNU_SOURCE
#include "hc.h"
#include <errno.h>
#include <linux/futex.h>
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

void *hc_malloc(size_t n) { return malloc(n ? n : 1); }
void *hc_realloc(void *p, size_t n) { return realloc(p, n ? n : 1); }
void hc_free(void *p) { free(p); }
size_t hc_usable(const void *p) { return p ? malloc_usable_size((void *)p) : 0; }

void *hc_aligned(size_t align, size_t n)
{
    void *p = 0;
    if (align < sizeof(void *))
        align = sizeof(void *);
    return posix_memalign(&p, align, n ? n : 1) == 0 ? p : 0;
}

struct start { void (*fn)(void *); void *arg; };

static void *trampoline(void *a)
{
    struct start s = *(struct start *)a;
    free(a);
    s.fn(s.arg);
    return 0;
}

int hc_thread(void (*fn)(void *), void *arg)
{
    struct start *s = malloc(sizeof *s);
    pthread_t t;
    pthread_attr_t at;
    if (!s)
        return -1;
    s->fn = fn;
    s->arg = arg;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 1 << 20);
    int r = pthread_create(&t, &at, trampoline, s);
    pthread_attr_destroy(&at);
    if (r) {
        free(s);
        return -1;
    }
    return 0;
}

void hc_yield(void) { sched_yield(); }

int hc_ncpus(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : n > 64 ? 64 : (int)n;
}

/* the machine's RAM in pages (FreeBSD's physmem, Linux's totalram_pages:
   i915 sizes its system memory region by it, and refuses objects larger) */
long hc_physmem_pages(void)
{
    long n = sysconf(_SC_PHYS_PAGES);
    return n > 0 ? n : 0;
}

int hc_wait(volatile int *addr, int val, long long timeout_ns)
{
    struct timespec ts, *tp = 0;
    if (timeout_ns >= 0) {
        ts.tv_sec = timeout_ns / 1000000000;
        ts.tv_nsec = timeout_ns % 1000000000;
        tp = &ts;
    }
    long r = syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, val, tp, 0, 0);
    return r < 0 && errno == ETIMEDOUT ? 1 : 0;
}

void hc_wake(volatile int *addr, int n)
{
    syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, n < 0 ? 0x7FFFFFFF : n, 0, 0, 0);
}

long long hc_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000000 + t.tv_nsec;
}

long long hc_realtime_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (long long)t.tv_sec * 1000000000 + t.tv_nsec;
}

void hc_write(const char *s, size_t n)
{
    while (n) {
        ssize_t k = write(2, s, n);
        if (k <= 0)
            return;
        s += k;
        n -= (size_t)k;
    }
}

void hc_panic(const char *msg)
{
    fprintf(stderr, "drm: panic: %s\n", msg);
    abort();
}

const char *hc_getenv(const char *name) { return getenv(name); }

/* ---- device memory: the regions the PCI side registers (a VFIO
   device's BARs: its fd, the region's offset, and the offset of its
   write-combining alias, or -1) ---- */

#include <sys/mman.h>

struct devregion { unsigned long long pa, len; int fd; long long off, wcoff; void *mem; };
static struct devregion regions[32];
static int nregions;
static pthread_mutex_t rlock = PTHREAD_MUTEX_INITIALIZER;

/* a region that is memory of ours (a ROM's copy): mapped as itself, read-only by convention */
int hc_devregion_add_mem(unsigned long long pa, unsigned long long len, void *mem)
{
    pthread_mutex_lock(&rlock);
    int ok = nregions < 32;
    if (ok)
        regions[nregions++] = (struct devregion){ pa, len, -1, 0, -1, mem };
    pthread_mutex_unlock(&rlock);
    return ok ? 0 : -1;
}

int hc_devregion_add(unsigned long long pa, unsigned long long len, int fd, long long off, long long wcoff)
{
    pthread_mutex_lock(&rlock);
    int ok = nregions < 32;
    if (ok)
        regions[nregions++] = (struct devregion){ pa, len, fd, off, wcoff, 0 };
    pthread_mutex_unlock(&rlock);
    return ok ? 0 : -1;
}

/* the mappings hc_mapdev made, by address: which descriptor and offset
   (a buffer object's mapping in VRAM, named to the kernel for a client's
   mmap: DRIHOST_MAP_VFIO) */
struct devmapping { char *va; size_t len; int fd; long long off; };
static struct devmapping maps[256];
static int nmaps;

static void map_note(void *va, size_t len, int fd, long long off)
{
    pthread_mutex_lock(&rlock);
    if (nmaps < 256)
        maps[nmaps++] = (struct devmapping){ va, len, fd, off };
    pthread_mutex_unlock(&rlock);
}

int hc_dev_where(const void *va, size_t len, int *fd, long long *off)
{
    int r = -1;
    pthread_mutex_lock(&rlock);
    for (int i = 0; i < nmaps; i++)
        if ((const char *)va >= maps[i].va && (const char *)va + len <= maps[i].va + maps[i].len) {
            *fd = maps[i].fd;
            *off = maps[i].off + ((const char *)va - maps[i].va);
            r = 0;
            break;
        }
    pthread_mutex_unlock(&rlock);
    return r;
}

/* the gate's region holding [pa, pa+len), as its write-combining alias:
   0 and its descriptor and offset there, or -1 (none, or no alias) */
int hc_dev_region_wc(unsigned long long pa, size_t len, int *fd, long long *off)
{
    int r = -1;
    pthread_mutex_lock(&rlock);
    for (int i = 0; i < nregions; i++)
        if (!regions[i].mem && regions[i].wcoff >= 0 && pa >= regions[i].pa &&
            pa + len <= regions[i].pa + regions[i].len) {
            *fd = regions[i].fd;
            *off = regions[i].wcoff + (long long)(pa - regions[i].pa);
            r = 0;
            break;
        }
    pthread_mutex_unlock(&rlock);
    return r;
}

void *hc_mapdev(unsigned long long pa, size_t len, int wc)
{
    struct devregion r = { 0 };
    int found = 0;
    pthread_mutex_lock(&rlock);
    for (int i = 0; i < nregions; i++)
        if (pa >= regions[i].pa && pa + len <= regions[i].pa + regions[i].len) {
            r = regions[i];
            found = 1;
            break;
        }
    pthread_mutex_unlock(&rlock);
    if (!found) {
        if (hc_getenv("GPU_VERBOSE"))
            fprintf(stderr, "hc_mapdev: %#llx+%#zx: in no device region (%d)\n", pa, len, nregions);
        return 0;
    }
    if (r.mem)
        return (char *)r.mem + (pa - r.pa);
    long long base = (wc && r.wcoff >= 0) ? r.wcoff : r.off;
    long long at = base + (long long)(pa - r.pa);
    void *va = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, r.fd, at);
    if (va == MAP_FAILED && base != r.off) {   /* (no write-combining alias: Linux's VFIO) */
        at = r.off + (long long)(pa - r.pa);
        va = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, r.fd, at);
    }
    if (va != MAP_FAILED)
        map_note(va, len, r.fd, at);
    if (va == MAP_FAILED && hc_getenv("GPU_VERBOSE"))
        fprintf(stderr, "hc_mapdev: %#llx+%#zx: mmap fd %d at %#llx: %s\n", pa, len, r.fd,
                base + (long long)(pa - r.pa), strerror(errno));
    return va == MAP_FAILED ? 0 : va;
}

void hc_unmapdev(void *va, size_t len)
{
    pthread_mutex_lock(&rlock);
    for (int i = 0; i < nregions; i++)
        if (regions[i].mem && (char *)va >= (char *)regions[i].mem &&
            (char *)va < (char *)regions[i].mem + regions[i].len) {
            pthread_mutex_unlock(&rlock);
            return;                     /* (a copy: stays) */
        }
    for (int i = 0; i < nmaps; i++)
        if (maps[i].va == va) {
            maps[i] = maps[--nmaps];
            break;
        }
    pthread_mutex_unlock(&rlock);
    munmap(va, len);
}

/* ---- memfds: GEM buffer objects' memory (shared with clients by fd) ---- */

/* memfds made here, by address (hc_memfd_where: a client's mmap of an
   object whose memory is one: drivers/gpu/kern/vm.c's anonymous objects) */
#define NMEMFD 8192
static struct { void *va; size_t len; int fd; } memfds[NMEMFD];
static int nmemfds;
static pthread_mutex_t mflock = PTHREAD_MUTEX_INITIALIZER;

static void memfd_note(int fd, void *va, size_t len)
{
    pthread_mutex_lock(&mflock);
    if (nmemfds < NMEMFD)
        memfds[nmemfds++] = (typeof(memfds[0])){ va, len, fd };
    pthread_mutex_unlock(&mflock);
}

static void memfd_forget(void *va)
{
    pthread_mutex_lock(&mflock);
    for (int i = 0; i < nmemfds; i++)
        if (memfds[i].va == va) {
            memfds[i] = memfds[--nmemfds];
            break;
        }
    pthread_mutex_unlock(&mflock);
}

int hc_memfd_where(const void *va, size_t len, int *fd, long long *off)
{
    int r = -1;
    pthread_mutex_lock(&mflock);
    for (int i = 0; i < nmemfds; i++)
        if ((const char *)va >= (char *)memfds[i].va && (const char *)va + len <= (char *)memfds[i].va + memfds[i].len) {
            *fd = memfds[i].fd;
            *off = (const char *)va - (char *)memfds[i].va;
            r = 0;
            break;
        }
    pthread_mutex_unlock(&mflock);
    return r;
}

int hc_memfd(size_t len, void **va)
{
    int fd = memfd_create("gem", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
        return -1;
    if (ftruncate(fd, (off_t)len) < 0) {
        close(fd);
        return -1;
    }
    void *m = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) {
        close(fd);
        return -1;
    }
    *va = m;
    memfd_note(fd, m, len);
    return fd;
}

void hc_memfd_free(int fd, void *va, size_t len)
{
    if (va)
        memfd_forget(va);
    if (va)
        munmap(va, len);
    if (fd >= 0)
        close(fd);
}

/* ---- firmware images: files under GPU_FIRMWARE (default /lib/firmware) ---- */

void *hc_firmware(const char *name, size_t *len)
{
    const char *dir = getenv("GPU_FIRMWARE");
    char path[512];
    if (!name[0] || strstr(name, ".."))
        return 0;
    snprintf(path, sizeof path, "%s/%s", dir ? dir : "/lib/firmware", name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "drmhost: firmware missing: %s\n", name);     /* (rainyday-gpud reads this) */
        return 0;
    }
    void *data = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long n = ftell(f);
        if (n > 0 && n <= (64 << 20) && fseek(f, 0, SEEK_SET) == 0 && (data = malloc((size_t)n))) {
            if (fread(data, 1, (size_t)n, f) == (size_t)n)
                *len = (size_t)n;
            else {
                free(data);
                data = 0;
            }
        }
    }
    fclose(f);
    return data;
}
