/* Rainyday: unpack a cpio archive in the "newc" format (what Linux's initramfs
   uses; `cpio -o -H newc` writes it) into the RAM filesystem. */
#include "../fs.h"
#include "../mm.h"
#include "../kprintf.h"
#include "../errno.h"
#include "../lib/string.h"

struct newc_header {
    char magic[6];              /* "070701" */
    char ino[8], mode[8], uid[8], gid[8], nlink[8], mtime[8], filesize[8];
    char devmajor[8], devminor[8], rdevmajor[8], rdevminor[8], namesize[8], check[8];
};

static uint64_t hex8(const char *s)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        char c = s[i];
        v = (v << 4) | (uint64_t)(c >= 'a' ? c - 'a' + 10 : c >= 'A' ? c - 'A' + 10 : c - '0');
    }
    return v;
}

static uint64_t align4(uint64_t v)
{
    return (v + 3) & ~3UL;
}

int initramfs_load(const void *archive, uint64_t size)
{
    const char *base = archive;
    uint64_t off = 0, files = 0, bytes = 0, rom = 0, adopted = 0;
    while (off + sizeof(struct newc_header) <= size) {
        const struct newc_header *h = (const struct newc_header *)(base + off);
        if (memcmp(h->magic, "070701", 6) != 0) {
            kprintf("initramfs: bad header at offset %llu\n", off);
            return -EINVAL;
        }
        uint64_t mode = hex8(h->mode), fsize = hex8(h->filesize), nsize = hex8(h->namesize);
        uint64_t mtime = hex8(h->mtime);
        uint32_t uid = (uint32_t)hex8(h->uid), gid = (uint32_t)hex8(h->gid);
        const char *name = base + off + sizeof *h;
        uint64_t data = align4(off + sizeof *h + nsize);
        if (data + fsize > size)
            return -EINVAL;
        off = align4(data + fsize);
        if (strcmp(name, "TRAILER!!!") == 0) {
            /* another archive may follow (several concatenated, as Linux
               takes them), after zero padding */
            while (off < size && !base[off])
                off++;
            if (off + 6 <= size && memcmp(base + off, "070701", 6) == 0)
                continue;
            break;                      /* (anything else: the archive's end, flash's 0xff) */
        }
        while (name[0] == '.' && name[1] == '/')
            name += 2;
        if (strcmp(name, ".") == 0 || !*name)
            continue;

        struct inode *ip;
        int r;
        switch (mode & S_IFMT) {
        case S_IFDIR:
            r = fs_create(fs_root_path(), name, (uint32_t)mode, &ip);
            if (r == -EEXIST)
                r = 0;
            break;
        case S_IFREG:
            r = fs_create(fs_root_path(), name, (uint32_t)mode, &ip);
            if (r == -EEXIST) {         /* a later entry replaces an earlier one */
                fs_unlink(fs_root_path(), name);
                r = fs_create(fs_root_path(), name, (uint32_t)mode, &ip);
            }
#ifdef ARCH_INITRAMFS_IN_ROM
            /* the archive stays where it is (in flash): a file whose data
               starts on a page (mkcpio.py --page-align) is read from it,
               and copied to RAM only if it changes */
            if (r == 0 && fsize && !(((unsigned long)(base + data)) & (PAGE_SIZE - 1))) {
                if (fs_rom_pages(ip, V2P((void *)(base + data)), fsize) < 0)
                    r = -ENOMEM;
                else
                    rom += fsize;
            } else
#endif
            if (r == 0 && fsize >= PAGE_SIZE && !(((unsigned long)(base + data)) & (PAGE_SIZE - 1))) {
                int a = fs_adopt_pages(ip, base + data, fsize);   /* (mkcpio.py --page-align) */
                if (a == -ENOMEM)
                    r = -ENOMEM;
                else if (a == 0)
                    adopted += fsize;
                else if (fs_write(ip, 0, base + data, fsize) != (long)fsize)
                    r = -ENOMEM;
            } else if (r == 0 && fs_write(ip, 0, base + data, fsize) != (long)fsize)
                r = -ENOMEM;
            if (r == 0) {
                ip->atime = ip->mtime = ip->ctime = mtime;     /* (the archive's, as Linux unpacks it) */
                ip->atime_ns = ip->mtime_ns = ip->ctime_ns = 0;
                files++;
                bytes += fsize;
            }
            break;
        case S_IFLNK: {
            char target[256];
            if (fsize >= sizeof target)
                return -ENAMETOOLONG;
            memcpy(target, base + data, fsize);
            target[fsize] = 0;
            r = fs_symlink(fs_root_path(), name, target);
            if (r == -EEXIST) {
                fs_unlink(fs_root_path(), name);
                r = fs_symlink(fs_root_path(), name, target);
            }
            break;
        }
        default:
            r = 0;                      /* device nodes etc.: not yet */
        }
        if (r < 0) {
            kprintf("initramfs: %s: error %d\n", name, -r);
            return r;
        }
        if ((mode & S_IFMT) == S_IFDIR || (mode & S_IFMT) == S_IFREG || (mode & S_IFMT) == S_IFLNK) {
            struct inode *e;
            if (fs_lookup_nofollow(fs_root_path(), name, &e) == 0)
                e->uid = uid, e->gid = gid;
        }
    }
    if (rom)
        kprintf("rainyday: initramfs: %llu files, %llu KiB (%llu KiB read in place)\n", files, bytes >> 10, rom >> 10);
    else if (adopted)
        kprintf("rainyday: initramfs: %llu files, %llu KiB (%llu KiB kept where they lay)\n", files, bytes >> 10,
                adopted >> 10);
    else
        kprintf("rainyday: initramfs: %llu files, %llu KiB\n", files, bytes >> 10);
    return 0;
}
