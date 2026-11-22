/* drivers/gpu: the kernel side with a driver (bochs), on the gated PCI
   device, driven in-process as a client would through /dev/dri-host: open
   the card, VERSION, GETRESOURCES, GETCONNECTOR, a dumb buffer, ADDFB,
   MAP_DUMB (its memfd mapped here), four bars painted, SETCRTC. Then it
   holds the picture GPU_HOLD seconds (default 6) for QEMU's screendump,
   and says so on stdout:
     gpu: shown WxH   the picture is up (tools/gputest.sh dumps the screen)
     gpu: done        exit 0
   Everything is "gpu: ..." on stdout; failures "gpu: FAIL ...", exit 1.

   The ioctl shim is FreeBSD's sys_ioctl and what the bridge will do: the
   Linux ioctl number (libdrm's) to FreeBSD's (the same but the direction
   bits: Linux's write 1 and read 2 at bit 30 are FreeBSD's IOC_IN at bit
   31 and IOC_OUT at 30), the argument copied in, the call, copied out.
   Nested pointers (GETRESOURCES' arrays) the kernel side reaches through
   the uaccess hook: here, this process's own memory. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <signal.h>
#include <execinfo.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

void bsd_init(void);
void bsd_dev_names(const char *prefix, void (*fn)(void *arg, const char *name), void *arg);
int bsd_pci_attach(const char **why);
int bsd_dev_open(const char *name, int fflags, void **fpp, int (*ua)(void *, void *, void *, size_t, int), void *uctx);
int bsd_file_ioctl(void *fp, unsigned long cmd, void *data, int (*ua)(void *, void *, void *, size_t, int), void *uctx);
void bsd_file_close(void *fp);
int bsd_file_memfd(void *fp, unsigned long long offset, int *fd, size_t *len);
int bsd_file_vmap(void *fp, unsigned long long offset, void **va, size_t *len);
void *pmap_mapdev(unsigned long pa, unsigned long size);

#define B_FREAD 0x0001
#define B_FWRITE 0x0002

static int fails;
#define FAIL(...) (printf("gpu: FAIL " __VA_ARGS__), putchar('\n'), fails++)

/* the client's memory: this process's (out: kernel to client) */
static int ua_self(void *ctx, void *uaddr, void *kaddr, size_t len, int out)
{
    (void)ctx;
    if (!uaddr)
        return 14;                       /* EFAULT */
    if (out)
        memcpy(uaddr, kaddr, len);
    else
        memcpy(kaddr, uaddr, len);
    return 0;
}

/* Linux's ioctl number to FreeBSD's */
static unsigned long bsd_cmd(unsigned long lc, size_t *len, int *in, int *out)
{
    unsigned dir = (lc >> 30) & 3, size = (lc >> 16) & 0x3fff;
    *len = size;
    *in = dir & 1;
    *out = (dir & 2) != 0;
    unsigned long b = lc & 0xffff;
    b |= (unsigned long)(size & 0x1fff) << 16;
    b |= dir == 0 ? 0x20000000ul : 0;   /* IOC_VOID */
    b |= *in ? 0x80000000ul : 0;        /* IOC_IN */
    b |= *out ? 0x40000000ul : 0;       /* IOC_OUT */
    return b;
}

/* 0, or an errno (FreeBSD's: the same numbers as Linux's for these) */
static int xioctl(void *fp, unsigned long lc, void *arg)
{
    size_t len;
    int in, out;
    unsigned long cmd = bsd_cmd(lc, &len, &in, &out);
    unsigned char kbuf[8192];
    if (len > sizeof kbuf)
        return 22;
    memset(kbuf, 0, len);
    if (in)
        memcpy(kbuf, arg, len);
    int e = bsd_file_ioctl(fp, cmd, len ? kbuf : arg, ua_self, NULL);
    if (!e && out)
        memcpy(arg, kbuf, len);
    return e;
}

static void show(void *arg, const char *name)
{
    char *card = arg;
    if (!card[0] && strncmp(name, "dri/card", 8) == 0)
        snprintf(card, 64, "%s", name);
}

/* a crash: where (addresses; addr2line -e gputest resolves them) */
static void crashed(int sig)
{
    void *pc[48];
    int n = backtrace(pc, 48);
    dprintf(2, "gpu: signal %d, backtrace:\n", sig);
    for (int i = 0; i < n; i++)
        dprintf(2, "gpu:   %p\n", pc[i]);
    signal(sig, SIG_DFL);
    raise(sig);
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    signal(SIGABRT, crashed);
    signal(SIGSEGV, crashed);
    bsd_init();
    const char *why = "?";
    int e = bsd_pci_attach(&why);
    if (e) {
        printf("gpu: FAIL no device: %s (%d)\n", why, e);
        return 1;
    }
    char card[64] = "";
    bsd_dev_names("", show, card);
    if (!card[0]) {
        FAIL("no dri/card: the driver did not attach");
        return 1;
    }
    void *fp;
    if ((e = bsd_dev_open(card, B_FREAD | B_FWRITE, &fp, ua_self, NULL))) {
        printf("gpu: FAIL open %s: %d\n", card, e);
        return 1;
    }
    printf("gpu: opened %s\n", card);

    char name[64] = "", date[64] = "", desc[128] = "";
    struct drm_version v = { .name = name, .name_len = sizeof name - 1, .date = date, .date_len = sizeof date - 1,
                             .desc = desc, .desc_len = sizeof desc - 1 };
    if ((e = xioctl(fp, DRM_IOCTL_VERSION, &v)))
        FAIL("VERSION: %d", e);
    else
        printf("gpu: driver %s %d.%d.%d (%s)\n", name, v.version_major, v.version_minor, v.version_patchlevel, desc);

    struct drm_mode_card_res res = { 0 };
    if ((e = xioctl(fp, DRM_IOCTL_MODE_GETRESOURCES, &res))) {
        FAIL("GETRESOURCES: %d", e);
        return 1;
    }
    uint32_t crtcs[8], conns[8], encs[8], fbs[8];
    if (res.count_crtcs > 8 || res.count_connectors > 8 || res.count_encoders > 8 || res.count_fbs > 8) {
        FAIL("GETRESOURCES: too many");
        return 1;
    }
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.connector_id_ptr = (uintptr_t)conns;
    res.encoder_id_ptr = (uintptr_t)encs;
    res.fb_id_ptr = (uintptr_t)fbs;
    if ((e = xioctl(fp, DRM_IOCTL_MODE_GETRESOURCES, &res)) || !res.count_crtcs || !res.count_connectors) {
        FAIL("GETRESOURCES: %d, %u crtcs, %u connectors", e, res.count_crtcs, res.count_connectors);
        return 1;
    }
    printf("gpu: %u crtcs, %u connectors, %u encoders, max %ux%u\n", res.count_crtcs, res.count_connectors,
           res.count_encoders, res.max_width, res.max_height);

    /* the first connector with a monitor on it (a card has several) */
    struct drm_mode_modeinfo modes[64];
    struct drm_mode_get_connector c;
    unsigned ci;
    for (ci = 0; ci < res.count_connectors; ci++) {
        c = (struct drm_mode_get_connector){ .connector_id = conns[ci] };
        if ((e = xioctl(fp, DRM_IOCTL_MODE_GETCONNECTOR, &c))) {
            FAIL("GETCONNECTOR %u: %d", conns[ci], e);
            return 1;
        }
        printf("gpu: connector %u: type %u, %s, %u modes\n", c.connector_id, c.connector_type,
               c.connection == 1 ? "connected" : c.connection == 2 ? "disconnected" : "unknown", c.count_modes);
        if (c.connection == 1 && c.count_modes)
            break;
    }
    if (ci == res.count_connectors) {
        FAIL("no connector with a monitor");
        return 1;
    }
    if (c.count_modes > 64)
        c.count_modes = 64;
    c.modes_ptr = (uintptr_t)modes;
    c.count_props = 0;
    c.count_encoders = 0;
    if ((e = xioctl(fp, DRM_IOCTL_MODE_GETCONNECTOR, &c)) || !c.count_modes) {
        FAIL("GETCONNECTOR: %d, %u modes, connection %u", e, c.count_modes, c.connection);
        return 1;
    }
    int m = 0;
    for (unsigned i = 0; i < c.count_modes; i++)
        if (modes[i].type & DRM_MODE_TYPE_PREFERRED) {
            m = (int)i;
            break;
        }
    unsigned w = modes[m].hdisplay, h = modes[m].vdisplay;
    printf("gpu: connector %u: %u modes, using %s (%ux%u@%u)\n", c.connector_id, c.count_modes, modes[m].name, w, h,
           modes[m].vrefresh);

    struct drm_mode_create_dumb cd = { .width = w, .height = h, .bpp = 32 };
    if ((e = xioctl(fp, DRM_IOCTL_MODE_CREATE_DUMB, &cd))) {
        FAIL("CREATE_DUMB: %d", e);
        return 1;
    }
    struct drm_mode_fb_cmd fb = { .width = w, .height = h, .pitch = cd.pitch, .bpp = 32, .depth = 24, .handle = cd.handle };
    if ((e = xioctl(fp, DRM_IOCTL_MODE_ADDFB, &fb))) {
        FAIL("ADDFB: %d", e);
        return 1;
    }
    struct drm_mode_map_dumb md = { .handle = cd.handle };
    if ((e = xioctl(fp, DRM_IOCTL_MODE_MAP_DUMB, &md))) {
        FAIL("MAP_DUMB: %d", e);
        return 1;
    }
    int mfd;
    size_t mlen;
    uint8_t *px;
    int mapped = 0;                     /* (1: our own mmap of a memfd, to undo) */
    if ((e = bsd_file_memfd(fp, md.offset, &mfd, &mlen)) == 0) {
        /* the client's mapping: its own of the same memfd */
        px = mmap(0, mlen, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
        if (px == MAP_FAILED) {
            FAIL("mmap the memfd: %d", errno);
            return 1;
        }
        mapped = 1;
        printf("gpu: buffer mapped from its memfd\n");
    } else {
        /* a driver's own object (radeon's, in VRAM): its kernel-side mapping */
        void *va;
        if ((e = bsd_file_vmap(fp, md.offset, &va, &mlen))) {
            FAIL("no mapping for offset %llx: %d", (unsigned long long)md.offset, e);
            return 1;
        }
        px = va;
        printf("gpu: buffer mapped by the driver (its vmap)\n");
    }
    if (mlen < (size_t)cd.pitch * h) {
        FAIL("buffer %zu bytes, %zu needed", mlen, (size_t)cd.pitch * h);
        return 1;
    }
    /* four bars: red, green, blue, white (XRGB8888) */
    static const uint32_t bar[4] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff };
    for (unsigned y = 0; y < h; y++) {
        uint32_t *row = (uint32_t *)(px + (size_t)y * cd.pitch);
        for (unsigned x = 0; x < w; x++)
            row[x] = bar[x * 4 / w];
    }
    printf("gpu: dumb buffer %u, %llu bytes, pitch %u, fb %u, painted\n", cd.handle, (unsigned long long)cd.size,
           cd.pitch, fb.fb_id);

    uint32_t conn = c.connector_id;
    struct drm_mode_crtc sc = { .crtc_id = crtcs[0], .fb_id = fb.fb_id, .set_connectors_ptr = (uintptr_t)&conn,
                                .count_connectors = 1, .mode = modes[m], .mode_valid = 1 };
    if ((e = xioctl(fp, DRM_IOCTL_MODE_SETCRTC, &sc))) {
        FAIL("SETCRTC: %d", e);
        return 1;
    }
    /* the shadow-plane copy happens on commit and on dirty: tell it the
       whole buffer changed (as a client that painted after SETCRTC does) */
    struct drm_mode_fb_dirty_cmd dirty = { .fb_id = fb.fb_id };
    if ((e = xioctl(fp, DRM_IOCTL_MODE_DIRTYFB, &dirty)) && e != 38 && e != 78)
        FAIL("DIRTYFB: %d", e);
    printf("gpu: shown %ux%u\n", w, h);
    /* GPU_REGS=PA (a radeon's register BAR): what the CRTCs scan, and what
       is there, against what we painted */
    if (getenv("GPU_REGS")) {
        unsigned long rpa = strtoul(getenv("GPU_REGS"), 0, 0);
        unsigned long vram = getenv("GPU_VRAM") ? strtoul(getenv("GPU_VRAM"), 0, 0) : 0xc0000000ul;
        volatile uint32_t *r = pmap_mapdev(rpa, 0x40000);
        uint32_t *p32 = (uint32_t *)px;
        printf("gpu: readback %08x %08x %08x %08x (want %08x %08x %08x %08x)\n", p32[(h / 2) * (cd.pitch / 4) + w / 8],
               p32[(h / 2) * (cd.pitch / 4) + 3 * w / 8], p32[(h / 2) * (cd.pitch / 4) + 5 * w / 8],
               p32[(h / 2) * (cd.pitch / 4) + 7 * w / 8], bar[0], bar[1], bar[2], bar[3]);
        printf("gpu: MC_VM_FB_LOCATION %08x HDP_NONSURFACE_BASE %08x CONFIG_MEMSIZE %08x\n", r[0x2024 / 4],
               r[0x2c04 / 4], r[0x5428 / 4]);
        static const unsigned off[6] = { 0, 0xc00, 0x9800, 0xa400, 0xb000, 0xbc00 };
        for (int i = 0; i < 6; i++) {
            unsigned o = off[i] / 4;
            /* (evergreen_reg.h: GRPH_* at 0x68xx, CRTC_* at 0x6exx) */
            uint32_t crtc = r[0x6e70 / 4 + o], blank = r[0x6e74 / 4 + o], en = r[0x6800 / 4 + o], ctl = r[0x6804 / 4 + o];
            uint32_t lo = r[0x6810 / 4 + o], hi = r[0x681c / 4 + o], pitch = r[0x6818 / 4 + o];
            uint32_t xe = r[0x6834 / 4 + o], ye = r[0x6838 / 4 + o], upd = r[0x6844 / 4 + o];
            printf("gpu: crtc%d: CONTROL %08x BLANK %08x GRPH_ENABLE %08x CONTROL %08x surface %08x:%08x pitch %u end %ux%u update %08x\n",
                   i, crtc, blank, en, ctl, hi, lo, pitch, xe, ye, upd);
            if ((crtc & 1) && lo && (unsigned long)lo + cd.pitch * h <= 0x10000000ul) {
                volatile uint32_t *sv = pmap_mapdev(vram + lo, (size_t)cd.pitch * h);
                printf("gpu: crtc%d scans %08x %08x %08x %08x (row %u)\n", i, sv[(h / 2) * (pitch) + w / 8],
                       sv[(h / 2) * pitch + 3 * w / 8], sv[(h / 2) * pitch + 5 * w / 8], sv[(h / 2) * pitch + 7 * w / 8], h / 2);
                printf("gpu: our buffer at %p, theirs mapped at %p\n", (void *)px, (void *)sv);
            }
        }
    }
    const char *hold = getenv("GPU_HOLD");
    sleep(hold ? (unsigned)atoi(hold) : 6);

    struct drm_mode_destroy_dumb dd = { .handle = cd.handle };
    if (mapped)
        munmap(px, mlen);
    xioctl(fp, DRM_IOCTL_MODE_RMFB, &fb.fb_id);
    if ((e = xioctl(fp, DRM_IOCTL_MODE_DESTROY_DUMB, &dd)))
        FAIL("DESTROY_DUMB: %d", e);
    bsd_file_close(fp);
    if (fails)
        return 1;
    printf("gpu: done\n");
    return 0;
}
