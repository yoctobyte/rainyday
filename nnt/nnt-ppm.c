/* nnt-ppm: a display backend helper (backend_proto.h) that writes each
   presented window's pixels to DIR/<its title>.ppm (P6): for tests (it runs
   NNT's out-of-process path: the socket, shared memory, fd passing) and
   for looking. NNT_DISPLAY=ppm:DIR.
     cc -O2 -static -o nnt-ppm nnt-ppm.c */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include "backend_proto.h"

#define NWIN 256
static struct win { uint64_t id; char title[128]; uint32_t *px; int32_t w, h; } wins[NWIN];
static const char *dir = ".";

static struct win *win_of(uint64_t id, int make)
{
    struct win *f = 0;
    for (int i = 0; i < NWIN; i++) {
        if (wins[i].id == id)
            return &wins[i];
        if (!wins[i].id && !f)
            f = &wins[i];
    }
    if (make && f) {
        memset(f, 0, sizeof *f);
        f->id = id;
        snprintf(f->title, sizeof f->title, "%llx", (unsigned long long)id);
    }
    return make ? f : 0;
}

static void unbuffer(struct win *w)
{
    if (w->px)
        munmap(w->px, (size_t)w->w * (size_t)w->h * 4);
    w->px = 0;
}

static void write_ppm(struct win *w)
{
    char p[512], tmp[520];
    snprintf(p, sizeof p, "%s/%s.ppm", dir, w->title);
    snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    size_t n = (size_t)w->w * (size_t)w->h;
    uint8_t *rgb = malloc(n * 3 + 1);           /* (all at once: one write, whatever the C library buffers) */
    if (!rgb) {
        fclose(f);
        unlink(tmp);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        rgb[3 * i] = (uint8_t)(w->px[i] >> 16);
        rgb[3 * i + 1] = (uint8_t)(w->px[i] >> 8);
        rgb[3 * i + 2] = (uint8_t)w->px[i];
    }
    fprintf(f, "P6\n%d %d\n255\n", (int)w->w, (int)w->h);
    int bad = fwrite(rgb, 3, n, f) != n;
    free(rgb);
    if (fclose(f) == 0 && !bad)
        rename(tmp, p);
    else
        unlink(tmp);
}

int main(int argc, char **argv)
{
    static char buf[BKM_MAX];
    if (argc > 1 && argv[1][0])
        dir = argv[1];
    struct bkmsg hello = { BKM_HELLO, 0, 0, 0, { 1 /* BK_CAN_POSITION */, 0, 0, 0 }, 0, 0 };
    if (send(3, &hello, sizeof hello, MSG_NOSIGNAL) != (ssize_t)sizeof hello)
        return 1;
    for (;;) {
        struct bkmsg m;
        union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
        struct iovec v = { &m, sizeof m };
        struct msghdr h = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
        ssize_t n = recvmsg(3, &h, MSG_CMSG_CLOEXEC);
        if (n <= 0)
            return 0;
        int fd = -1;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
                memcpy(&fd, CMSG_DATA(c), sizeof fd);
        if ((size_t)n < sizeof m && recv(3, (char *)&m + n, sizeof m - (size_t)n, MSG_WAITALL) != (ssize_t)(sizeof m - (size_t)n))
            return 0;
        if (m.len > sizeof buf || (m.len && recv(3, buf, m.len, MSG_WAITALL) != (ssize_t)m.len))
            return 0;
        struct win *w = win_of(m.id, m.type == BKM_CREATE);
        switch (m.type) {
        case BKM_DESTROY:
            if (w) {
                unbuffer(w);
                w->id = 0;
            }
            break;
        case BKM_TITLE:
            if (w && m.len) {           /* (a file name: no slashes, no dot first) */
                size_t o = 0;
                for (uint32_t i = 0; i < m.len && o + 1 < sizeof w->title; i++) {
                    char ch = buf[i];
                    ch = (ch == '/' || (ch == '.' && !o) || (unsigned char)ch < 32) ? '_' : ch;
                    w->title[o++] = ch;
                }
                w->title[o] = 0;
            }
            break;
        case BKM_BUFFER:
            if (w && fd >= 0 && m.a[2] > 0 && m.a[3] > 0) {
                unbuffer(w);
                void *p = mmap(0, (size_t)m.a[2] * (size_t)m.a[3] * 4, PROT_READ, MAP_SHARED, fd, 0);
                if (p != MAP_FAILED) {
                    w->px = p;
                    w->w = m.a[2];
                    w->h = m.a[3];
                }
            }
            break;
        case BKM_PRESENT:
            if (w && w->px)
                write_ppm(w);
            break;
        case BKM_SYNC: {
            struct bkmsg r = { BKM_SYNC, 0, m.id, 0, { 0, 0, 0, 0 }, 0, 0 };
            if (send(3, &r, sizeof r, MSG_NOSIGNAL) != (ssize_t)sizeof r)
                return 0;
            break;
        }
        }
        if (fd >= 0)
            close(fd);
    }
}
