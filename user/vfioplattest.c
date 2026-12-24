/* Rainyday: a chip's device handed to a process (dev/vfio_platform.c):
   who may open it, what of it can be mapped, its DMA memory zeroed for each
   owner and not cached away, its interrupt's calls. Nothing is asked of the
   device itself (drivers/usbhid does: archtest.sh armv6). */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fcntl.h>
#include <linux/vfio.h>
#include <rainyday/vfio_platform.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define NODE "/dev/vfio/platform-0"
#define MIB2 (2u << 20)
#define AT(region) ((off_t)(region) << 40)

static int bad;
static void check(int ok, const char *what)
{
    if (!ok) {
        printf("vfioplattest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

static int irqs(int fd, uint32_t flags, uint32_t index, uint32_t count, int ev)
{
    struct { struct vfio_irq_set s; int fd; } a;
    memset(&a, 0, sizeof a);
    a.s.argsz = sizeof(struct vfio_irq_set) + 4;
    a.s.flags = flags;
    a.s.index = index;
    a.s.count = count;
    memcpy((char *)&a + sizeof(struct vfio_irq_set), &ev, 4);
    return ioctl(fd, VFIO_DEVICE_SET_IRQS, &a);
}

int main(void)
{
    int fd = open(NODE, O_RDWR | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT) {
        printf("vfioplattest: no such device here\nvfioplattest: ok\n");
        return 0;
    }
    check(fd >= 0, "opening it");
    check(open(NODE, O_RDWR) < 0 && errno == EBUSY, "a second owner refused");

    struct vfio_device_info di = { .argsz = sizeof di };
    check(ioctl(fd, VFIO_DEVICE_GET_INFO, &di) == 0 && di.flags & VFIO_DEVICE_FLAGS_PLATFORM && di.num_regions == 2, "its info");
    struct rainyday_vfio_platform p;
    check(ioctl(fd, RAINYDAY_VFIO_PLATFORM_INFO, &p) == 0 && p.dma_size == MIB2 && p.dma_bus && p.compatible[0], "its DMA memory's place");
    struct vfio_region_info r = { .argsz = sizeof r, .index = 0 }, r1 = { .argsz = sizeof r1, .index = 1 }, r2 = { .argsz = sizeof r2, .index = 2 };
    check(ioctl(fd, VFIO_DEVICE_GET_REGION_INFO, &r) == 0 && r.offset == 0 && r.size >= 4096, "region 0");
    check(ioctl(fd, VFIO_DEVICE_GET_REGION_INFO, &r1) == 0 && (off_t)r1.offset == AT(1) && r1.size == MIB2, "region 1");
    check(ioctl(fd, VFIO_DEVICE_GET_REGION_INFO, &r2) < 0 && errno == EINVAL, "no region 2");

    /* nothing beyond a region, no code, no private copy, no calls that read or write */
    int rw = PROT_READ | PROT_WRITE;
    check(mmap(0, r.size + 4096, rw, MAP_SHARED, fd, 0) == MAP_FAILED, "more than the registers refused");
    check(mmap(0, 4096, rw, MAP_SHARED, fd, (off_t)r.size) == MAP_FAILED, "past the registers refused");
    check(mmap(0, 8192, rw, MAP_SHARED, fd, AT(1) + MIB2 - 4096) == MAP_FAILED, "past the DMA memory refused");
    check(mmap(0, 4096, rw, MAP_SHARED, fd, AT(2)) == MAP_FAILED, "a third region refused");
    check(mmap(0, 4096, rw | PROT_EXEC, MAP_SHARED, fd, AT(1)) == MAP_FAILED, "code there refused");
    check(mmap(0, 4096, rw, MAP_PRIVATE, fd, AT(1)) == MAP_FAILED, "a private mapping refused");
    char b[4];
    check(pread(fd, b, 4, 0) < 0 && pwrite(fd, b, 4, 0) < 0, "read and write refused");

    /* two mappings of the DMA memory are the same memory; a child does not get it */
    uint32_t *m = mmap(0, MIB2, rw, MAP_SHARED, fd, AT(1)), *n = mmap(0, 4096, rw, MAP_SHARED, fd, AT(1) + MIB2 - 4096);
    check(m != MAP_FAILED && n != MAP_FAILED, "mapping the DMA memory");
    if (bad)
        return 1;
    size_t dirty = 0, words = MIB2 / 4;
    for (size_t i = 0; i < words; i++)
        dirty += m[i] != 0;
    check(!dirty, "the DMA memory zeroed");
    memset(m, 0xA5, MIB2);
    check(n[0] == 0xA5A5A5A5 && n[1023] == 0xA5A5A5A5, "both mappings one memory");

    /* the interrupt */
    int ev = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    uint64_t v = 0;
    uint32_t trigger = VFIO_IRQ_SET_ACTION_TRIGGER, none = VFIO_IRQ_SET_DATA_NONE, evfd = VFIO_IRQ_SET_DATA_EVENTFD;
    if (di.num_irqs) {
        check(irqs(fd, none | VFIO_IRQ_SET_ACTION_UNMASK, 0, 1, 0) < 0, "unmasking before it is asked for");
        check(irqs(fd, evfd | trigger, 1, 1, ev) < 0, "no interrupt 1");
        check(irqs(fd, evfd | trigger, 0, 1, fd) < 0, "an eventfd wanted");
        check(irqs(fd, evfd | trigger, 0, 1, ev) == 0, "its interrupt");
        check(irqs(fd, none | trigger, 0, 1, 0) == 0 && read(ev, &v, 8) == 8 && v == 1, "fired as a test");
        check(irqs(fd, none | VFIO_IRQ_SET_ACTION_MASK, 0, 1, 0) == 0 && irqs(fd, none | VFIO_IRQ_SET_ACTION_UNMASK, 0, 1, 0) == 0, "masked and unmasked");
        check(irqs(fd, none | trigger, 0, 0, 0) == 0 && irqs(fd, none | trigger, 0, 1, 0) < 0, "given back");
    }
    check(ioctl(fd, VFIO_DEVICE_RESET) == 0, "its reset");

    /* closed, its mappings hold it; the next owner finds zeros; not a user without the capability */
    close(fd);
    check(open(NODE, O_RDWR) < 0 && errno == EBUSY, "still held by its mappings");
    munmap(m, MIB2);
    munmap(n, 4096);
    fd = open(NODE, O_RDWR | O_CLOEXEC);
    check(fd >= 0, "opening it again");
    m = mmap(0, MIB2, PROT_READ, MAP_SHARED, fd, AT(1));
    check(m != MAP_FAILED, "mapping it again");
    dirty = 0;
    for (size_t i = 0; m != MAP_FAILED && i < words; i++)
        dirty += m[i] != 0;
    check(!dirty, "the last owner's data gone");
    munmap(m, MIB2);
    close(fd);
    chmod(NODE, 0666);
    pid_t c = fork();
    if (!c)
        _exit(setgid(1234) || setuid(1234) ? 2 : open(NODE, O_RDWR) < 0 && errno == EPERM ? 0 : 1);
    int st = -1;
    waitpid(c, &st, 0);
    chmod(NODE, 0600);
    check(st == 0, "a user without CAP_SYS_RAWIO refused");
    printf("vfioplattest: %s\n", bad ? "FAIL" : "ok");
    return bad;
}
