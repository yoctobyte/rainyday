/* not-gpu: NOT's 3D helper (ticket 0120). A Windows program's GL (Mesa's virgl driver) reaches the host's GPU
   through it: virglrenderer replays the program's command stream on the host's EGL and checks each command, so
   the program never touches the GPU's driver. Like not-x11 and not-wl, it is a process of its own, linked
   against the host's libraries (virglrenderer, EGL), so NOT stays static and apart from them.

   NOT starts it with one end of a socketpair (SOCK_STREAM) as fd 3, one per program that opens \Device\NotGpu.
   On it: virglrenderer's vtest protocol, unchanged (vtest_protocol.h), one client; resources' memory comes back
   as file descriptors (SCM_RIGHTS), shared, never copied. It ends when the socket closes.

   NOTGPU_LOG=debug: all of virglrenderer's messages (else its warnings and errors) to stderr.
   NOTGPU_VENUS=0: no Vulkan contexts in a venus build (0169; else they are on).
   NOTGPU_SOFT=1: EGL surfaceless (a software GL where there is no GPU, the test VM's); else EGL on the GPU's
   render node (NOTGPU_NODE=/dev/dri/renderD128 to pick one). NOTGPU_GLES=1: a GLES host context.

   The command table and its dispatch follow virglrenderer's vtest/vtest_server.c (MIT, Copyright (C) 2015 Red
   Hat Inc., the notice below); the rest of vtest (vtest_renderer.c, vtest_shm.c, util.c) is linked unchanged.

   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
   documentation files (the "Software"), to deal in the Software without restriction, including without
   limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the
   Software, and to permit persons to whom the Software is furnished to do so, subject to the following
   conditions: The above copyright notice and this permission notice (including the next paragraph) shall be
   included in all copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT
   WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
   LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
   FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE. */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "virglrenderer.h"
#include "vtest.h"
#include "vtest_protocol.h"

#define N(a) (sizeof(a) / sizeof((a)[0]))

static const struct cmd {
    const char *name;
    int (*dispatch)(uint32_t);
    bool init_context;
} cmds[] = {
#define H(C, f, i) [VCMD_##C] = { #C, vtest_##f, i }
    H(GET_CAPS, send_caps, false),
    H(RESOURCE_CREATE, create_resource, true),
    H(RESOURCE_UNREF, resource_unref, true),
    H(TRANSFER_GET, transfer_get, true),
    H(TRANSFER_PUT, transfer_put, true),
    H(SUBMIT_CMD, submit_cmd, true),
    H(RESOURCE_BUSY_WAIT, resource_busy_wait, false),
    H(GET_CAPS2, send_caps2, false),
    H(PING_PROTOCOL_VERSION, ping_protocol_version, false),
    H(PROTOCOL_VERSION, protocol_version, false),
    H(RESOURCE_CREATE2, create_resource2, true),          /* (protocol 2) */
    H(TRANSFER_GET2, transfer_get2, true),
    H(TRANSFER_PUT2, transfer_put2, true),
    H(GET_PARAM, get_param, false),                       /* (protocol 3) */
    H(GET_CAPSET, get_capset, false),
    H(CONTEXT_INIT, context_init, false),
    H(RESOURCE_CREATE_BLOB, resource_create_blob, true),
    H(SYNC_CREATE, sync_create, true),
    H(SYNC_UNREF, sync_unref, true),
    H(SYNC_READ, sync_read, true),
    H(SYNC_WRITE, sync_write, true),
    H(SYNC_WAIT, sync_wait, true),
    H(SUBMIT_CMD2, submit_cmd2, true),
    H(RESOURCE_EXPORT_FD, resource_export_fd, true),      /* (the frame as a dma-buf, for the display helper) */
#undef H
};

/* virglrenderer's own messages (a refused resource and why...): to stderr, NOT's log; warnings and errors, all of
   them with NOTGPU_LOG=debug. (Without a callback it says nothing.) */
static int log_min = VIRGL_LOG_LEVEL_WARNING;

static void logged(enum virgl_log_level_flags level, const char *m, void *data)
{
    (void)data;
    if ((int)level >= log_min)
        fprintf(stderr, "not-gpu: %s%s", m, *m && m[strlen(m) - 1] == '\n' ? "" : "\n");
}

static struct vtest_context *ctx;
static struct vtest_input in;

/* NOTGPU_LOG=debug: what came in, as dwords (vtest_block_read's, logged) */
static int traced_read(struct vtest_input *i, void *buf, int size)
{
    int r = vtest_block_read(i, buf, size);
    fprintf(stderr, "not-gpu: < %d bytes:", r);
    for (int k = 0; k + 4 <= r && k < 64; k += 4)
        fprintf(stderr, " %x", ((uint32_t *)buf)[k / 4]);
    fprintf(stderr, "\n");
    return r;
}
static int poll_fd = -1;

/* one command from NOT's side: 0 done, 1 the socket closed, -1 a bad one (the program's stream ends) */
static int one(void)
{
    uint32_t h[VTEST_HDR_SIZE];
    int r = in.read(&in, h, sizeof h);
    if (!r)
        return 1;
    if (r < 0 || (size_t)r < sizeof h)
        return -1;
    if (!ctx) {                         /* (the first: VCMD_CREATE_RENDERER) */
        if (h[1] != VCMD_CREATE_RENDERER || vtest_create_context(&in, 3, h[0], &ctx) < 0)
            return -1;
        vtest_poll_resource_busy_wait();
        return 0;
    }
    vtest_poll_resource_busy_wait();
    if (!h[1] || h[1] >= N(cmds) || !cmds[h[1]].dispatch) {
        fprintf(stderr, "not-gpu: command %u: not one of vtest's\n", h[1]);
        return -1;
    }
    const struct cmd *c = &cmds[h[1]];
    if (log_min == VIRGL_LOG_LEVEL_DEBUG)
        fprintf(stderr, "not-gpu: < %s, %u\n", c->name, h[0]);
    if (c->init_context) {
        if (vtest_lazy_init_context(ctx))
            return -1;
        poll_fd = vtest_get_context_poll_fd(ctx);
    }
    vtest_set_current_context(ctx);
    if (c->dispatch(h[0]) < 0) {
        fprintf(stderr, "not-gpu: %s failed\n", c->name);
        return -1;
    }
    return 0;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    if (getenv("NOTGPU_LOG") && !strcmp(getenv("NOTGPU_LOG"), "debug"))
        log_min = VIRGL_LOG_LEVEL_DEBUG;
    virgl_set_log_callback(logged, 0, 0);
    int soft = getenv("NOTGPU_SOFT") && *getenv("NOTGPU_SOFT") == '1';
    int flags = VIRGL_RENDERER_USE_EGL | (soft ? VIRGL_RENDERER_USE_SURFACELESS : 0);
    if (getenv("NOTGPU_GLES") && *getenv("NOTGPU_GLES") == '1')
        flags |= VIRGL_RENDERER_USE_GLES;
#ifdef ENABLE_VENUS
    /* (0169: Vulkan contexts too, venus's capset, for Mesa's venus driver in the program: each context in a
       render server process of its own, virgl_render_server beside not-gpu, RENDER_SERVER_EXEC_PATH) */
    if (!getenv("NOTGPU_VENUS") || *getenv("NOTGPU_VENUS") != '0') {
        flags |= VIRGL_RENDERER_VENUS | VIRGL_RENDERER_RENDER_SERVER;
        if (!getenv("RENDER_SERVER_EXEC_PATH")) {
            static char rs[4096];
            ssize_t n = readlink("/proc/self/exe", rs, sizeof rs - 32);
            if (n > 0) {
                rs[n] = 0;
                char *sl = strrchr(rs, '/');
                if (sl) {
                    strcpy(sl + 1, "virgl_render_server");
                    setenv("RENDER_SERVER_EXEC_PATH", rs, 0);
                }
            }
        }
    }
#endif
    if (vtest_init_renderer(false, flags, getenv("NOTGPU_NODE"))) {
        fprintf(stderr, "not-gpu: no renderer (EGL%s)\n", soft ? " surfaceless" : "");
        return 1;
    }
    in.data.fd = 3;
    in.read = log_min == VIRGL_LOG_LEVEL_DEBUG ? traced_read : vtest_block_read;
    int r = 0;
    for (;;) {
        struct pollfd p[2] = { { 3, POLLIN, 0 }, { poll_fd, POLLIN, 0 } };
        if (poll(p, poll_fd >= 0 ? 2 : 1, -1) < 0) {
            if (errno == EINTR)
                continue;
            r = 1;
            break;
        }
        if (poll_fd >= 0 && (p[1].revents & POLLIN))
            vtest_poll_context(ctx);    /* (fences done: syncs signalled) */
        if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            int s = one();
            if (s) {
                r = s < 0;
                break;
            }
        }
    }
    if (ctx)
        vtest_destroy_context(ctx);
    vtest_cleanup_renderer();
    return r;
}
