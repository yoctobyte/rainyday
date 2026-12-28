/* Rainyday: an IOMMU found by the device tree, in two halves: iommu.c
   (domains, their page tables, which PCI function is whose stream) and the
   arch's (iommu_hw_*: aarch64/smmu.c, riscv64/iommu.c). */
#ifndef RAINYDAY_ARCH_COMMON_IOMMU_H
#define RAINYDAY_ARCH_COMMON_IOMMU_H

#include <stdint.h>
#include "../../dev/iommu.h"

#define IOMMU_UNITS 4
enum { IOMMU_BLOCKED, IOMMU_DOMAIN, IOMMU_PASS };       /* (iommu_context_is's numbers) */

struct iommu_unit;
struct iommu_domain {
    uint64_t root;                      /* its top table */
    uint64_t hw;                        /* the arch's */
    int id;                             /* 1 to 255 */
};

extern const char iommu_hw_name[];
void iommu_hw_early(void);              /* before the first driver: a unit that starts out refusing everything, does not */
int iommu_hw_find(void);                /* the units, their tables made, every stream through; how many: 0 none, or one it cannot drive */
struct iommu_unit *iommu_hw_unit(int node, int *sid_bits);      /* the one of this node; streams have so many bits */
int iommu_hw_on(void);                  /* from any state, with the tables as they are; -1 */
void iommu_hw_off(void);                /* all goes through untranslated */
int iommu_hw_levels(void);              /* a domain's tables, of 512 entries */
int iommu_hw_iova_bits(void);
/* a stream's fate, in force when it returns; and what it is (d 0: any domain's); -1: something else */
int iommu_hw_set(struct iommu_unit *u, uint32_t sid, int what, const struct iommu_domain *d);
int iommu_hw_is(struct iommu_unit *u, uint32_t sid, const struct iommu_domain *d);
int iommu_hw_domain(struct iommu_domain *d);            /* a new one, its root there */
void iommu_hw_domain_gone(struct iommu_domain *d);
void iommu_hw_seen(const void *p, uint64_t n);          /* written: the units see it from here on */
void iommu_hw_flush(void);              /* no unit remembers a translation */

#endif
