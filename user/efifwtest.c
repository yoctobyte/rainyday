/* /sys/firmware/efi: there when UEFI started the kernel, absent otherwise
   (systemd, grub-install, bootctl tell UEFI from BIOS by it). UNITENV=EFI=1
   (units.sh UEFI=1) expects it: fw_platform_size "64", efivars/ an empty
   directory, efivarfs not offered (its mount ENODEV: no runtime services,
   so no variable pretends to be there); without EFI=1 it must be absent. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("efifwtest: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)

int main(void)
{
    const char *e = getenv("EFI");
    int want = e && *e == '1';
    struct stat st;
    if (access("/sys/kernel", F_OK) != 0) {    /* (sysfs where the run has none) */
        mkdir("/sys", 0755);
        mount("sysfs", "/sys", "sysfs", 0, 0);
    }
    int there = stat("/sys/firmware/efi", &st) == 0 && S_ISDIR(st.st_mode);
    CHECK(there == want, "/sys/firmware/efi %s, booted %s", there ? "there" : "absent", want ? "by UEFI" : "otherwise");
    if (want && there) {
        char b[16] = "";
        int fd = open("/sys/firmware/efi/fw_platform_size", O_RDONLY);
        CHECK(fd >= 0 && read(fd, b, sizeof b - 1) > 0 && !strcmp(b, "64\n"), "fw_platform_size: '%s'", b);
        if (fd >= 0)
            close(fd);
        DIR *d = opendir("/sys/firmware/efi/efivars");
        int n = 0;
        struct dirent *de;
        while (d && (de = readdir(d)))
            n += strcmp(de->d_name, ".") && strcmp(de->d_name, "..");
        CHECK(d && n == 0, "efivars: %s, %d entries", d ? "a directory" : "absent", n);
        if (d)
            closedir(d);
        int r = mount("efivarfs", "/sys/firmware/efi/efivars", "efivarfs", 0, 0);
        CHECK(r < 0 && errno == ENODEV, "mount efivarfs: %d %s", r, strerror(errno));
    }
    if (!fails)
        printf("efifwtest: ok (%s)\n", want ? "UEFI" : "not UEFI");
    return fails != 0;
}
