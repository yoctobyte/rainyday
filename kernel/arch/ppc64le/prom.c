/* Rainyday ppc64le: before anything else: Open Firmware (IEEE 1275; PAPR's
   client interface). Its device tree is flattened into the form the
   kernel reads (lib/fdt.c), RTAS (the firmware's calls that stay) is
   put in place, the firmware is told to stop, and the interrupts' code goes to
   where the CPU looks for it. Then the kernel's page tables. All of it runs
   with translation off: addresses work alike, their top bits are
   ignored. */
#include <stdint.h>
#include <stdarg.h>
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "ppc64.h"
#include "pt.h"

uint64_t kernel_delta = 0x400000;       /* (always; not in the .bss, which is cleared) */
uint64_t boot_dtb;
uint64_t rtas_base, rtas_entry, rtas_size;

static uint64_t of_entry;
static uint32_t of_args[16];

static uint32_t be(uint32_t v) { return __builtin_bswap32(v); }
static uint32_t low(const void *p) { return (uint32_t)(uint64_t)p; }    /* (the image is below 4 GiB) */
#define NONE 0xFFFFFFFFu

/* one service: its first answer (or NONE); the second in *more */
static uint32_t of(uint32_t *more, const char *service, int nargs, int nret, ...)
{
    va_list ap;
    of_args[0] = be(low(service));
    of_args[1] = be((uint32_t)nargs);
    of_args[2] = be((uint32_t)nret);
    va_start(ap, nret);
    for (int i = 0; i < nargs; i++)
        of_args[3 + i] = be(va_arg(ap, uint32_t));
    va_end(ap);
    for (int i = 0; i < nret; i++)
        of_args[3 + nargs + i] = NONE;
    fw_enter(of_args, of_entry, 0);
    if (more)
        *more = be(of_args[4 + nargs]);
    return nret ? be(of_args[3 + nargs]) : 0;
}

/* ---- the tree ---- */

#define TREE  (1u << 20)
#define NAMES (32u << 10)
static uint8_t tree[TREE] __attribute__((aligned(4096)));
static char names[NAMES], path[512], prop_name[128], prev_name[128];
static uint32_t at, names_at;
static int full;

static void word(uint32_t v)
{
    if (at + 4 > TREE - NAMES) {
        full = 1;
        return;
    }
    *(uint32_t *)(tree + at) = be(v);
    at += 4;
}

static void bytes(const void *p, uint32_t n)
{
    if (n > TREE || at + n + 4 > TREE - NAMES) {
        full = 1;
        return;
    }
    memcpy(tree + at, p, n);
    at += n;
    while (at & 3)
        tree[at++] = 0;
}

static uint32_t name_of(const char *s)  /* its place among the names */
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    for (uint32_t i = 0; i < names_at; i += (uint32_t)strlen(names + i) + 1)
        if (strcmp(names + i, s) == 0)
            return i;
    if (names_at + n > NAMES) {
        full = 1;
        return 0;
    }
    memcpy(names + names_at, s, n);
    names_at += n;
    return names_at - n;
}

static void flatten(uint32_t node, int depth)
{
    memset(path, 0, sizeof path);
    of(0, "package-to-path", 3, 1, node, low(path), (uint32_t)sizeof path - 1);
    const char *name = path;
    for (const char *s = path; *s; s++)
        if (*s == '/')
            name = s + 1;
    word(1);
    bytes(name, (uint32_t)strlen(name) + 1);
    prev_name[0] = 0;
    for (int i = 0; i < 1000; i++) {
        memset(prop_name, 0, sizeof prop_name);
        if (of(0, "nextprop", 3, 1, node, low(prev_name), low(prop_name)) != 1 || !prop_name[0])
            break;
        memcpy(prev_name, prop_name, sizeof prev_name);
        prev_name[127] = 0;          /* (longer than the standard's 31: "ibm,associativity-reference-points") */
        if (strcmp(prev_name, "name") == 0 || strcmp(prev_name, "phandle") == 0 ||
            strcmp(prev_name, "linux,phandle") == 0)
            continue;
        uint32_t len = of(0, "getproplen", 2, 1, node, low(prev_name));
        if (len == NONE || len > 65536)
            continue;
        word(3);
        word(len);
        word(name_of(prev_name));
        if (at + len + 4 > TREE - NAMES) {
            full = 1;
            return;
        }
        if (len)
            of(0, "getprop", 4, 1, node, low(prev_name), low(tree + at), len);
        at += len;
        while (at & 3)
            tree[at++] = 0;
    }
    word(3);
    word(4);
    word(name_of("phandle"));
    word(node);
    for (uint32_t c = depth < 16 ? of(0, "child", 1, 1, node) : 0; c && c != NONE && !full; c = of(0, "peer", 1, 1, c))
        flatten(c, depth + 1);
    word(2);
}

static void make_tree(void)
{
    at = 40 + 16;                       /* the header, no reservations */
    flatten(of(0, "peer", 1, 1, 0), 0);
    word(9);
    uint32_t end = at;
    memcpy(tree + end, names, names_at);        /* (room for them was kept) */
    uint32_t *h = (uint32_t *)tree;
    const uint32_t v[10] = { 0xD00DFEED, end + names_at, 56, end, 40, 17, 16, 0, names_at, end - 56 };
    for (int i = 0; i < 10; i++)
        h[i] = be(v[i]);
    boot_dtb = image_phys(tree);
}

/* ---- */

#define RTAS_ROOM 65536
static uint8_t rtas_room[RTAS_ROOM] __attribute__((aligned(4096)));

static void rtas_start(void)
{
    uint32_t node = of(0, "finddevice", 1, 1, low("/rtas")), size = 0, entry = 0;
    if (node == NONE || of(0, "getprop", 4, 1, node, low("rtas-size"), low(&size), 4) == NONE || be(size) > RTAS_ROOM)
        return;
    uint32_t h = of(0, "open", 1, 1, low("/rtas"));
    if (h == 0 || h == NONE)
        return;
    if (of(&entry, "call-method", 3, 2, low("instantiate-rtas"), h, low(rtas_room)) != 0 || entry == NONE)
        return;
    rtas_base = image_phys(rtas_room);
    rtas_entry = entry;
    rtas_size = be(size);
}

extern const char vectors[], vectors_end[];     /* entry.S */

void prom_init(uint64_t initrd, uint64_t initrd_size, uint64_t entry);
void prom_init(uint64_t initrd, uint64_t initrd_size, uint64_t entry)
{
    of_entry = entry;
    make_tree();
    rtas_start();
    of(0, "quiesce", 0, 0);
    if (initrd && initrd_size) {
        boot_beside.initrd = initrd & ~DIRECT_MAP;
        boot_beside.initrd_size = initrd_size;
    }
    /* interrupts come little-endian; their code from 0x100 on */
    hcall(H_SET_MODE, 1, 4, 0, 0, 0);
    uint8_t *to = (uint8_t *)(DIRECT_MAP + 0x100);
    __asm__ ("" : "+r"(to));            /* (an address like any other) */
    memcpy(to, vectors, (uint64_t)(vectors_end - vectors));
    isync_all();
}

/* ---- the kernel's tables ---- */

extern uint64_t process_table[4096 * 2];
static uint64_t pmds[8][512] __attribute__((aligned(4096)));

static void map_range(uint64_t lo, uint64_t hi)
{
    static int used;
    const uint64_t GB = 1UL << 30, MB2 = 2UL << 20;
    lo &= ~(MB2 - 1);
    hi = (hi + MB2 - 1) & ~(MB2 - 1);
    if (hi > DIRECT_MAP_SIZE)
        hi = DIRECT_MAP_SIZE;
    for (uint64_t a = lo; a < hi; ) {
        uint64_t *e = &direct_pud[a >> 30];
        if (a >= GB && !(a & (GB - 1)) && a + GB <= hi) {       /* (the first has the kernel's code) */
            *e = pt_leaf(a, PTE_W | PTE_NX | PTE_PS, 0);
            a += GB;
            continue;
        }
        if (!*e) {
            if (used == 8)
                return;                 /* (then a panic at its first use) */
            *e = pt_table(image_phys(pmds[used++]));
        }
        uint64_t *pmd = P2V(pt_pa(*e));
        pmd[a >> 21 & 511] = pt_leaf(a, PTE_W | PTE_NX | PTE_PS, 0);
        a += MB2;
    }
}

uint64_t process_entry(uint64_t root)
{
    /* a tree for 52 bits (21 more than 31), its top table of 2^13 entries */
    return E(root | 5UL << 5 | 2UL << 61 | 13);
}

void mmu_boot(void);
void mmu_boot(void)
{
    boot_pgd[0] = pt_table(image_phys(direct_pud));
    if (fdt_init(P2V(boot_dtb)) == 0)
        for (int n = fdt_next(0); n >= 0; n = fdt_next(n)) {
            int l;
            uint64_t a, s;
            const char *type = fdt_prop(n, "device_type", &l);
            if (type && strcmp(type, "memory") == 0)
                for (int i = 0; fdt_reg(n, i, &a, &s) == 0; i++)
                    map_range(a, a + s);
        }
    process_table[0] = process_entry(image_phys(boot_pgd));
    __asm__ volatile ("ptesync" : : : "memory");
    /* new, radix, this kernel does TLBIEL itself; the table 2^(12 + 4) bytes */
    hcall(H_REGISTER_PROC_TBL, 0x18 | 0x04 | 0x01, image_phys(process_table), 0, 4, 0);
}
