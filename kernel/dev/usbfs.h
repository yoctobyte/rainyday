/* Rainyday: Linux's usbfs, its devices served by a process (dev/usbfs.c;
   the unit CONFIG_USBFS; ticket 0080, route B). Off, /dev/bus/usb never
   appears and /dev/usb-host fails to open. */
#ifndef RAINYDAY_DEV_USBFS_H
#define RAINYDAY_DEV_USBFS_H
#include <stdint.h>
#include <stddef.h>
#include "config.h"

#define USBFS_MAJOR 189                 /* /dev/bus/usb/BBB/DDD: Linux's usb_device major (minors ours) */
struct file;

#ifdef CONFIG_USBFS
int usbfs_open(uint32_t rdev, struct file **out, int flags);
void usbfs_close(struct file *f);
long usbfs_ioctl(struct file *f, uint64_t req, unsigned long arg);
long usbfs_read(struct file *f, uint64_t *off, void *buf, uint64_t n);
int usbfs_poll(struct file *f);
int usbhost_open(struct file **out, int flags);
void usbhost_close(struct file *f);
long usbhost_read(struct file *f, void *buf, uint64_t n);
long usbhost_next_len(struct file *f);  /* the next message's size, waited for (as a read) */
long usbhost_write(struct file *f, const void *buf, uint64_t n);
int usbhost_poll(struct file *f);
void usbfs_make_nodes(void);
/* sysfs's: attribute which (fs/sysfs.c's usb_attrs) of device idx, into buf */
long usbfs_sysfs_attr(int idx, int which, char *buf, size_t n);
/* and of its interface ifno (fs/sysfs.c's usb_if_attrs) */
long usbfs_sysfs_if_attr(int idx, int ifno, int which, char *buf, size_t n);
/* f a program's /dev/bus/usb file: its device's index, its sysfs name
   (BUS-PORT) and configuration; -ENODEV */
int usbfs_file_dev(struct file *f, char *name, size_t n, int *config);
#else
static inline int usbfs_open(uint32_t rdev, struct file **out, int flags) { (void)rdev; (void)out; (void)flags; return -6; }
static inline void usbfs_close(struct file *f) { (void)f; }
static inline long usbfs_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline long usbfs_read(struct file *f, uint64_t *off, void *buf, uint64_t n) { (void)f; (void)off; (void)buf; (void)n; return -19; }
static inline int usbfs_poll(struct file *f) { (void)f; return 0; }
static inline int usbhost_open(struct file **out, int flags) { (void)out; (void)flags; return -6; }
static inline void usbhost_close(struct file *f) { (void)f; }
static inline long usbhost_read(struct file *f, void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long usbhost_next_len(struct file *f) { (void)f; return -19; }
static inline long usbhost_write(struct file *f, const void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline int usbhost_poll(struct file *f) { (void)f; return 0; }
static inline void usbfs_make_nodes(void) {}
static inline long usbfs_sysfs_attr(int idx, int which, char *buf, size_t n) { (void)idx; (void)which; (void)buf; (void)n; return 0; }
static inline long usbfs_sysfs_if_attr(int idx, int ifno, int which, char *buf, size_t n) { (void)idx; (void)ifno; (void)which; (void)buf; (void)n; return 0; }
static inline int usbfs_file_dev(struct file *f, char *name, size_t n, int *config) { (void)f; (void)name; (void)n; (void)config; return -19; }
#endif

/* fs/sysfs.c's: a device's directory and its removal (with their uevents) */
void sysfs_usb_add(int idx, const char *name, uint32_t rdev);
void sysfs_usb_remove(int idx, const char *name, uint32_t rdev);

#endif
