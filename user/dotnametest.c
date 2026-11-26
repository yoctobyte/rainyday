/* Rainyday: "." and ".." are never made as names (a fuzzer finding, ticket
   0055: a regular file named "." in a directory, which then no one could
   remove). Each call that makes a name, given "." or "..", must fail and
   leave the directory as it was. renameat2's flags hold (they were
   dropped: NOREPLACE replaced). Prints "dotnametest: ok". */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static int bad;

static void check(const char *what, const char *name, long r)
{
    struct stat st;
    int odd = r >= 0 || (stat(name, &st) == 0 && !S_ISDIR(st.st_mode));
    if (odd) {
        printf("dotnametest: FAIL %s \"%s\": %ld (%s)\n", what, name, r, r < 0 ? strerror(errno) : "made");
        bad++;
    }
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    char dir[] = "/tmp/dotnameXXXXXX";
    if (!mkdtemp(dir) || chdir(dir) < 0 || mkdir("d", 0755) < 0 || chdir("d") < 0)
        return printf("dotnametest: FAIL setup: %s\n", strerror(errno)), 1;
    close(open("../f", O_CREAT | O_RDWR, 0644));
    (void)!symlink("x", "../l");
    const char *names[] = { ".", "..", "./", "../", "/tmp/.", 0 };
    for (int i = 0; names[i]; i++) {
        const char *n = names[i];
        check("open O_CREAT|O_EXCL", n, open(n, O_CREAT | O_EXCL | O_RDWR, 0644));
        check("creat", n, creat(n, 0644));
        check("mknod", n, mknod(n, S_IFREG | 0644, 0));
        check("mkfifo", n, mkfifo(n, 0644));
        check("mkdir", n, mkdir(n, 0755));
        check("link", n, link("../f", n));
        check("linkat empty path", n, ({ int f = open("../f", O_RDONLY); long r = linkat(f, "", AT_FDCWD, n, AT_EMPTY_PATH); close(f); r; }));
        check("symlink", n, symlink("../f", n));
        check("rename", n, ({ close(open("g", O_CREAT | O_RDWR, 0644)); long r = rename("g", n); unlink("g"); r; }));
        check("rename noreplace", n, ({ close(open("g", O_CREAT | O_RDWR, 0644)); long r = renameat2(AT_FDCWD, "g", AT_FDCWD, n, RENAME_NOREPLACE); unlink("g"); r; }));
        check("rename exchange", n, ({ close(open("g", O_CREAT | O_RDWR, 0644)); long r = renameat2(AT_FDCWD, "g", AT_FDCWD, n, RENAME_EXCHANGE); unlink("g"); r; }));
        int t = open(".", O_TMPFILE | O_RDWR, 0644);
        if (t >= 0) {
            char p[64];
            snprintf(p, sizeof p, "/proc/self/fd/%d", t);
            check("linkat O_TMPFILE", n, linkat(AT_FDCWD, p, AT_FDCWD, n, AT_SYMLINK_FOLLOW));
            close(t);
        }
        int s = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un a = { AF_UNIX };
        strcpy(a.sun_path, n);
        check("bind", n, bind(s, (struct sockaddr *)&a, sizeof a));
        close(s);
    }
    /* renameat2's flags hold */
    {
        close(open("x", O_CREAT | O_RDWR, 0644));
        int f = open("y", O_CREAT | O_RDWR, 0644);
        (void)!write(f, "y", 1);
        close(f);
        long r = renameat2(AT_FDCWD, "x", AT_FDCWD, "y", RENAME_NOREPLACE);
        struct stat sx, sy;
        if (r != -1 || errno != EEXIST || stat("x", &sx) < 0 || stat("y", &sy) < 0 || sy.st_size != 1) {
            printf("dotnametest: FAIL RENAME_NOREPLACE onto a name: %ld\n", r);
            bad++;
        }
        if (renameat2(AT_FDCWD, "x", AT_FDCWD, "z", RENAME_NOREPLACE) < 0 || stat("z", &sx) < 0) {
            printf("dotnametest: FAIL RENAME_NOREPLACE to a free name: %s\n", strerror(errno));
            bad++;
        }
        /* a file and a directory in another directory swap */
        mkdir("../e", 0755);
        close(open("../e/in", O_CREAT | O_RDWR, 0644));
        struct stat pd0, pd1;
        stat("..", &pd0);
        r = renameat2(AT_FDCWD, "y", AT_FDCWD, "../e", RENAME_EXCHANGE);
        stat("..", &pd1);
        struct stat se, sye;
        if (r < 0 || stat("y", &sye) < 0 || !S_ISDIR(sye.st_mode) || stat("y/in", &se) < 0 ||
            stat("../e", &se) < 0 || !S_ISREG(se.st_mode) || se.st_size != 1 ||
            pd1.st_nlink != pd0.st_nlink - 1) {
            printf("dotnametest: FAIL RENAME_EXCHANGE: %ld (%s)\n", r, r < 0 ? strerror(errno) : "swapped wrong");
            bad++;
        }
        struct stat here, yp;
        if (stat(".", &here) == 0 && stat("y/..", &yp) == 0 && here.st_ino != yp.st_ino) {
            printf("dotnametest: FAIL RENAME_EXCHANGE: the moved directory's .. not its new parent\n");
            bad++;
        }
        if (renameat2(AT_FDCWD, "z", AT_FDCWD, "nothere", RENAME_EXCHANGE) != -1 || errno != ENOENT) {
            printf("dotnametest: FAIL RENAME_EXCHANGE with a name missing\n");
            bad++;
        }
        if (renameat2(AT_FDCWD, "z", AT_FDCWD, "w", 1u << 7) != -1 || errno != EINVAL ||
            renameat2(AT_FDCWD, "z", AT_FDCWD, "w", RENAME_NOREPLACE | RENAME_EXCHANGE) != -1 || errno != EINVAL) {
            printf("dotnametest: FAIL renameat2 bad flags not EINVAL\n");
            bad++;
        }
        unlink("y/in"), rmdir("y"), unlink("z"), unlink("../e");
    }

    /* the directory: only what was put there */
    if (chdir("..") < 0 || rmdir("d") < 0) {
        printf("dotnametest: FAIL rmdir d: %s\n", strerror(errno));
        bad++;
    }
    unlink("f"), unlink("l");
    if (chdir("/") < 0 || rmdir(dir) < 0) {
        printf("dotnametest: FAIL rmdir %s: %s\n", dir, strerror(errno));
        bad++;
    }
    if (!bad)
        printf("dotnametest: ok\n");
    return bad != 0;
}
