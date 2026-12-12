/* notgpu-stub (ticket 0120): a stand-in for not-gpu in rulswtest's VM, which has no GL for the real one. It speaks
   just enough of vtest to check NOT's half of \Device\NotGpu (nt_gpu.c): the helper started on the program's
   stream (fd 3), bytes both ways, a resource's memory sent as a descriptor and seen by the program as a section,
   writes shared both ways. user/ntgpu.c drives it.
     CREATE_RENDERER: its name read (len: bytes); PROTOCOL_VERSION: 3 back; RESOURCE_CREATE2: a memfd of DATA_SIZE bytes, "stub
     wrote" at its start, res_id 1 back and the memfd; RESOURCE_BUSY_WAIT: 0 back if the memory now starts with
     "windows wrote" (the program's write seen here), else 1. Anything else: it ends. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

static int get(void *b, size_t n)
{
    for (size_t g = 0; g < n;) {
        ssize_t r = read(3, (char *)b + g, n - g);
        if (r <= 0)
            return -1;
        g += (size_t)r;
    }
    return 0;
}

static void reply(uint32_t cmd, uint32_t v)
{
    uint32_t m[3] = { 1, cmd, v };
    if (write(3, m, sizeof m) != sizeof m)
        _exit(1);
}

int main(void)
{
    char *mem = 0;
    for (;;) {
        uint32_t h[2], a[16];
        if (get(h, sizeof h) || h[0] > 4096)
            return 0;
        uint32_t len = h[0], cmd = h[1];
        if (cmd == 8) {                 /* CREATE_RENDERER: the name (its length in bytes, vtest's one exception) */
            char name[4096];
            if (get(name, len))
                return 1;
            fprintf(stderr, "notgpu-stub: renderer for \"%.*s\"\n", (int)strnlen(name, len), name);
        } else if (cmd == 11 && len == 1 && !get(a, 4)) {
            reply(11, 3);
        } else if (cmd == 12 && len == 11 && !get(a, 44)) {
            int fd = memfd_create("notgpu-stub", MFD_CLOEXEC);
            if (fd < 0 || ftruncate(fd, a[10]) < 0 ||
                (mem = mmap(0, a[10], PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED)
                return 1;
            strcpy(mem, "stub wrote");
            reply(12, 1);
            char c = 0;
            struct iovec v = { &c, 1 };
            union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } cm;
            memset(&cm, 0, sizeof cm);
            struct msghdr m = { 0, 0, &v, 1, cm.b, sizeof cm.b, 0 };
            struct cmsghdr *ch = CMSG_FIRSTHDR(&m);
            ch->cmsg_level = SOL_SOCKET, ch->cmsg_type = SCM_RIGHTS, ch->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(ch), &fd, sizeof fd);
            if (sendmsg(3, &m, 0) != 1)
                return 1;
            close(fd);
        } else if (cmd == 7 && len == 2 && !get(a, 8)) {
            reply(7, !(mem && !strcmp(mem, "windows wrote")));
        } else {
            fprintf(stderr, "notgpu-stub: command %u (%u dwords): not one it knows\n", cmd, len);
            return 1;
        }
    }
}
