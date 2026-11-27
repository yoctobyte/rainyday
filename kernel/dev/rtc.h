/* Rainyday: the hardware clock's wake alarm (dev/rtc.c). */
#ifndef RAINYDAY_DEV_RTC_H
#define RAINYDAY_DEV_RTC_H

#include <stddef.h>

int rtc_wake_armed(void);               /* an alarm to come: wake from suspend by it */
long rtc_wakealarm(const char *s, int write, char *out, size_t n);   /* sysfs's wakealarm */

#endif
