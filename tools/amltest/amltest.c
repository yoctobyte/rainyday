/* amltest: the kernel's AML interpreter (kernel/acpi) on the build host,
   over a machine's ACPI tables, with no hardware behind it:
     amltest [-q] [-e PATH]... DSDT [SSDT...]
   Memory and I/O reads give 0 (writes are dropped); PCI configuration
   reads come from /sys/bus/pci when that device is there, else all ones.
   The tables load, the devices initialise as the kernel does (_STA, _INI),
   _PIC(1) is called, and each PCI root bridge's interrupt routing (_PRT)
   and \_S5 are printed; then each -e path is evaluated. Exit 0 when there
   was nothing to log as an error. */
#define _POSIX_C_SOURCE 200809L
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../../kernel/acpi/aml.h"
#include "../../kernel/acpi/aml_os.h"
#include "../../kernel/acpi/acpi_ns.h"

static int quiet;
static int ntables;
static const unsigned char *tables[64];

void *aml_os_alloc(size_t n) { return calloc(1, n ? n : 1); }
void aml_os_free(void *p) { free(p); }

void aml_os_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
}

/* emulated memory: 64 KiB at 0x10000 (the rest reads 0); an index/data
   port pair at 0x500/0x501 over 256 bytes; bank select port 0x510 */
static uint8_t ram[0x10000], idx_ram[256], idx_at, bank;
static uint8_t bank_ram[4][16];

int aml_os_mem(int write, uint64_t addr, int width, uint64_t *v)
{
    if (addr >= 0x10000 && addr + (uint64_t)width / 8 <= 0x20000) {
        uint8_t *p = ram + (addr - 0x10000);
        if (write)
            for (int i = 0; i < width / 8; i++)
                p[i] = (uint8_t)(*v >> (8 * i));
        else {
            *v = 0;
            for (int i = 0; i < width / 8; i++)
                *v |= (uint64_t)p[i] << (8 * i);
        }
        return 0;
    }
    if (!quiet)
        printf("  [mem %s %#llx/%d%s]\n", write ? "write" : "read", (unsigned long long)addr, width,
               write ? "" : " = 0");
    if (!write)
        *v = 0;
    return 0;
}

/* an embedded controller at ports 0x62 (data) and 0x66 (command and
   status), with 256 bytes of RAM and a queue of queries (-Q N) */
static struct {
    uint8_t ram[256], out, status, cmd, addr;
    int stage;
    uint8_t queries[16];
    int nq;
} ec;

static int ec_io(int write, uint64_t port, uint64_t *v)
{
    if (port == 0x66 && !write) {
        *v = ec.status | (ec.nq ? 0x20 : 0);
        return 1;
    }
    if (port == 0x66) {                 /* a command */
        ec.cmd = (uint8_t)*v;
        ec.stage = 0;
        if (ec.cmd == 0x84) {
            ec.out = ec.nq ? ec.queries[0] : 0;
            if (ec.nq)
                memmove(ec.queries, ec.queries + 1, (size_t)--ec.nq);
            ec.status |= 1;
        }
        return 1;
    }
    if (port == 0x62 && !write) {
        *v = ec.out;
        ec.status &= (uint8_t)~1;
        return 1;
    }
    if (port == 0x62) {
        if (ec.stage == 0) {
            ec.addr = (uint8_t)*v;
            ec.stage = 1;
            if (ec.cmd == 0x80) {
                ec.out = ec.ram[ec.addr];
                ec.status |= 1;
            }
        } else if (ec.cmd == 0x81)
            ec.ram[ec.addr] = (uint8_t)*v;
        return 1;
    }
    return 0;
}

int aml_os_io(int write, uint64_t port, int width, uint64_t *v)
{
    if (width == 8 && ec_io(write, port, v))
        return 0;
    if (width == 8 && port == 0x500) {
        if (write) idx_at = (uint8_t)*v; else *v = idx_at;
        return 0;
    }
    if (width == 8 && port == 0x501) {
        if (write) idx_ram[idx_at] = (uint8_t)*v; else *v = idx_ram[idx_at];
        return 0;
    }
    if (width == 8 && port == 0x510) {
        if (write) bank = (uint8_t)(*v & 3); else *v = bank;
        return 0;
    }
    if (port >= 0x520 && port < 0x530 && width == 8) {
        if (write) bank_ram[bank][port - 0x520] = (uint8_t)*v; else *v = bank_ram[bank][port - 0x520];
        return 0;
    }
    if (!quiet)
        printf("  [io %s %#llx/%d]\n", write ? "write" : "read", (unsigned long long)port, width);
    if (!write)
        *v = 0;
    return 0;
}

int aml_os_pci(int write, uint16_t seg, uint8_t bus, uint8_t dev, uint8_t fn, uint32_t off,
               int width, uint64_t *v)
{
    if (write)
        return 0;
    char path[96];
    snprintf(path, sizeof path, "/sys/bus/pci/devices/%04x:%02x:%02x.%x/config", seg, bus, dev, fn);
    FILE *f = fopen(path, "rb");
    uint64_t x = 0;
    unsigned char b[8] = { 0 };
    if (!f || fseek(f, off, SEEK_SET) != 0 || fread(b, 1, (size_t)width / 8, f) != (size_t)width / 8)
        x = width == 64 ? ~0ULL : (1ULL << width) - 1;
    else
        for (int i = 0; i < width / 8; i++)
            x |= (uint64_t)b[i] << (8 * i);
    if (f)
        fclose(f);
    *v = x;
    return 0;
}

const void *aml_os_map_table(uint64_t addr)
{
    (void)addr;
    return 0;
}

const void *aml_os_find_table(const char sig[4], const char *oem_id, const char *oem_table_id)
{
    for (int i = 0; i < ntables; i++) {
        const unsigned char *t = tables[i];
        if (memcmp(t, sig, 4) != 0)
            continue;
        if (oem_id && *oem_id && strncmp((const char *)t + 10, oem_id, 6) != 0)
            continue;
        if (oem_table_id && *oem_table_id && strncmp((const char *)t + 16, oem_table_id, 8) != 0)
            continue;
        return t;
    }
    return 0;
}

void aml_os_sleep_ms(uint64_t ms) { (void)ms; }
void aml_os_stall_us(uint64_t us) { (void)us; }

uint64_t aml_os_ticks_100ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 10000000 + (uint64_t)ts.tv_nsec / 100;
}

int aml_os_global_lock(int acquire)
{
    (void)acquire;
    return 1;
}

static void print_obj(aml_obj *o, int indent)
{
    char path[128];
    if (!o) {
        printf("(none)\n");
        return;
    }
    switch (o->type) {
    case AML_INTEGER:
        printf("%#llx\n", (unsigned long long)o->integer);
        break;
    case AML_STRING:
        printf("\"%s\"\n", o->str.data);
        break;
    case AML_BUFFER:
        printf("Buffer(%u) {", o->buf.len);
        for (uint32_t i = 0; i < o->buf.len && i < 32; i++)
            printf(" %02x", o->buf.data[i]);
        printf("%s }\n", o->buf.len > 32 ? " ..." : "");
        break;
    case AML_PACKAGE:
        printf("Package(%u) {\n", o->pkg.n);
        for (uint32_t i = 0; i < o->pkg.n; i++) {
            printf("%*s", indent + 2, "");
            print_obj(o->pkg.elem[i], indent + 2);
        }
        printf("%*s}\n", indent, "");
        break;
    case AML_REFERENCE:
        if (o->ref.kind == AML_REF_NODE) {
            aml_path(o->ref.node, path, sizeof path);
            printf("RefOf(%s)\n", path);
        } else
            printf("Reference\n");
        break;
    case AML_NAMEREF:
        printf("Name(%s, unresolved)\n", o->nameref.path);
        break;
    default:
        printf("(%s)\n", aml_type_name(o->type));
    }
}

static unsigned char *read_file(const char *name)
{
    FILE *f = fopen(name, "rb");
    if (!f) {
        perror(name);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "%s: cannot read\n", name);
        exit(2);
    }
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    const char *evals[32];
    int nevals = 0;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-q") == 0)
            quiet = 1;
        else if (strcmp(argv[i], "-e") == 0 && i + 1 < argc && nevals < 32)
            evals[nevals++] = argv[++i];
        else if (strcmp(argv[i], "-Q") == 0 && i + 1 < argc && ec.nq < 16)
            ec.queries[ec.nq++] = (uint8_t)strtoul(argv[++i], 0, 0);
    }
    if (i >= argc) {
        fprintf(stderr, "usage: amltest [-q] [-e PATH]... [-Q QUERY]... DSDT [SSDT...]\n");
        return 2;
    }
    /* a file may hold several tables one after another (/sys's SSDT does) */
    for (; i < argc; i++) {
        unsigned char *b = read_file(argv[i]);
        FILE *f = fopen(argv[i], "rb");
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fclose(f);
        for (long off = 0; off + 36 <= n && ntables < 64;) {
            uint32_t len = (uint32_t)b[off + 4] | (uint32_t)b[off + 5] << 8 |
                           (uint32_t)b[off + 6] << 16 | (uint32_t)b[off + 7] << 24;
            if (len < 36 || off + len > n)
                break;
            tables[ntables++] = b + off;
            off += len;
        }
    }
    for (int t = 0; t < ntables; t++) {
        if (!quiet)
            printf("loading %.4s %.8s (%u bytes)\n", tables[t], tables[t] + 16,
                   (unsigned)(tables[t][4] | tables[t][5] << 8 | tables[t][6] << 16));
        aml_load_table(tables[t], 0);
    }
    printf("loaded: %u tables, %u nodes, %u methods, %u regions, %u fields, %u errors\n",
           aml_stats.tables, aml_stats.nodes, aml_stats.methods, aml_stats.regions,
           aml_stats.fields, aml_stats.errors);

    acpi_ns_init_devices();
    acpi_ns_set_pic(1);
    printf("devices initialised: %u errors so far\n", aml_stats.errors);

    struct acpi_prt *prt;
    int n = acpi_ns_pci_routes(&prt);
    printf("PCI interrupt routes: %d\n", n);
    for (int k = 0; k < n; k++)
        printf("  %04x:%02x:%02x INT%c -> GSI %u%s%s\n", prt[k].seg, prt[k].bus, prt[k].dev,
               'A' + prt[k].pin, prt[k].gsi, prt[k].level ? " level" : " edge",
               prt[k].low ? " low" : " high");
    if (ec.nq && acpi_ec_gpe() >= 0) {
        printf("embedded controller: %d queries\n", ec.nq);
        acpi_ec_query();
    }
    uint8_t a, b;
    if (acpi_ns_sleep_type(5, &a, &b) == 0)
        printf("\\_S5: %u %u\n", a, b);
    for (int k = 0; k < nevals; k++) {
        aml_obj *o = 0;
        int r = aml_eval_path(0, evals[k], 0, 0, &o);
        printf("%s (objects live %u) = ", evals[k], aml_stats.live_objs);
        if (r < 0)
            printf("(error %d)\n", r);
        else
            print_obj(o, 0);
        aml_put(o);
        printf("  (objects live after: %u)\n", aml_stats.live_objs);
    }
    printf("errors: %u, deepest nesting: %u, objects live: %u\n", aml_stats.errors,
           aml_stats.max_depth, aml_stats.live_objs);
    return aml_stats.errors ? 1 : 0;
}
