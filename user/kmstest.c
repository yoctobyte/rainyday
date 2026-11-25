/* kmstest: a DRM client as any Linux program is one: /dev/dri/card0 (a
   driver served by a process: drivers/gpu's drmhost), its own mmap of a
   dumb buffer, four bars (red, green, blue, white), the mode set; then
   a page flip with an event, waited for with poll and read (DRM's event
   from the driver's side; how long it took: the server's wakeup). Then,
   if the driver is atomic: a commit asked for an out-fence (a sync_file,
   the client's fd: polled, its status read), and a commit given that
   fence as its in-fence, with an out-fence again.
   KMS_HOLD: seconds to keep it shown (8).
   Prints "kms: ..."; "kms: ok" at the end. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>
#include <linux/sync_file.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

static int fails;
#define FAIL(...) (printf("kms: FAIL " __VA_ARGS__), putchar('\n'), fails++)

static int xioctl(int fd, unsigned long cmd, void *arg)
{
    int r;
    do
        r = ioctl(fd, cmd, arg);
    while (r < 0 && (errno == EINTR || errno == EAGAIN));
    return r < 0 ? errno : 0;
}

/* an object's property, by name: its id (0: none) */
static uint32_t prop(int fd, uint32_t obj, uint32_t type, const char *name)
{
    uint32_t ids[64];
    uint64_t vals[64];
    struct drm_mode_obj_get_properties op = { .obj_id = obj, .obj_type = type };
    if (xioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &op) || op.count_props > 64)
        return 0;
    op.props_ptr = (uintptr_t)ids;
    op.prop_values_ptr = (uintptr_t)vals;
    if (xioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &op))
        return 0;
    for (unsigned i = 0; i < op.count_props; i++) {
        struct drm_mode_get_property gp = { .prop_id = ids[i] };
        if (!xioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &gp) && !strcmp(gp.name, name))
            return ids[i];
    }
    return 0;
}

/* a fence's status (1: signaled, 0: not yet, < 0: failed), after up to ms */
static int fence_wait(int f, int ms)
{
    struct pollfd p = { .fd = f, .events = POLLIN };
    poll(&p, 1, ms);
    struct sync_file_info in;
    memset(&in, 0, sizeof in);
    return ioctl(f, SYNC_IOC_FILE_INFO, &in) < 0 ? -9999 : in.status;
}

/* an atomic commit: the plane shows fb; in: an in-fence (or -1); the
   out-fence's fd in *out. 0 or an errno */
/* syncobjs, when the driver has them: one made signaled, its fd (an
   object of the driver's: not mapped) given to a second open of the card
   and waited for there; and as a sync_file (EXPORT_SYNC_FILE: signaled) */
static void syncobjs(int fd, const char *path)
{
    struct drm_syncobj_create sc = { .flags = DRM_SYNCOBJ_CREATE_SIGNALED };
    int e = xioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &sc);
    if (e) {
        printf("kms: no syncobjs (%s)\n", strerror(e));
        return;
    }
    struct drm_syncobj_handle h = { .handle = sc.handle, .flags = 0 };
    if ((e = xioctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &h))) {
        FAIL("SYNCOBJ_HANDLE_TO_FD: %s", strerror(e));
        return;
    }
    int ofd = h.fd;
    if (mmap(NULL, 4096, PROT_READ, MAP_SHARED, ofd, 0) != MAP_FAILED)
        FAIL("a syncobj's fd mapped");
    int fd2 = open(path, O_RDWR | O_CLOEXEC);
    struct drm_syncobj_handle im = { .fd = ofd };
    if (fd2 < 0)
        FAIL("a second open: %s", strerror(errno));
    else if ((e = xioctl(fd2, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &im)))
        FAIL("SYNCOBJ_FD_TO_HANDLE: %s", strerror(e));
    else {
        struct drm_syncobj_wait w = { .handles = (uintptr_t)&im.handle, .count_handles = 1,
                                      .timeout_nsec = 0 };
        if ((e = xioctl(fd2, DRM_IOCTL_SYNCOBJ_WAIT, &w)))
            FAIL("SYNCOBJ_WAIT on the imported one: %s", strerror(e));
        struct drm_syncobj_destroy d = { .handle = im.handle };
        xioctl(fd2, DRM_IOCTL_SYNCOBJ_DESTROY, &d);
    }
    if (fd2 >= 0)
        close(fd2);
    close(ofd);
    struct drm_syncobj_handle sf = { .handle = sc.handle, .flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE };
    int st = 0;
    if ((e = xioctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &sf)))
        FAIL("SYNCOBJ_HANDLE_TO_FD as a sync_file: %s", strerror(e));
    else if ((st = fence_wait(sf.fd, 1000)) != 1)
        FAIL("the syncobj's sync_file not signaled (%d)", st);
    if (!e)
        close(sf.fd);
    struct drm_syncobj_destroy d = { .handle = sc.handle };
    xioctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &d);
    if (!fails)
        printf("kms: syncobj: its fd imported by another open and waited for; as a sync_file, signaled\n");
}

static int commit(int fd, uint32_t crtc, uint32_t plane, uint32_t fb_prop, uint32_t in_prop, uint32_t out_prop,
                  uint32_t fb, int in, int32_t *out)
{
    uint32_t objs[2] = { plane, crtc }, counts[2] = { in >= 0 ? 2 : 1, 1 };
    uint32_t props[3];
    uint64_t vals[3];
    int k = 0;
    props[k] = fb_prop, vals[k++] = fb;
    if (in >= 0)
        props[k] = in_prop, vals[k++] = (uint64_t)in;
    props[k] = out_prop, vals[k++] = (uintptr_t)out;
    struct drm_mode_atomic a = { .count_objs = 2, .objs_ptr = (uintptr_t)objs, .count_props_ptr = (uintptr_t)counts,
                                 .props_ptr = (uintptr_t)props, .prop_values_ptr = (uintptr_t)vals };
    *out = -1;
    return xioctl(fd, DRM_IOCTL_MODE_ATOMIC, &a);
}

int main(void)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    const char *path = getenv("KMS_CARD") ? getenv("KMS_CARD") : "/dev/dri/card0";
    int fd = -1;
    for (int i = 0; i < 300 && fd < 0; i++)         /* (the server may still be starting) */
        if ((fd = open(path, O_RDWR | O_CLOEXEC)) < 0)
            usleep(100000);
    if (fd < 0) {
        printf("kms: FAIL open %s: %s\n", path, strerror(errno));
        return 1;
    }
    char name[64] = "", desc[128] = "";
    struct drm_version v = { .name = name, .name_len = sizeof name - 1, .desc = desc, .desc_len = sizeof desc - 1 };
    int e;
    if ((e = xioctl(fd, DRM_IOCTL_VERSION, &v)))
        FAIL("VERSION: %s", strerror(e));
    printf("kms: %s: driver %s %d.%d.%d (%s)\n", path, name, v.version_major, v.version_minor,
           v.version_patchlevel, desc);

    struct drm_mode_card_res res = { 0 };
    if ((e = xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res))) {
        FAIL("GETRESOURCES: %s", strerror(e));
        return 1;
    }
    uint32_t crtcs[16], conns[16], encs[16], fbs[16];
    if (res.count_crtcs > 16 || res.count_connectors > 16 || res.count_encoders > 16 || res.count_fbs > 16) {
        FAIL("GETRESOURCES: too many");
        return 1;
    }
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.connector_id_ptr = (uintptr_t)conns;
    res.encoder_id_ptr = (uintptr_t)encs;
    res.fb_id_ptr = (uintptr_t)fbs;
    if ((e = xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res))) {
        FAIL("GETRESOURCES (2): %s", strerror(e));
        return 1;
    }
    printf("kms: %u crtcs, %u connectors, %u encoders\n", res.count_crtcs, res.count_connectors, res.count_encoders);

    struct drm_mode_modeinfo modes[64];
    struct drm_mode_get_connector c;
    unsigned ci;
    for (ci = 0; ci < res.count_connectors; ci++) {
        c = (struct drm_mode_get_connector){ .connector_id = conns[ci] };
        if ((e = xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c))) {
            FAIL("GETCONNECTOR: %s", strerror(e));
            return 1;
        }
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
    c.count_props = c.count_encoders = 0;
    if ((e = xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c))) {
        FAIL("GETCONNECTOR (modes): %s", strerror(e));
        return 1;
    }
    unsigned m = 0;
    for (unsigned i = 0; i < c.count_modes; i++)
        if (modes[i].type & DRM_MODE_TYPE_PREFERRED) {
            m = i;
            break;
        }
    unsigned w = modes[m].hdisplay, h = modes[m].vdisplay;
    printf("kms: connector %u, %u modes, using %s\n", c.connector_id, c.count_modes, modes[m].name);

    /* two buffers: the bars, and the same again for the flip */
    struct drm_mode_create_dumb cd[2];
    struct drm_mode_fb_cmd fb[2];
    uint8_t *px[2];
    static const uint32_t bar[4] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff };
    for (int b = 0; b < 2; b++) {
        cd[b] = (struct drm_mode_create_dumb){ .width = w, .height = h, .bpp = 32 };
        if ((e = xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd[b]))) {
            FAIL("CREATE_DUMB: %s", strerror(e));
            return 1;
        }
        fb[b] = (struct drm_mode_fb_cmd){ .width = w, .height = h, .pitch = cd[b].pitch, .bpp = 32, .depth = 24,
                                          .handle = cd[b].handle };
        if ((e = xioctl(fd, DRM_IOCTL_MODE_ADDFB, &fb[b]))) {
            FAIL("ADDFB: %s", strerror(e));
            return 1;
        }
        struct drm_mode_map_dumb md = { .handle = cd[b].handle };
        if ((e = xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md))) {
            FAIL("MAP_DUMB: %s", strerror(e));
            return 1;
        }
        px[b] = mmap(0, cd[b].size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)md.offset);
        if (px[b] == MAP_FAILED) {
            FAIL("mmap the buffer: %s", strerror(errno));
            return 1;
        }
        for (unsigned y = 0; y < h; y++) {
            uint32_t *row = (uint32_t *)(px[b] + (size_t)y * cd[b].pitch);
            for (unsigned x = 0; x < w; x++)
                row[x] = bar[x * 4 / w];
        }
        printf("kms: buffer %d: %llu bytes, pitch %u, fb %u, mapped and painted\n", b,
               (unsigned long long)cd[b].size, cd[b].pitch, fb[b].fb_id);
    }

    /* PRIME: buffer 0 as a dma-buf fd; its pages through that fd; and
       imported by another client of the card (a second open: its own file) */
    struct drm_prime_handle ph = { .handle = cd[0].handle, .flags = DRM_CLOEXEC | DRM_RDWR };
    if ((e = xioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph)))
        FAIL("PRIME_HANDLE_TO_FD: %s", strerror(e));
    else {
        uint32_t *bp = mmap(0, cd[0].size, PROT_READ, MAP_SHARED, ph.fd, 0);
        if (bp == MAP_FAILED)
            FAIL("mmap the dma-buf: %s", strerror(errno));
        else {
            uint32_t want = bar[3], got = bp[(h / 2) * (cd[0].pitch / 4) + 7 * w / 8];
            if ((got & 0xffffff) != want)
                FAIL("the dma-buf shows %08x, not %06x", got, want);
            munmap(bp, cd[0].size);
        }
        int fd2 = open(path, O_RDWR | O_CLOEXEC);
        struct drm_prime_handle im = { .fd = ph.fd };
        if (fd2 < 0)
            FAIL("open %s again: %s", path, strerror(errno));
        else if ((e = xioctl(fd2, DRM_IOCTL_PRIME_FD_TO_HANDLE, &im)))
            FAIL("PRIME_FD_TO_HANDLE: %s", strerror(e));
        else {
            struct drm_mode_fb_cmd f2 = { .width = w, .height = h, .pitch = cd[0].pitch, .bpp = 32, .depth = 24,
                                          .handle = im.handle };
            if ((e = xioctl(fd2, DRM_IOCTL_MODE_ADDFB, &f2)))
                FAIL("ADDFB of the imported buffer: %s", strerror(e));
            else {
                printf("kms: prime: buffer 0 exported (fd %d, its pixels right), imported by another client "
                       "(handle %u, fb %u)\n", ph.fd, im.handle, f2.fb_id);
                xioctl(fd2, DRM_IOCTL_MODE_RMFB, &f2.fb_id);
            }
            struct drm_gem_close gc = { .handle = im.handle };
            xioctl(fd2, DRM_IOCTL_GEM_CLOSE, &gc);
        }
        if (fd2 >= 0)
            close(fd2);
        close(ph.fd);
    }

    syncobjs(fd, path);

    uint32_t conn = c.connector_id;
    struct drm_mode_crtc sc = { .crtc_id = crtcs[0], .fb_id = fb[0].fb_id, .set_connectors_ptr = (uintptr_t)&conn,
                                .count_connectors = 1, .mode = modes[m], .mode_valid = 1 };
    if ((e = xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc))) {
        FAIL("SETCRTC: %s", strerror(e));
        return 1;
    }
    struct drm_mode_fb_dirty_cmd dirty = { .fb_id = fb[0].fb_id };
    if ((e = xioctl(fd, DRM_IOCTL_MODE_DIRTYFB, &dirty)) && e != ENOSYS && e != EOPNOTSUPP)
        FAIL("DIRTYFB: %s", strerror(e));
    printf("kms: shown %ux%u\n", w, h);

    /* the flip to the second buffer, its event read */
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    struct drm_mode_crtc_page_flip pf = { .crtc_id = crtcs[0], .fb_id = fb[1].fb_id,
                                          .flags = DRM_MODE_PAGE_FLIP_EVENT, .user_data = 0x1234 };
    if ((e = xioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf)))
        FAIL("PAGE_FLIP: %s", strerror(e));
    else {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int r = poll(&p, 1, 3000);
        if (r != 1 || !(p.revents & POLLIN))
            FAIL("no flip event (poll %d, revents %#x)", r, p.revents);
        else {
            char ev[256];
            ssize_t n = read(fd, ev, sizeof ev);
            struct drm_event_vblank *vb = (void *)ev;
            if (n < (ssize_t)sizeof *vb || vb->base.type != DRM_EVENT_FLIP_COMPLETE || vb->user_data != 0x1234)
                FAIL("flip event: %zd bytes, type %u", n, n >= 8 ? vb->base.type : 0);
            else {
                clock_gettime(CLOCK_MONOTONIC, &t1);
                long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
                printf("kms: flipped (event: frame %u, after %ld ms)\n", vb->sequence, ms);
            }
        }
    }
    /* fences: an atomic commit's out-fence, then that one as the next
       commit's in-fence */
    struct drm_set_client_cap cap = { .capability = DRM_CLIENT_CAP_ATOMIC, .value = 1 };
    if (xioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap))
        printf("kms: no atomic (a legacy driver): no fences\n");
    else {
        uint32_t planes[16], plane = 0;
        struct drm_mode_get_plane_res pr = { .plane_id_ptr = (uintptr_t)planes, .count_planes = 16 };
        if (!xioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr))
            for (unsigned i = 0; i < pr.count_planes && i < 16 && !plane; i++) {
                struct drm_mode_get_plane gp = { .plane_id = planes[i] };
                if (!xioctl(fd, DRM_IOCTL_MODE_GETPLANE, &gp) && gp.crtc_id == crtcs[0])
                    plane = planes[i];
            }
        uint32_t fbp = prop(fd, plane, DRM_MODE_OBJECT_PLANE, "FB_ID");
        uint32_t inp = prop(fd, plane, DRM_MODE_OBJECT_PLANE, "IN_FENCE_FD");
        uint32_t outp = prop(fd, crtcs[0], DRM_MODE_OBJECT_CRTC, "OUT_FENCE_PTR");
        int32_t f1 = -1, f2 = -1;
        int st;
        if (!plane || !fbp || !inp || !outp)
            FAIL("atomic: plane %u, props %u %u %u", plane, fbp, inp, outp);
        else if ((e = commit(fd, crtcs[0], plane, fbp, inp, outp, fb[0].fb_id, -1, &f1)))
            FAIL("atomic commit with an out-fence: %s", strerror(e));
        else if (f1 < 0 || fcntl(f1, F_GETFD) < 0)
            FAIL("the out-fence: fd %d (%s)", f1, strerror(errno));
        else if ((st = fence_wait(f1, 1000)) != 1)
            FAIL("the out-fence not signaled (%d)", st);
        else if ((e = commit(fd, crtcs[0], plane, fbp, inp, outp, fb[1].fb_id, f1, &f2)))
            FAIL("atomic commit with an in-fence: %s", strerror(e));
        else if (f2 < 0 || f2 == f1 || (st = fence_wait(f2, 1000)) != 1)
            FAIL("the second out-fence: fd %d, status %d", f2, f2 >= 0 ? fence_wait(f2, 0) : 0);
        else
            printf("kms: fences: an out-fence (fd %d) signaled, given back as an in-fence, out-fence %d signaled\n",
                   f1, f2);
        if (f1 >= 0)
            close(f1);
        if (f2 >= 0)
            close(f2);
    }

    const char *hold = getenv("KMS_HOLD");
    sleep(hold ? (unsigned)atoi(hold) : 8);

    for (int b = 0; b < 2; b++) {
        munmap(px[b], cd[b].size);
        xioctl(fd, DRM_IOCTL_MODE_RMFB, &fb[b].fb_id);
        struct drm_mode_destroy_dumb dd = { .handle = cd[b].handle };
        if ((e = xioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd)))
            FAIL("DESTROY_DUMB: %s", strerror(e));
    }
    close(fd);
    if (fails)
        return 1;
    printf("kms: ok\n");
    return 0;
}
