/* Rainyday: Landlock (landlock.c), the checks the file and socket calls make. */
#ifndef RAINYDAY_LANDLOCK_H
#define RAINYDAY_LANDLOCK_H

#include <stdint.h>
#include "fs.h"

#define LL_EXECUTE     (1ull << 0)
#define LL_WRITE_FILE  (1ull << 1)
#define LL_READ_FILE   (1ull << 2)
#define LL_READ_DIR    (1ull << 3)
#define LL_REMOVE_DIR  (1ull << 4)
#define LL_REMOVE_FILE (1ull << 5)
#define LL_MAKE_CHAR   (1ull << 6)
#define LL_MAKE_DIR    (1ull << 7)
#define LL_MAKE_REG    (1ull << 8)
#define LL_MAKE_SOCK   (1ull << 9)
#define LL_MAKE_FIFO   (1ull << 10)
#define LL_MAKE_BLOCK  (1ull << 11)
#define LL_MAKE_SYM    (1ull << 12)
#define LL_REFER       (1ull << 13)
#define LL_TRUNCATE    (1ull << 14)
#define LL_IOCTL_DEV   (1ull << 15)    /* ABI 5: ioctl on a device file */
#define LL_BIND_TCP    (1ull << 0)
#define LL_CONNECT_TCP (1ull << 1)
#define LL_SCOPE_ABSTRACT_UNIX (1ull << 0)   /* ABI 6 */
#define LL_SCOPE_SIGNAL        (1ull << 1)

struct proc;
struct lldomain;
long sys_landlock_create_ruleset(unsigned long uattr, uint64_t size, uint32_t flags);
long sys_landlock_add_rule(long rfd, int type, unsigned long uattr, uint32_t flags);
long sys_landlock_restrict_self(long rfd, uint32_t flags);
void landlock_fork(struct proc *c, struct proc *p);
void landlock_release(struct proc *p);
void landlock_file_close(struct file *f);
int landlock_path(struct path p, uint64_t want);                         /* the object at p */
int landlock_parent(struct path dir, const char *path, uint64_t want);   /* the directory path is in */
uint64_t landlock_make_right(uint32_t mode);
int landlock_move(struct path odir, const char *opath, struct path ndir, const char *npath, int link,
                  int exchange);
int landlock_net(uint64_t right, uint16_t port);
int landlock_may_trace(struct proc *q);
struct lldomain *landlock_hold(struct lldomain *d);     /* (a socket's creator's, 0209) */
void landlock_put(struct lldomain *d);
int landlock_scope_unix(struct lldomain *server);       /* 0, or -EPERM: an abstract socket outside the scope */
int landlock_scope_signal(struct proc *q);              /* 0, or -EPERM */
int landlock_mount(void);                 /* the mount tree changed: -EPERM in a file-handling domain */
/* (each 0 when allowed, else -EACCES or -EXDEV) */

#endif
