/* gfxdemo: moving pictures on /dev/dri/card0 for a while, as any Linux
   program draws without a GPU's help: two dumb buffers of its own
   (mmap), the monitor's preferred mode, each frame drawn into the hidden
   buffer and page-flipped onto the screen on the next vertical blank
   (DRM's flip event, waited for with poll). The picture: colour bands
   moving across, a bouncing square, a bar of the time gone. A test of a
   display driver over minutes: every frame is a flip and an event.
   GFX_SECONDS: how long (300); KMS_CARD: another card. Prints
   "gfx: ..." (frames a second every 10 s); "gfx: ok" at the end. With no
   flip event (a driver without vblank interrupts) it sets the CRTC each
   frame instead. SIGINT/SIGTERM end it early (still "ok"). Closing the
   card gives the screen back to the console. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

static volatile sig_atomic_t stop;
static void onsig(int s) { (void)s; stop = 1; }

static int xioctl(int fd, unsigned long cmd, void *arg)
{
    int r;
    do r = ioctl(fd, cmd, arg); while (r < 0 && errno == EINTR && !stop);
    return r < 0 ? errno : 0;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

struct buf {
    uint32_t handle, pitch, fb;
    uint64_t size;
    uint32_t *px;
};

static int mkbuf(int fd, uint32_t w, uint32_t h, struct buf *b)
{
    struct drm_mode_create_dumb cd = { .width = w, .height = h, .bpp = 32 };
    int e;
    if ((e = xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd)))
        return printf("gfx: CREATE_DUMB: %s\n", strerror(e)), -1;
    struct drm_mode_fb_cmd fc = { .width = w, .height = h, .pitch = cd.pitch, .bpp = 32, .depth = 24,
                                  .handle = cd.handle };
    if ((e = xioctl(fd, DRM_IOCTL_MODE_ADDFB, &fc)))
        return printf("gfx: ADDFB: %s\n", strerror(e)), -1;
    struct drm_mode_map_dumb md = { .handle = cd.handle };
    if ((e = xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md)))
        return printf("gfx: MAP_DUMB: %s\n", strerror(e)), -1;
    void *p = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
    if (p == MAP_FAILED)
        return printf("gfx: mmap: %s\n", strerror(errno)), -1;
    *b = (struct buf){ cd.handle, cd.pitch, fc.fb_id, cd.size, p };
    return 0;
}

/* the frame at time t (seconds), of total seconds, into b; row and col:
   scratch tables of h and w entries */
static void draw(struct buf *b, uint32_t w, uint32_t h, double t, double total, uint32_t *row, uint32_t *col)
{
    for (uint32_t y = 0; y < h; y++) {
        double a = y * 0.011 + t * 1.3;
        uint32_t r = (uint32_t)(127.5 + 127.5 * sin(a)), g = (uint32_t)(127.5 + 127.5 * sin(a * 0.7 + 2.1));
        row[y] = r << 16 | g << 8;
    }
    for (uint32_t x = 0; x < w; x++)
        col[x] = (uint32_t)(127.5 + 127.5 * sin(x * 0.008 - t * 2.1));
    /* the square: bouncing off the edges */
    uint32_t s = h / 6, span_x = w - s, span_y = h - s;
    double px = fmod(t * 0.31 * span_x, 2.0 * span_x), py = fmod(t * 0.23 * span_y, 2.0 * span_y);
    uint32_t sx = (uint32_t)(px < span_x ? px : 2.0 * span_x - px);
    uint32_t sy = (uint32_t)(py < span_y ? py : 2.0 * span_y - py);
    uint32_t bar = (uint32_t)(w * (t / total < 1 ? t / total : 1)), barh = h / 60 + 1;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t *p = (uint32_t *)((char *)b->px + (size_t)y * b->pitch);
        uint32_t base = row[y];
        if (y >= h - barh) {
            for (uint32_t x = 0; x < w; x++)
                p[x] = x < bar ? 0xffffff : 0x202020;
            continue;
        }
        for (uint32_t x = 0; x < w; x++)
            p[x] = base | col[x];
        if (y >= sy && y < sy + s)
            for (uint32_t x = sx; x < sx + s; x++)
                p[x] = (x - sx < 4 || sx + s - x <= 4 || y - sy < 4 || sy + s - y <= 4) ? 0 : 0xffffff;
    }
}

int main(void)
{
    const char *path = getenv("KMS_CARD") ? getenv("KMS_CARD") : "/dev/dri/card0";
    double total = getenv("GFX_SECONDS") ? atof(getenv("GFX_SECONDS")) : 300;
    int fd = open(path, O_RDWR | O_CLOEXEC), e;
    if (fd < 0)
        return printf("gfx: %s: %s\n", path, strerror(errno)), 1;
    signal(SIGINT, onsig);
    signal(SIGTERM, onsig);

    uint32_t conns[32], crtcs[32], encs[32];
    struct drm_mode_card_res res = { .connector_id_ptr = (uintptr_t)conns, .count_connectors = 32,
                                     .crtc_id_ptr = (uintptr_t)crtcs, .count_crtcs = 32,
                                     .encoder_id_ptr = (uintptr_t)encs, .count_encoders = 32 };
    if ((e = xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)))
        return printf("gfx: GETRESOURCES: %s\n", strerror(e)), 1;

    /* the first connected connector, its preferred mode, a CRTC its encoders can use */
    struct drm_mode_modeinfo modes[64], mode;
    uint32_t conn = 0, crtc = 0;
    for (uint32_t i = 0; i < res.count_connectors && i < 32 && !conn; i++) {
        uint32_t cencs[16];
        struct drm_mode_get_connector c = { .connector_id = conns[i], .modes_ptr = (uintptr_t)modes,
                                            .count_modes = 64, .encoders_ptr = (uintptr_t)cencs,
                                            .count_encoders = 16 };
        if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1 || !c.count_modes)
            continue;
        unsigned m = 0;
        for (unsigned k = 0; k < c.count_modes && k < 64; k++)
            if (modes[k].type & DRM_MODE_TYPE_PREFERRED) {
                m = k;
                break;
            }
        for (unsigned k = 0; k < c.count_encoders && k < 16 && !crtc; k++) {
            struct drm_mode_get_encoder ge = { .encoder_id = cencs[k] };
            if (xioctl(fd, DRM_IOCTL_MODE_GETENCODER, &ge))
                continue;
            for (unsigned j = 0; j < res.count_crtcs && j < 32; j++)
                if (ge.possible_crtcs & (1u << j)) {
                    crtc = crtcs[j];
                    break;
                }
        }
        if (crtc) {
            conn = conns[i];
            mode = modes[m];
        }
    }
    if (!conn)
        return printf("gfx: no connected monitor\n"), 1;
    uint32_t w = mode.hdisplay, h = mode.vdisplay;
    printf("gfx: %s: %ux%u at %u Hz, for %.0f s\n", path, w, h, mode.vrefresh, total);

    struct buf b[2];
    if (mkbuf(fd, w, h, &b[0]) || mkbuf(fd, w, h, &b[1]))
        return 1;
    uint32_t *row = malloc(h * sizeof *row), *col = malloc(w * sizeof *col);
    double t0 = now();
    draw(&b[0], w, h, 0, total, row, col);
    struct drm_mode_crtc sc = { .crtc_id = crtc, .fb_id = b[0].fb, .set_connectors_ptr = (uintptr_t)&conn,
                                .count_connectors = 1, .mode = mode, .mode_valid = 1 };
    if ((e = xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc)))
        return printf("gfx: SETCRTC: %s\n", strerror(e)), 1;

    int flips = 1, back = 1, fails = 0;
    unsigned long frames = 0, last_frames = 0;
    double last = t0, t;
    while (!stop && (t = now() - t0) < total) {
        draw(&b[back], w, h, t, total, row, col);
        if (flips) {
            struct drm_mode_crtc_page_flip pf = { .crtc_id = crtc, .fb_id = b[back].fb,
                                                  .flags = DRM_MODE_PAGE_FLIP_EVENT };
            if ((e = xioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf))) {
                printf("gfx: PAGE_FLIP: %s: setting the CRTC each frame instead\n", strerror(e));
                flips = 0;
            } else {
                struct pollfd p = { .fd = fd, .events = POLLIN };
                if (poll(&p, 1, 1000) != 1) {
                    if (stop)
                        break;
                    printf("gfx: no flip event within 1 s: setting the CRTC each frame instead\n");
                    fails++;
                    flips = 0;
                } else {
                    char ev[1024];
                    if (read(fd, ev, sizeof ev) < 0 && errno != EINTR)
                        printf("gfx: reading the event: %s\n", strerror(errno));
                }
            }
        }
        if (!flips) {
            sc.fb_id = b[back].fb;
            if ((e = xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc))) {
                printf("gfx: SETCRTC: %s\n", strerror(e));
                fails++;
                break;
            }
            usleep(16000);
        }
        back ^= 1;
        frames++;
        double n = now();
        if (n - last >= 10) {
            printf("gfx: %.0f s: %.1f frames a second\n", n - t0, (frames - last_frames) / (n - last));
            fflush(stdout);
            last = n;
            last_frames = frames;
        }
    }
    double secs = now() - t0;
    printf("gfx: %lu frames in %.0f s (%.1f a second), by %s\n", frames, secs, frames / secs,
           flips ? "page flips" : "setting the CRTC");
    for (int i = 0; i < 2; i++) {
        munmap(b[i].px, b[i].size);
        xioctl(fd, DRM_IOCTL_MODE_RMFB, &b[i].fb);
        struct drm_mode_destroy_dumb dd = { .handle = b[i].handle };
        xioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    close(fd);
    if (fails)
        return 1;
    printf("gfx: ok\n");
    return 0;
}
