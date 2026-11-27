/* Rainyday x86-64: the battery-backed clock (the CMOS clock, irq.c). */
#ifndef RAINYDAY_ASM_RTC_H
#define RAINYDAY_ASM_RTC_H

#include <stdint.h>

uint64_t rtc_epoch(void);               /* seconds since 1970 */
void rtc_get(int t[6]);                 /* year, month, day, hour, minute, second */
void rtc_set(const int t[6]);
int64_t days_from_civil_k(int64_t y, unsigned m, unsigned d);
/* the alarm (hour, minute, second: no day register used, so within a
   day, as Linux's without one); on: armed, its interrupt enabled (what
   ACPI's RTC wake needs) */
void rtc_alarm_hw(int on, int hour, int min, int sec);

#endif
