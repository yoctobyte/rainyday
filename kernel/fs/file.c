/* Gibux: open files. Shared by descriptors (dup, fork). */
#include "../fs.h"
#include "../kmalloc.h"
#include "../net/socket.h"

static struct file console_file = { .kind = FILE_CONSOLE, .refs = 1, .flags = 2 };   /* O_RDWR, never freed */

struct file *file_open_inode(struct inode *ip, int flags)
{
    if ((ip->mode & S_IFMT) == S_IFCHR) {
        switch (ip->rdev) {
        case DEV_TTY:
        case DEV_CONSOLE:
        case DEV_TTYS0:
            return file_console();
        }
    }
    struct file *f = kzalloc(sizeof *f);
    if (!f)
        return 0;
    f->kind = FILE_INODE;
    f->refs = 1;
    f->flags = flags;
    f->inode = ip;
    if ((ip->mode & S_IFMT) == S_IFCHR) {
        switch (ip->rdev) {
        case DEV_NULL:    f->kind = FILE_NULL; break;
        case DEV_ZERO:    f->kind = FILE_ZERO; break;
        case DEV_RANDOM:
        case DEV_URANDOM: f->kind = FILE_RANDOM; break;
        default:
            kfree(f);
            return 0;
        }
    }
    return f;
}

struct file *file_console(void)
{
    console_file.refs++;
    return &console_file;
}

struct file *file_dup(struct file *f)
{
    f->refs++;
    return f;
}

void file_close(struct file *f)
{
    if (--f->refs > 0 || f == &console_file)
        return;
    if (f->kind == FILE_PIPE)
        pipe_close(f->pipe, f->pipe_write);
    if (f->kind == FILE_SOCKET)
        sock_close(f->sock);
    kfree(f);
}
