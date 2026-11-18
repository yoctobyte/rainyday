/* Rainyday: memfd seals and /proc/sys/kernel/overflowuid.
   A memfd made with MFD_ALLOW_SEALING takes seals (F_ADD_SEALS) and keeps
   to them: SHRINK, GROW, WRITE (write, ftruncate, a shared writable
   mapping); without the flag it is sealed against seals; a pipe has none
   (EINVAL). overflowuid and overflowgid read 65534.
   Prints "sealtest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#define F_GET_SEALS 1034
#define F_SEAL_SEAL 1
#define F_SEAL_SHRINK 2
#define F_SEAL_GROW 4
#define F_SEAL_WRITE 8
#endif

static int fail(const char *what)
{
    printf("sealtest: FAIL %s (errno %d)\n", what, errno);
    return 1;
}

int main(void)
{
    int fd = memfd_create("t", MFD_ALLOW_SEALING);
    if (fd < 0)
        return fail("memfd_create");
    if (fcntl(fd, F_GET_SEALS) != 0)
        return fail("new seals not 0");
    if (write(fd, "hello world", 11) != 11)
        return fail("write");
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) < 0 || fcntl(fd, F_GET_SEALS) != F_SEAL_SHRINK)
        return fail("add SHRINK");
    if (ftruncate(fd, 4) == 0 || errno != EPERM)
        return fail("SHRINK let ftruncate shrink");
    if (ftruncate(fd, 64) < 0)
        return fail("SHRINK stopped growing");
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_GROW) < 0)
        return fail("add GROW");
    if (pwrite(fd, "x", 1, 64) >= 0 || errno != EPERM)
        return fail("GROW let a write grow it");
    if (pwrite(fd, "H", 1, 0) != 1)
        return fail("GROW stopped a write inside");
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SEAL) < 0)
        return fail("add WRITE, SEAL");
    if (pwrite(fd, "h", 1, 0) >= 0 || errno != EPERM)
        return fail("WRITE let a write through");
    if (mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) != MAP_FAILED || errno != EPERM)
        return fail("WRITE let a shared writable mapping be made");
    char *m = mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED || memcmp(m, "Hello world", 11) != 0)
        return fail("a read-only mapping of the sealed file");
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) == 0 || errno != EPERM)
        return fail("SEAL let more seals on");
    close(fd);

    fd = memfd_create("u", 0);
    if (fd < 0 || fcntl(fd, F_GET_SEALS) != F_SEAL_SEAL)
        return fail("without ALLOW_SEALING: not F_SEAL_SEAL");
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE) == 0 || errno != EPERM)
        return fail("without ALLOW_SEALING: sealed anyway");
    close(fd);
    int p[2];
    if (pipe(p) < 0 || fcntl(p[0], F_GET_SEALS) != -1 || errno != EINVAL)
        return fail("a pipe's seals: not EINVAL");

    char buf[32] = "";
    FILE *f = fopen("/proc/sys/kernel/overflowuid", "r");
    if (!f || !fgets(buf, sizeof buf, f) || strcmp(buf, "65534\n") != 0)
        return fail("/proc/sys/kernel/overflowuid");
    fclose(f);
    f = fopen("/proc/sys/kernel/overflowgid", "r");
    if (!f || !fgets(buf, sizeof buf, f) || strcmp(buf, "65534\n") != 0)
        return fail("/proc/sys/kernel/overflowgid");
    fclose(f);

    printf("sealtest: ok\n");
    return 0;
}
