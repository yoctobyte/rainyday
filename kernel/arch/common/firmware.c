/* Rainyday, the ports UEFI starts (EFI_ACPI_TREE): the firmware's own tables,
   for /sys/firmware (fs/sysfs.c; acpidump and dmidecode read them there).
   efi_stub.c left in the tree's /chosen where they begin: "rainyday,rsdp"
   (ACPI), "rainyday,smbios" (SMBIOS 3's entry point). They stay in memory the
   firmware keeps, which the direct map has. */
#include "../../acpi/acpi.h"
#include "../../kprintf.h"
#include "../../lib/fdt.h"
#include "../../lib/string.h"
#include "../../mm.h"
#include "asm/setup.h"
#include "common.h"

/* RAM, the firmware's part too: all of it is in the direct map */
int firmware_ram(uint64_t pa, uint64_t len)
{
    uint64_t a, s;
    int n = fdt_path("/memory");
    for (int i = 0; fdt_reg(n, i, &a, &s) == 0; i++)
        if (pa >= a && pa - a < s && len <= s - (pa - a))
            return a + s <= DIRECT_MAP_SIZE;
    return 0;
}

/* what /chosen says is at an address: len bytes of it at least, or 0 */
const uint8_t *firmware_root(const char *name, uint64_t len)
{
    int l;
    const void *p = fdt_prop(fdt_path("/chosen"), name, &l);
    uint64_t at = p && l == 8 ? fdt_cells(p, 2) : 0;
    return at && firmware_ram(at, len) ? P2V(at) : 0;
}

static uint64_t le(const uint8_t *p, int n)
{
    uint64_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

static const uint8_t *table_at(uint64_t pa)
{
    if (!pa || !firmware_ram(pa, 36))
        return 0;
    const uint8_t *t = P2V(pa);
    uint64_t len = le(t + 4, 4);
    return len >= 36 && firmware_ram(pa, len) ? t : 0;
}

/* the i-th of the XSDT's; end: there are no more */
static const uint8_t *listed(int i, int *end)
{
    const uint8_t *root = firmware_root("rainyday,rsdp", 36), *x = root ? table_at(le(root + 24, 8)) : 0;
    *end = !x || 36 + 8 * ((uint64_t)i + 1) > le(x + 4, 4);
    return *end ? 0 : table_at(le(x + 36 + 8 * i, 8));
}

/* the nth of those with this signature (acpi/acpi.h; not the DSDT) */
const void *acpi_find_table(const char sig[4], int nth)
{
    int end = 0;
    for (int i = 0; !end; i++) {
        const uint8_t *t = listed(i, &end);
        if (t && memcmp(t, sig, 4) == 0 && nth-- == 0)
            return t;
    }
    return 0;
}

/* the FADT's pointer: 64 bits at wide if it has them, else 32 at old */
static const uint8_t *fadt_points(int old, int wide)
{
    int end = 0;
    for (int i = 0; !end; i++) {
        const uint8_t *f = listed(i, &end);
        if (!f || memcmp(f, "FACP", 4) != 0)
            continue;
        uint64_t len = le(f + 4, 4), at = len >= (uint64_t)wide + 8 ? le(f + wide, 8) : 0;
        return table_at(at ? at : len >= (uint64_t)old + 4 ? le(f + old, 4) : 0);
    }
    return 0;
}

/* the DSDT, the FACS, then what the XSDT names, by signature; several of one
   numbered from 1 (Linux's names); 1: nothing at i, -1: no more */
int arch_acpi_table(int i, char name[8], const void **p, uint32_t *len)
{
    int end = 0, nth = 0, all = 0;
    const uint8_t *t = i == 0 ? fadt_points(40, 140) : i == 1 ? fadt_points(36, 132) : listed(i - 2, &end);
    if (end)
        return -1;
    if (!t)
        return 1;
    for (int k = 0; i >= 2 && !end; k++) {
        const uint8_t *o = listed(k, &end);
        if (o && memcmp(o, t, 4) == 0) {
            all++;
            nth += k <= i - 2;
        }
    }
    memcpy(name, t, 4);
    name[4] = 0;
    for (int k = 0; k < 4; k++)         /* (a file's name) */
        if (name[k] <= ' ' || name[k] > '~' || name[k] == '/')
            name[k] = '_';
    if (all > 1)
        ksnprintf(name + 4, 4, "%d", nth);
    *p = t;
    *len = (uint32_t)le(t + 4, 4);
    return 0;
}

int arch_smbios(const void **ep, uint32_t *eplen, const void **table, uint32_t *tlen)
{
    const uint8_t *e = firmware_root("rainyday,smbios", 24);
    if (!e || memcmp(e, "_SM3_", 5) != 0 || e[6] < 24 || e[6] > 32)
        return -1;
    uint8_t sum = 0;
    for (int i = 0; i < e[6]; i++)
        sum = (uint8_t)(sum + e[i]);
    uint64_t len = le(e + 12, 4), at = le(e + 16, 8);
    if (sum || !at || !len || !firmware_ram(at, len))
        return -1;
    *ep = e, *eplen = e[6];
    *table = P2V(at), *tlen = (uint32_t)len;
    return 0;
}
