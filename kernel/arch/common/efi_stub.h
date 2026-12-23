/* Rainyday: UEFI's tables as far as the stub reads them (UEFI 2.10; efi_stub.c,
   and what an arch adds to it). */
#ifndef RAINYDAY_EFI_STUB_H
#define RAINYDAY_EFI_STUB_H

#include <stdint.h>
#include <stddef.h>

typedef uint64_t status;                /* 0 fine, else the top bit set */
#define EFI_ERR(n) (1ULL << 63 | (n))
#define LOAD_ERROR 1
#define UNSUPPORTED 3
#define BUFFER_TOO_SMALL 5
#define PG 4096ULL

struct guid { uint32_t a; uint16_t b, c; uint8_t d[8]; };
struct desc { uint32_t type, pad; uint64_t phys, virt, pages, attr; };
#define ATTR_WB 8ULL

struct text_out {
    void *reset;
    status (*string)(struct text_out *t, const uint16_t *s);
};
struct boot_services {
    uint8_t hdr[24];
    void *tpl[2];
    status (*allocate_pages)(int how, int type, uint64_t pages, uint64_t *at);
    void *free_pages;
    status (*get_memory_map)(uint64_t *size, void *map, uint64_t *key, uint64_t *desc_size, uint32_t *version);
    void *pool[2], *events[6], *protocols[3];
    status (*handle_protocol)(void *handle, const struct guid *g, void **iface);
    void *reserved, *notify, *locate_handle;
    status (*locate_device_path)(const struct guid *g, void **path, void **handle);
    void *install_table, *images[4];
    status (*exit_boot_services)(void *image, uint64_t key);
    void *later[10];
    status (*locate_protocol)(const struct guid *g, void *registration, void **iface);
};
struct time { uint16_t year; uint8_t month, day, hour, minute, second, pad; uint32_t ns; int16_t zone; uint8_t dst, pad2; };
struct system_table {
    uint8_t hdr[24];
    void *vendor;
    uint32_t revision, pad;
    void *in_handle, *in, *out_handle;
    struct text_out *out;
    void *err_handle, *err;
    struct { uint8_t hdr[24]; status (*get_time)(struct time *t, void *caps); } *runtime;
    struct boot_services *boot;
    uint64_t ntables;
    struct { struct guid g; void *table; } *tables;
};
static inline uint32_t be(uint32_t v) { return __builtin_bswap32(v); }

int efi_same(const void *a, const void *b, size_t n);
void efi_say(struct system_table *st, const char *s);
void *efi_pages(struct boot_services *bs, uint64_t bytes);      /* the loader's data; 0 */

/* the arch's (EFI_ACPI_TREE): a device tree made of the ACPI tables, for
   firmware that gives none; 0: it says why */
const uint32_t *efi_acpi_tree(struct system_table *st);

#endif
