/* Rainyday: /dev/ntsync, NT's waitable objects (ntsync.c; the unit
   CONFIG_NTSYNC; ticket 0085). Linux's interface (Linux 6.14,
   Documentation/userspace-api/ntsync.rst): Wine and NOT use it unchanged.
   Off: /dev/ntsync is not made and its files never exist. */
#ifndef RAINYDAY_NTSYNC_H
#define RAINYDAY_NTSYNC_H
#include <stdint.h>
#include "config.h"

struct file;

#ifdef CONFIG_NTSYNC
int ntsync_open(struct file **out, int flags);
long ntsync_ioctl(struct file *f, uint64_t req, unsigned long arg);
void ntsync_close(struct file *f);
void ntsync_make_node(void);
#else
static inline int ntsync_open(struct file **out, int flags) { (void)out; (void)flags; return -6; }
static inline long ntsync_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline void ntsync_close(struct file *f) { (void)f; }
static inline void ntsync_make_node(void) {}
#endif

#endif
