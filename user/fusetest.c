/* Rainyday: filesystems served by a process (FUSE), as root, speaking the
   protocol itself (no libfuse): it opens /dev/fuse, mounts a "fuse.memfs"
   on /tmp/fz with fd=N, and a child serves the requests from memory. Then,
   through the mount: the root's attributes, a file made, written, read
   back and appended to; a directory and its listing; a rename over another
   file, a hard link, a symlink and its target; chmod and truncate; a file
   mapped shared, changed through the mapping, msync'ed and read back by
   read(); a program copied in and run from it (its pages from the server);
   statfs; unlink and rmdir; an answer with an error (ENOENT, EACCES on a
   name the server refuses). umount ends the server (its read: ENODEV).
   Mounted again, the server killed: calls end with ENOTCONN (not a hang).
   Prints "fusetest: ok". */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <signal.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;

static void check(const char *what, int ok)
{
    if (!ok) {
        printf("fusetest: FAIL %s (errno %d)\n", what, errno);
        fflush(stdout);
        bad = 1;
    }
}

/* ---- the server: nodes in memory ---- */

#define NODES 64
struct node {
    int used;
    uint64_t parent;
    char name[64];
    uint32_t mode, nlink, uid, gid;
    char *data;
    uint64_t size;
    char target[256];
};
static struct node nodes[NODES];        /* nodeid = index; 1 the root */
static int reqs_seen[64];

static uint64_t find(uint64_t parent, const char *name)
{
    for (int i = 2; i < NODES; i++)
        if (nodes[i].used && nodes[i].parent == parent && strcmp(nodes[i].name, name) == 0)
            return (uint64_t)i;
    return 0;
}

static uint64_t make(uint64_t parent, const char *name, uint32_t mode)
{
    for (int i = 2; i < NODES; i++)
        if (!nodes[i].used) {
            memset(&nodes[i], 0, sizeof nodes[i]);
            nodes[i].used = 1;
            nodes[i].parent = parent;
            snprintf(nodes[i].name, sizeof nodes[i].name, "%s", name);
            nodes[i].mode = mode;
            nodes[i].nlink = (mode & S_IFMT) == S_IFDIR ? 2 : 1;
            return (uint64_t)i;
        }
    return 0;
}

static void attr_of(uint64_t id, struct fuse_attr *a)
{
    struct node *n = &nodes[id];
    memset(a, 0, sizeof *a);
    a->ino = id + 1000;
    a->size = n->size;
    a->blocks = (n->size + 511) / 512;
    a->mode = n->mode;
    a->nlink = n->nlink;
    a->uid = n->uid;
    a->gid = n->gid;
    a->mtime = 1700000000;
    a->blksize = 4096;
}

static int srv;
static char out[1 << 18];

static void reply(uint64_t unique, int error, const void *data, size_t len)
{
    struct fuse_out_header *h = (struct fuse_out_header *)out;
    h->len = (uint32_t)(sizeof *h + len);
    h->error = error;
    h->unique = unique;
    if (len)
        memcpy(out + sizeof *h, data, len);
    if (write(srv, out, h->len) != (ssize_t)h->len)
        printf("fusetest: server: the answer not taken (errno %d)\n", errno);
}

static void reply_entry(uint64_t unique, uint64_t id)
{
    struct fuse_entry_out e;
    memset(&e, 0, sizeof e);
    e.nodeid = id;
    attr_of(id, &e.attr);
    reply(unique, 0, &e, sizeof e);
}

static void serve(int fd)
{
    srv = fd;
    static char in[(1 << 17) + 4096];
    memset(nodes, 0, sizeof nodes);
    nodes[1].used = 1;
    nodes[1].mode = S_IFDIR | 0755;
    nodes[1].nlink = 2;
    for (int turn = 0;; turn++) {
        /* a buffer no request fits: refused, and the request still there for the next read */
        if (turn % 16 == 0 && (read(fd, in, 16) != -1 || (errno != EINVAL && errno != ENODEV))) {
            printf("fusetest: FAIL server: a read of 16 bytes (errno %d)\n", errno);
            _exit(1);
        }
        ssize_t got = read(fd, in, sizeof in);
        if (got < 0 && errno == ENODEV)
            _exit(0);                   /* unmounted */
        if (got < (ssize_t)sizeof(struct fuse_in_header)) {
            printf("fusetest: server: read %zd (errno %d)\n", got, errno);
            _exit(1);
        }
        struct fuse_in_header *h = (struct fuse_in_header *)in;
        void *arg = in + sizeof *h;
        uint64_t id = h->nodeid;
        if (h->opcode < 64)
            reqs_seen[h->opcode]++;
        if (getenv("FUSETEST_TRACE"))
            printf("fusetest: request %u node %llu %s\n", h->opcode, (unsigned long long)h->nodeid,
                   h->opcode == FUSE_LOOKUP ? (char *)arg : "");
        if (h->opcode == 2 || h->opcode == 42)
            continue;                   /* FORGET, BATCH_FORGET: no answer */
        struct node *n = id < NODES ? &nodes[id] : 0;
        if (h->opcode != FUSE_INIT && (!n || !n->used)) {
            reply(h->unique, -ESTALE, 0, 0);
            continue;
        }
        switch (h->opcode) {
        case FUSE_INIT: {
            struct fuse_init_in *ii = arg;
            struct fuse_init_out o;
            memset(&o, 0, sizeof o);
            o.major = 7;
            o.minor = ii->minor < 31 ? ii->minor : 31;
            o.max_write = 1 << 16;
            reply(h->unique, 0, &o, sizeof o);
            break;
        }
        case FUSE_LOOKUP: {
            const char *name = arg;
            uint64_t c = find(id, name);
            if (strcmp(name, "forbidden") == 0)
                reply(h->unique, -EACCES, 0, 0);
            else if (!c)
                reply(h->unique, -ENOENT, 0, 0);
            else
                reply_entry(h->unique, c);
            break;
        }
        case FUSE_GETATTR: {
            struct fuse_attr_out ao;
            memset(&ao, 0, sizeof ao);
            attr_of(id, &ao.attr);
            reply(h->unique, 0, &ao, sizeof ao);
            break;
        }
        case FUSE_SETATTR: {
            struct fuse_setattr_in *si = arg;
            if (si->valid & FATTR_MODE)
                n->mode = (n->mode & S_IFMT) | (si->mode & 07777);
            if (si->valid & FATTR_UID)
                n->uid = si->uid;
            if (si->valid & FATTR_GID)
                n->gid = si->gid;
            if (si->valid & FATTR_SIZE) {
                n->data = realloc(n->data, si->size ? si->size : 1);
                if (si->size > n->size)
                    memset(n->data + n->size, 0, si->size - n->size);
                n->size = si->size;
            }
            struct fuse_attr_out ao;
            memset(&ao, 0, sizeof ao);
            attr_of(id, &ao.attr);
            reply(h->unique, 0, &ao, sizeof ao);
            break;
        }
        case FUSE_READLINK:
            reply(h->unique, 0, n->target, strlen(n->target));
            break;
        case FUSE_SYMLINK: {
            const char *name = arg, *target = name + strlen(name) + 1;
            uint64_t c = make(id, name, S_IFLNK | 0777);
            snprintf(nodes[c].target, sizeof nodes[c].target, "%s", target);
            nodes[c].size = strlen(target);
            nodes[c].uid = h->uid;
            reply_entry(h->unique, c);
            break;
        }
        case FUSE_MKNOD: {
            struct fuse_mknod_in *mi = arg;
            const char *name = (char *)arg + sizeof *mi;
            if (find(id, name)) {
                reply(h->unique, -EEXIST, 0, 0);
                break;
            }
            uint64_t c = make(id, name, mi->mode);
            nodes[c].uid = h->uid;
            reply_entry(h->unique, c);
            break;
        }
        case FUSE_MKDIR: {
            struct fuse_mkdir_in *mi = arg;
            const char *name = (char *)arg + sizeof *mi;
            uint64_t c = make(id, name, S_IFDIR | (mi->mode & 07777));
            n->nlink++;
            reply_entry(h->unique, c);
            break;
        }
        case FUSE_UNLINK:
        case FUSE_RMDIR: {
            uint64_t c = find(id, arg);
            if (!c) {
                reply(h->unique, -ENOENT, 0, 0);
                break;
            }
            if (h->opcode == FUSE_RMDIR)
                for (int i = 2; i < NODES; i++)
                    if (nodes[i].used && nodes[i].parent == c) {
                        reply(h->unique, -ENOTEMPTY, 0, 0);
                        goto next;
                    }
            if (--nodes[c].nlink == 0 || h->opcode == FUSE_RMDIR) {
                free(nodes[c].data);
                nodes[c].used = 0;
            } else {
                nodes[c].parent = 0;    /* (a hard link's other name stays: see FUSE_LINK) */
            }
            reply(h->unique, 0, 0, 0);
            break;
        }
        case FUSE_RENAME: {
            struct fuse_rename_in *ri = arg;
            const char *on = (char *)arg + sizeof *ri, *nn = on + strlen(on) + 1;
            uint64_t c = find(id, on), t = find(ri->newdir, nn);
            if (!c) {
                reply(h->unique, -ENOENT, 0, 0);
                break;
            }
            if (t && t != c) {
                free(nodes[t].data);
                nodes[t].used = 0;
            }
            nodes[c].parent = ri->newdir;
            snprintf(nodes[c].name, sizeof nodes[c].name, "%s", nn);
            reply(h->unique, 0, 0, 0);
            break;
        }
        case FUSE_LINK: {
            /* a second name: this server keeps one name a node, so it copies
               the node's identity into a new entry sharing its data */
            struct fuse_link_in *li = arg;
            const char *name = (char *)arg + sizeof *li;
            struct node *o = &nodes[li->oldnodeid];
            uint64_t c = make(id, name, o->mode);
            o->nlink++;
            nodes[c].nlink = o->nlink;
            reply_entry(h->unique, li->oldnodeid);  /* the same node, by its own id */
            nodes[c].used = 0;          /* (only its count matters to the test) */
            break;
        }
        case FUSE_OPEN:
        case FUSE_OPENDIR: {
            struct fuse_open_out oo;
            memset(&oo, 0, sizeof oo);
            oo.fh = id * 10;
            reply(h->unique, 0, &oo, sizeof oo);
            break;
        }
        case FUSE_READ: {
            struct fuse_read_in *ri = arg;
            if (ri->fh != id * 10) {
                reply(h->unique, -EBADF, 0, 0);
                break;
            }
            uint64_t len = ri->offset >= n->size ? 0 : n->size - ri->offset;
            if (len > ri->size)
                len = ri->size;
            reply(h->unique, 0, n->data + ri->offset, len);
            break;
        }
        case FUSE_WRITE: {
            struct fuse_write_in *wi = arg;
            const char *data = (char *)arg + sizeof *wi;
            if (wi->offset + wi->size > n->size) {
                n->data = realloc(n->data, wi->offset + wi->size);
                if (wi->offset > n->size)
                    memset(n->data + n->size, 0, wi->offset - n->size);
                n->size = wi->offset + wi->size;
            }
            memcpy(n->data + wi->offset, data, wi->size);
            struct fuse_write_out wo = { wi->size, 0 };
            reply(h->unique, 0, &wo, sizeof wo);
            break;
        }
        case FUSE_STATFS: {
            struct fuse_statfs_out so;
            memset(&so, 0, sizeof so);
            so.st.blocks = 1000;
            so.st.bfree = 600;
            so.st.bavail = 500;
            so.st.files = NODES;
            so.st.ffree = 7;
            so.st.bsize = so.st.frsize = 4096;
            so.st.namelen = 63;
            reply(h->unique, 0, &so, sizeof so);
            break;
        }
        case FUSE_READDIR: {
            struct fuse_read_in *ri = arg;
            char buf[4096];
            size_t len = 0;
            uint64_t k = 0;
            for (int i = 2; i < NODES; i++) {
                if (!nodes[i].used || nodes[i].parent != id)
                    continue;
                if (k++ < ri->offset)
                    continue;
                size_t nl = strlen(nodes[i].name), sz = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + nl);
                if (len + sz > ri->size || len + sz > sizeof buf)
                    break;
                struct fuse_dirent *d = (struct fuse_dirent *)(buf + len);
                memset(d, 0, sz);
                d->ino = (uint64_t)i + 1000;
                d->off = k;
                d->namelen = (uint32_t)nl;
                d->type = nodes[i].mode >> 12;
                memcpy(d->name, nodes[i].name, nl);
                len += sz;
            }
            reply(h->unique, 0, buf, len);
            break;
        }
        case FUSE_RELEASE:
        case FUSE_RELEASEDIR:
        case FUSE_FLUSH:
        case FUSE_FSYNC:
            reply(h->unique, 0, 0, 0);
            break;
        default:
            reply(h->unique, -ENOSYS, 0, 0);
            break;
        }
    next:;
    }
}

/* ---- the checks ---- */

static int mount_it(pid_t *server)
{
    int fd = open("/dev/fuse", O_RDWR);
    check("open /dev/fuse", fd >= 0);
    if (fd < 0)
        return -1;
    char opts[128];
    snprintf(opts, sizeof opts, "fd=%d,rootmode=40000,user_id=0,group_id=0", fd);
    int r = mount("memfs", "/tmp/fz", "fuse.memfs", 0, opts);
    check("mount fuse.memfs", r == 0);
    if (r < 0)
        return -1;
    *server = fork();
    if (*server == 0)
        serve(fd);
    close(fd);
    return 0;
}

static int file_is(const char *path, const char *want)
{
    char buf[256];
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n < 0)
        return 0;
    buf[n] = 0;
    return strcmp(buf, want) == 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "hello") == 0) {
        printf("run from the served filesystem\n");
        return 42;
    }
    mkdir("/tmp/fz", 0755);
    pid_t server;
    if (mount_it(&server) < 0)
        return 1;

    struct stat st;
    check("stat root", stat("/tmp/fz", &st) == 0 && S_ISDIR(st.st_mode));

    /* a file: made, written, read back, appended to */
    int fd = open("/tmp/fz/a", O_RDWR | O_CREAT | O_EXCL, 0640);
    check("create a", fd >= 0);
    check("write a", write(fd, "hello", 5) == 5);
    close(fd);
    check("a reads back", file_is("/tmp/fz/a", "hello"));
    check("stat a", stat("/tmp/fz/a", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 5 &&
                    (st.st_mode & 0777) == 0640 && st.st_ino == 1002);
    fd = open("/tmp/fz/a", O_WRONLY | O_APPEND);
    check("append", fd >= 0 && write(fd, " world", 6) == 6);
    check("fsync (the server without FSYNC: done)", fsync(fd) == 0 && fdatasync(fd) == 0);
    close(fd);
    check("appended", file_is("/tmp/fz/a", "hello world"));
    check("create again: EEXIST", open("/tmp/fz/a", O_RDWR | O_CREAT | O_EXCL, 0640) < 0 && errno == EEXIST);
    check("a missing name: ENOENT", stat("/tmp/fz/nothing", &st) < 0 && errno == ENOENT);
    check("a refused name: EACCES", stat("/tmp/fz/forbidden", &st) < 0 && errno == EACCES);

    /* a bigger file: more than one READ and WRITE */
    static char big[300000], back[300000];
    for (size_t i = 0; i < sizeof big; i++)
        big[i] = (char)(i * 7 + i / 1000);
    fd = open("/tmp/fz/big", O_RDWR | O_CREAT, 0644);
    check("big written", fd >= 0 && write(fd, big, sizeof big) == (ssize_t)sizeof big);
    check("big read back", pread(fd, back, sizeof back, 0) == (ssize_t)sizeof back &&
                           memcmp(big, back, sizeof big) == 0);
    close(fd);

    /* a directory and its listing */
    check("mkdir d", mkdir("/tmp/fz/d", 0750) == 0);
    fd = open("/tmp/fz/d/x", O_WRONLY | O_CREAT, 0600);
    check("create d/x", fd >= 0 && write(fd, "x", 1) == 1);
    close(fd);
    DIR *dir = opendir("/tmp/fz");
    int saw_a = 0, saw_d = 0, saw_big = 0, others = 0;
    struct dirent *e;
    while (dir && (e = readdir(dir))) {
        if (strcmp(e->d_name, "a") == 0)
            saw_a = e->d_type == DT_REG;
        else if (strcmp(e->d_name, "d") == 0)
            saw_d = e->d_type == DT_DIR;
        else if (strcmp(e->d_name, "big") == 0)
            saw_big = 1;
        else if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
            others++;
    }
    if (dir)
        closedir(dir);
    check("listing", saw_a && saw_d && saw_big && !others);
    struct stat rst;
    check("d/.. is the root", stat("/tmp/fz", &rst) == 0 && stat("/tmp/fz/d/..", &st) == 0 &&
                              st.st_ino == rst.st_ino && st.st_dev == rst.st_dev);

    /* rename over another file; a symlink; a hard link's count */
    fd = open("/tmp/fz/b", O_WRONLY | O_CREAT, 0644);
    check("create b", fd >= 0 && write(fd, "bee", 3) == 3);
    close(fd);
    check("rename a over b", rename("/tmp/fz/a", "/tmp/fz/b") == 0);
    check("a gone", stat("/tmp/fz/a", &st) < 0 && errno == ENOENT);
    check("b is a's", file_is("/tmp/fz/b", "hello world"));
    check("rename b into d", rename("/tmp/fz/b", "/tmp/fz/d/b") == 0 && file_is("/tmp/fz/d/b", "hello world"));
    check("symlink", symlink("d/b", "/tmp/fz/s") == 0);
    char t[64] = "";
    check("readlink", readlink("/tmp/fz/s", t, sizeof t) == 3 && memcmp(t, "d/b", 3) == 0);
    check("through the symlink", file_is("/tmp/fz/s", "hello world"));
    check("link", link("/tmp/fz/d/x", "/tmp/fz/x2") == 0);
    check("its count", stat("/tmp/fz/d/x", &st) == 0 && st.st_nlink == 2);

    /* chmod, truncate */
    check("chmod", chmod("/tmp/fz/d/b", 0600) == 0 && stat("/tmp/fz/d/b", &st) == 0 && (st.st_mode & 0777) == 0600);
    check("truncate", truncate("/tmp/fz/d/b", 3) == 0 && file_is("/tmp/fz/d/b", "hel"));

    /* a shared mapping: changed through it, read back by read() */
    fd = open("/tmp/fz/m", O_RDWR | O_CREAT, 0644);
    check("m", fd >= 0 && ftruncate(fd, 8192) == 0);
    char *p = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    check("mmap", p != MAP_FAILED);
    if (p != MAP_FAILED) {
        memcpy(p + 4096, "mapped", 6);
        check("msync", msync(p, 8192, MS_SYNC) == 0);
        char b6[6];
        check("read what the mapping wrote", pread(fd, b6, 6, 4096) == 6 && memcmp(b6, "mapped", 6) == 0);
        munmap(p, 8192);
    }
    close(fd);

    /* a program run from it */
    int in = open(argv[0], O_RDONLY), outf = open("/tmp/fz/prog", O_WRONLY | O_CREAT, 0755);
    check("copy the program", in >= 0 && outf >= 0);
    char cb[65536];
    ssize_t k;
    while (in >= 0 && outf >= 0 && (k = read(in, cb, sizeof cb)) > 0)
        if (write(outf, cb, (size_t)k) != k)
            check("copy write", 0);
    close(in);
    close(outf);
    pid_t pr = fork();
    if (pr == 0) {
        execl("/tmp/fz/prog", "prog", "hello", (char *)0);
        _exit(99);
    }
    int ws = 0;
    waitpid(pr, &ws, 0);
    check("ran from it", WIFEXITED(ws) && WEXITSTATUS(ws) == 42);

    /* statfs */
    struct statfs sf;
    check("statfs", statfs("/tmp/fz", &sf) == 0 && sf.f_type == 0x65735546 && sf.f_blocks == 1000 &&
                    sf.f_bavail == 500 && sf.f_ffree == 7);

    /* unlink, rmdir */
    check("rmdir a full one: ENOTEMPTY", rmdir("/tmp/fz/d") < 0 && errno == ENOTEMPTY);
    check("unlink", unlink("/tmp/fz/d/b") == 0 && unlink("/tmp/fz/d/x") == 0 && unlink("/tmp/fz/s") == 0);
    check("rmdir", rmdir("/tmp/fz/d") == 0 && stat("/tmp/fz/d", &st) < 0 && errno == ENOENT);

    /* umount: the server's read says ENODEV and it ends */
    check("umount", umount("/tmp/fz") == 0);
    ws = 0;
    waitpid(server, &ws, 0);
    check("the server ended with the mount", WIFEXITED(ws) && WEXITSTATUS(ws) == 0);

    /* again, the server killed: calls fail, nothing hangs */
    if (mount_it(&server) == 0) {
        check("served again", stat("/tmp/fz", &st) == 0 && mkdir("/tmp/fz/e", 0755) == 0);
        kill(server, SIGKILL);
        waitpid(server, 0, 0);
        errno = 0;
        check("server gone: ENOTCONN", stat("/tmp/fz/e", &st) < 0 && errno == ENOTCONN);
        check("umount after", umount("/tmp/fz") == 0);
    }
    /* a copy of the mount in a slave namespace (as each service systemd
       starts has): umount here takes the copy off too, so the server is
       told (it ends); with the copy left, fatfs never closed its volume */
    if (mkdir("/tmp/pz", 0755) == 0 || errno == EEXIST) {
        check("pz shared", mount("tmpfs", "/tmp/pz", "tmpfs", 0, 0) == 0 && mount(0, "/tmp/pz", 0, MS_SHARED, 0) == 0 &&
              mkdir("/tmp/pz/m", 0755) == 0);
        int go[2];
        check("pipe", pipe(go) == 0);
        pid_t ns = fork();
        if (ns == 0) {
            char c;
            if (unshare(CLONE_NEWNS) < 0 || mount(0, "/", 0, MS_SLAVE | MS_REC, 0) < 0)
                _exit(1);
            close(go[0]);
            close(go[1]);                   /* (ready) */
            pause();
            (void)c;
            _exit(0);
        }
        close(go[1]);
        char c;
        (void)read(go[0], &c, 1);
        close(go[0]);
        int fd = open("/dev/fuse", O_RDWR);
        char opts[128];
        snprintf(opts, sizeof opts, "fd=%d,rootmode=40000,user_id=0,group_id=0", fd);
        if (fd >= 0 && mount("memfs", "/tmp/pz/m", "fuse.memfs", 0, opts) == 0) {
            pid_t sv = fork();
            if (sv == 0)
                serve(fd);
            close(fd);
            check("served (copy in the slave)", stat("/tmp/pz/m", &st) == 0);
            check("umount with a copy in a slave", umount("/tmp/pz/m") == 0);
            int ended = 0;
            for (int i = 0; i < 40 && !ended; i++) {
                ended = waitpid(sv, &ws, WNOHANG) == sv;
                if (!ended)
                    usleep(50000);
            }
            check("the server told, its copy in the slave gone too", ended);
            if (!ended) {
                kill(sv, SIGKILL);
                waitpid(sv, 0, 0);
            }
        } else
            check("mount fuse in pz", 0);
        kill(ns, SIGKILL);
        waitpid(ns, 0, 0);
        umount("/tmp/pz");
    }
    if (!bad)
        printf("fusetest: ok\n");
    return bad;
}
