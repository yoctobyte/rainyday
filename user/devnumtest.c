/* devnumtest: device numbers whole through mknod, stat and statx, as
   Linux's 32-bit dev_t (major 12 bits, minor 20): a minor over 255 kept
   (systemd's test-udev.py, makedev(4095, 89999)), the small ones as ever.
   On the directory given (default /tmp). Needs CAP_MKNOD. Ticket 0070.
   Passes on Linux. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("devnumtest: FAIL %s (errno %d)\n", what, errno);
        bad = 1;
    }
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "/tmp";
    static const unsigned nums[][2] = { { 1, 3 }, { 4095, 89999 }, { 0, 256 }, { 254, 1048575 }, { 8, 0 } };
    for (unsigned i = 0; i < sizeof nums / sizeof nums[0]; i++) {
        char path[256], what[128];
        snprintf(path, sizeof path, "%s/devnum%u", dir, i);
        unlink(path);
        dev_t d = makedev(nums[i][0], nums[i][1]);
        snprintf(what, sizeof what, "%u:%u mknod", nums[i][0], nums[i][1]);
        if (mknod(path, S_IFCHR | 0600, d) < 0) {
            check(what, 0);
            continue;
        }
        struct stat st;
        snprintf(what, sizeof what, "%u:%u stat", nums[i][0], nums[i][1]);
        check(what, stat(path, &st) == 0 && st.st_rdev == d);
        struct statx sx;
        snprintf(what, sizeof what, "%u:%u statx", nums[i][0], nums[i][1]);
        check(what, statx(AT_FDCWD, path, 0, STATX_BASIC_STATS, &sx) == 0 &&
                    sx.stx_rdev_major == nums[i][0] && sx.stx_rdev_minor == nums[i][1]);
        snprintf(what, sizeof what, "%u:%u statx st_dev", nums[i][0], nums[i][1]);
        check(what, makedev(sx.stx_dev_major, sx.stx_dev_minor) == st.st_dev);
        unlink(path);
    }
    printf("devnumtest: %s\n", bad ? "FAIL" : "ok");
    return bad;
}
