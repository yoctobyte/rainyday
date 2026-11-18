/* Rainyday: what the AML interpreter needs from its host. The kernel's
   implementation is arch/<arch>/acpi_os.c; tools/amltest has its own. */
#ifndef RAINYDAY_ACPI_AML_OS_H
#define RAINYDAY_ACPI_AML_OS_H

#include <stddef.h>
#include <stdint.h>

void *aml_os_alloc(size_t n);           /* zeroed; 0: none */
void aml_os_free(void *p);
void aml_os_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* width: 8, 16, 32 or 64 bits; 0 or -1 */
int aml_os_mem(int write, uint64_t addr, int width, uint64_t *v);
int aml_os_io(int write, uint64_t port, int width, uint64_t *v);
int aml_os_pci(int write, uint16_t seg, uint8_t bus, uint8_t dev, uint8_t fn,
               uint32_t off, int width, uint64_t *v);
/* a table at a physical address (Load), mapped for reading; 0: none */
const void *aml_os_map_table(uint64_t addr);
/* the table with this signature and OEM ids (LoadTable); 0: none */
const void *aml_os_find_table(const char sig[4], const char *oem_id, const char *oem_table_id);

void aml_os_sleep_ms(uint64_t ms);      /* Sleep: may give the processor away */
void aml_os_stall_us(uint64_t us);      /* Stall: busy */
uint64_t aml_os_ticks_100ns(void);      /* Timer: a monotonic count of 100 ns */
/* the FACS global lock (Acquire(\_GL)): 1 got it, 0 not now */
int aml_os_global_lock(int acquire);

#endif
