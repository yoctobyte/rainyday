/* Gibux: open files. Shared by descriptors (dup, and later fork). */
#include "../fs.h"
#include "../kmalloc.h"

static struct file console_file = { FILE_CONSOLE, 1, 2, 0, 0 };   /* O_RDWR, never freed */

struct file *file_open_inode(struct inode *ip, int flags)
{
    struct file *f = kzalloc(sizeof *f);
    if (!f)
        return 0;
    f->kind = FILE_INODE;
    f->refs = 1;
    f->flags = flags;
    f->inode = ip;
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
    kfree(f);
}
