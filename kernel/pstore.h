#ifndef PSTORE_H
#define PSTORE_H
#include <stdint.h>

struct inode;

/* the kernel log kept in RAM across a reset (ticket 0148: Linux's ramoops) */
void pstore_reserve(const char *cmdline);  /* before pmm_init: ramoops.mem_address=, mem_size=, console_size= */
void pstore_init(void);                     /* after it: the last run's log copied out, this run's mirrored */
void pstore_putc(char c);                   /* (kprintf's log: each byte, its "<p>" prefixes left out) */
uint64_t pstore_old_len(void);              /* the last run's log's length (0: none) */
long pstore_old_rw(struct inode *ip, uint64_t off, void *buf, uint64_t n, int write);
int pstore_holds(uint64_t pa);
uint64_t pstore_past(uint64_t pa, uint64_t n); /* [pa, pa+n) meets the area: its end (else 0) */              /* a page of the area (pmm: not given out) */

#endif
