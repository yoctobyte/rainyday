/* i915maptest: a client maps i915's objects (ticket 0087): a GEM object
   (I915_GEM_CREATE, MMAP_OFFSET WB) and a dumb buffer (MODE_CREATE_DUMB,
   MAP_DUMB), each written through the mapping and read back through
   i915's own path (I915_GEM_PREAD), and the other way (PWRITE, then the
   mapping): the mapping is the object's memory. A GTT mapping (the
   aperture) is refused, as drmhost does not serve it.
     i915maptest [/dev/dri/card0]   (prints "i915maptest: ok") */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <drm/i915_drm.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("i915maptest: FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static int both_ways(int fd, uint32_t handle, uint64_t offset, size_t size, const char *what)
{
    uint8_t *m = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)offset);
    if (m == MAP_FAILED) {
        CHECK(0, "%s: mmap: %s", what, strerror(errno));
        return -1;
    }
    for (size_t i = 0; i < size; i++)
        m[i] = (uint8_t)(i * 7 + 3);
    static uint8_t buf[8 << 20];
    if (size > sizeof buf) {
        CHECK(0, "%s: %zu bytes: larger than the test's buffer", what, size);
        munmap(m, size);
        return -1;
    }
    struct drm_i915_gem_pread r = { .handle = handle, .offset = 0, .size = size, .data_ptr = (uintptr_t)buf };
    CHECK(ioctl(fd, DRM_IOCTL_I915_GEM_PREAD, &r) == 0, "%s: pread: %s", what, strerror(errno));
    size_t bad = 0;
    for (size_t i = 0; i < size; i++)
        bad += buf[i] != (uint8_t)(i * 7 + 3);
    CHECK(!bad, "%s: %zu of %zu bytes written through the mapping not what i915 reads", what, bad, size);
    for (size_t i = 0; i < size; i++)
        buf[i] = (uint8_t)(i * 13 + 1);
    struct drm_i915_gem_pwrite w = { .handle = handle, .offset = 0, .size = size, .data_ptr = (uintptr_t)buf };
    CHECK(ioctl(fd, DRM_IOCTL_I915_GEM_PWRITE, &w) == 0, "%s: pwrite: %s", what, strerror(errno));
    bad = 0;
    for (size_t i = 0; i < size; i++)
        bad += m[i] != (uint8_t)(i * 13 + 1);
    CHECK(!bad, "%s: %zu of %zu bytes i915 wrote not seen through the mapping", what, bad, size);
    munmap(m, size);
    printf("i915maptest: %s: %zu bytes, both ways\n", what, size);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int fd = open(argc > 1 ? argv[1] : "/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        printf("i915maptest: FAIL: open: %s\n", strerror(errno));
        return 1;
    }
    struct drm_i915_gem_create c = { .size = 256 << 10 };
    CHECK(ioctl(fd, DRM_IOCTL_I915_GEM_CREATE, &c) == 0, "GEM_CREATE: %s", strerror(errno));
    struct drm_i915_gem_mmap_offset o = { .handle = c.handle, .flags = I915_MMAP_OFFSET_WB };
    CHECK(ioctl(fd, DRM_IOCTL_I915_GEM_MMAP_OFFSET, &o) == 0, "MMAP_OFFSET WB: %s", strerror(errno));
    if (!fails)
        both_ways(fd, c.handle, o.offset, c.size, "GEM object (WB)");
    struct drm_i915_gem_mmap_offset g = { .handle = c.handle, .flags = I915_MMAP_OFFSET_GTT };
    if (ioctl(fd, DRM_IOCTL_I915_GEM_MMAP_OFFSET, &g) == 0) {
        void *m = mmap(0, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)g.offset);
        CHECK(m == MAP_FAILED, "a GTT mapping was served");
        if (m != MAP_FAILED)
            munmap(m, c.size);
        else
            printf("i915maptest: GTT mapping refused (%s)\n", strerror(errno));
    }
    struct drm_mode_create_dumb d = { .width = 640, .height = 480, .bpp = 32 };
    CHECK(ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &d) == 0, "CREATE_DUMB: %s", strerror(errno));
    struct drm_mode_map_dumb md = { .handle = d.handle };
    CHECK(ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) == 0, "MAP_DUMB: %s", strerror(errno));
    if (!fails)
        both_ways(fd, d.handle, md.offset, d.size, "dumb buffer");
    struct drm_gem_close gc = { .handle = c.handle };
    CHECK(ioctl(fd, DRM_IOCTL_GEM_CLOSE, &gc) == 0, "GEM_CLOSE: %s", strerror(errno));
    struct drm_mode_destroy_dumb dd = { .handle = d.handle };
    CHECK(ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd) == 0, "DESTROY_DUMB: %s", strerror(errno));
    if (fails)
        return 1;
    printf("i915maptest: ok\n");
    return 0;
}
