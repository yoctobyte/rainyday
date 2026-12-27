/* Rainyday: input devices and Linux's evdev interface (dev/input.c, the INPUT
   unit), and /dev/uinput (dev/uinput.c). A driver makes a device, says
   which events it can send, registers it (it appears as
   /dev/input/eventN), and reports events, each packet ending in a
   SYN_REPORT. */
#ifndef RAINYDAY_DEV_INPUT_H
#define RAINYDAY_DEV_INPUT_H

#include <stddef.h>
#include <stdint.h>
#include "config.h"

#define EV_SYN 0x00
#define EV_KEY 0x01
#define EV_REL 0x02
#define EV_ABS 0x03
#define EV_MSC 0x04
#define EV_SW  0x05
#define EV_LED 0x11
#define EV_SND 0x12
#define EV_REP 0x14
#define SYN_REPORT  0
#define SYN_DROPPED 3
#define REL_X 0
#define REL_Y 1
#define REL_WHEEL 8
#define BTN_LEFT   0x110
#define BTN_RIGHT  0x111
#define BTN_MIDDLE 0x112
#define BUS_I8042  0x11
#define BUS_VIRTUAL 0x06

struct input_dev;

#ifdef CONFIG_INPUT
struct input_dev *input_new(const char *name, uint16_t bus, uint16_t vendor, uint16_t product);
/* the console's keyboard: every device's keys (codes below BTN_MISC, not
   while a reader holds the device grabbed), as Linux's keyboard handler
   takes them from every keyboard: value 0 up, 1 down, 2 held */
void input_console(void (*keys)(struct input_dev *d, int code, int value));
void input_set(struct input_dev *d, int type, int code);        /* it can send this */
int input_register(struct input_dev *d);                        /* /dev/input/eventN */
void input_unregister(struct input_dev *d);                     /* gone; freed when its readers are */
void input_event(struct input_dev *d, int type, int code, int value);
static inline void input_sync(struct input_dev *d) { input_event(d, EV_SYN, SYN_REPORT, 0); }
void input_sleep(void);                         /* power.c: the machine goes to sleep, every key let go */
void input_make_nodes(void);                    /* main.c, once /dev is there: also /dev/uinput */
/* sysfs's input files (fs/sysfs.c): device i's attribute what, as Linux's; -ENODEV: no such device */
enum { INSYS_NAME, INSYS_UEVENT, INSYS_PROPERTIES, INSYS_CAP_EV, INSYS_CAP_KEY, INSYS_CAP_REL, INSYS_CAP_ABS,
       INSYS_CAP_MSC, INSYS_CAP_LED, INSYS_CAP_SW, INSYS_BUSTYPE, INSYS_VENDOR, INSYS_PRODUCT, INSYS_VERSION,
       INSYS_EV_UEVENT, INSYS_EV_DEV, INSYS_PHYS, INSYS_UNIQ, INSYS_COUNT };
long input_sysfs(int i, int what, char *buf, size_t n);
int input_exists(int i);
#else
static inline struct input_dev *input_new(const char *name, uint16_t bus, uint16_t vendor, uint16_t product)
{ (void)name; (void)bus; (void)vendor; (void)product; return 0; }
static inline void input_set(struct input_dev *d, int type, int code) { (void)d; (void)type; (void)code; }
static inline int input_register(struct input_dev *d) { (void)d; return -19; }
static inline void input_unregister(struct input_dev *d) { (void)d; }
static inline void input_event(struct input_dev *d, int type, int code, int value)
{ (void)d; (void)type; (void)code; (void)value; }
static inline void input_sync(struct input_dev *d) { (void)d; }
static inline void input_console(void (*keys)(struct input_dev *d, int code, int value)) { (void)keys; }
static inline void input_sleep(void) {}
static inline void input_make_nodes(void) {}
static inline int input_exists(int i) { (void)i; return 0; }
#endif

/* the files (fs/file.c, syscall.c). Without the unit nothing opens them,
   so the rest are never called. */
struct file;
#ifdef CONFIG_INPUT
int evdev_open(uint32_t rdev, struct file **out, int flags);
long evdev_read(struct file *f, void *buf, uint64_t n);
long evdev_write(struct file *f, const void *buf, uint64_t n);
long evdev_ioctl(struct file *f, uint64_t req, unsigned long arg);
int evdev_poll(struct file *f);
void evdev_close(struct file *f);
int mousedev_open(uint32_t rdev, struct file **out, int flags);
long mousedev_read(struct file *f, void *buf, uint64_t n);
long mousedev_write(struct file *f, const void *buf, uint64_t n);
int mousedev_poll(struct file *f);
void mousedev_close(struct file *f);
long input_proc_devices(char *buf, size_t n);  /* /proc/bus/input/devices */
int uinput_open(struct file **out, int flags);
long uinput_read(struct file *f, void *buf, uint64_t n);
long uinput_write(struct file *f, const void *buf, uint64_t n);
long uinput_ioctl(struct file *f, uint64_t req, unsigned long arg);
int uinput_poll(struct file *f);
void uinput_close(struct file *f);
#else
static inline int evdev_open(uint32_t rdev, struct file **out, int flags)
{ (void)rdev; (void)out; (void)flags; return -19; }
static inline long evdev_read(struct file *f, void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long evdev_write(struct file *f, const void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long evdev_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -19; }
static inline int evdev_poll(struct file *f) { (void)f; return 0; }
static inline void evdev_close(struct file *f) { (void)f; }
static inline int mousedev_open(uint32_t rdev, struct file **out, int flags)
{ (void)rdev; (void)out; (void)flags; return -19; }
static inline long mousedev_read(struct file *f, void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long mousedev_write(struct file *f, const void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline int mousedev_poll(struct file *f) { (void)f; return 0; }
static inline void mousedev_close(struct file *f) { (void)f; }
static inline long input_proc_devices(char *buf, size_t n) { (void)buf; (void)n; return 0; }
static inline int uinput_open(struct file **out, int flags) { (void)out; (void)flags; return -19; }
static inline long uinput_read(struct file *f, void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long uinput_write(struct file *f, const void *buf, uint64_t n) { (void)f; (void)buf; (void)n; return -19; }
static inline long uinput_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -19; }
static inline int uinput_poll(struct file *f) { (void)f; return 0; }
static inline void uinput_close(struct file *f) { (void)f; }
#endif

/* (dev/uinput.c reaches into the device it builds) */
struct input_absinfo {
    int32_t value, minimum, maximum, fuzz, flat, resolution;
};
void input_set_name(struct input_dev *d, const char *name, uint16_t bus, uint16_t vendor,
                    uint16_t product, uint16_t version);
void input_set_abs(struct input_dev *d, int code, const struct input_absinfo *a);
int input_has(struct input_dev *d, int type, int code);
int input_number(struct input_dev *d);                          /* N of eventN, -1: not registered */

#endif
