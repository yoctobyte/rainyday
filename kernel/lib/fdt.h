/* Rainyday: the flattened device tree (Devicetree Specification, version
   0.4, chapter 5): what the firmware or QEMU hands a kernel on machines
   without ACPI. A reader only, over the blob where it lies; nodes are
   named by their offset in the structure block. The blob is the loader's,
   trusted like the rest of what it gives, but reads stay inside it. */
#ifndef RAINYDAY_LIB_FDT_H
#define RAINYDAY_LIB_FDT_H

#include <stdint.h>

int fdt_init(const void *blob);         /* 0; -1: not a tree this can read */
uint32_t fdt_size(void);                /* the blob's, bytes; 0: no tree */
int fdt_reserved(int i, uint64_t *addr, uint64_t *size);   /* the i-th memory reservation; -1: no more */

int fdt_next(int node);                 /* the node after it in the blob (depth first); 0 gives the first after the root; -1: none */
int fdt_parent(int node);               /* -1: the root's */
const char *fdt_name(int node);
const void *fdt_prop(int node, const char *name, int *len);        /* 0: it has none */
uint32_t fdt_u32(int node, const char *name, uint32_t otherwise);
uint64_t fdt_cells(const void *p, int cells);                      /* a number of so many 32-bit cells */
int fdt_is(int node, const char *compatible);                      /* one of its "compatible" names, and not disabled */
int fdt_find(int after, const char *compatible);                   /* the next such node; -1: none */
int fdt_path(const char *path);                                    /* "/chosen", or an alias; a unit address may be left out; -1 */
int fdt_phandle(uint32_t phandle);                                 /* -1: none */
/* the i-th range of its "reg", as the CPU sees it (each bus's "ranges"
   applied); 0, or -1: no such, or not reachable */
int fdt_reg(int node, int i, uint64_t *addr, uint64_t *size);
/* the i-th interrupt's cells (its parent's #interrupt-cells of them, at
   most max) into c; how many, or -1 */
int fdt_interrupt(int node, int i, uint32_t *c, int max);

#endif
