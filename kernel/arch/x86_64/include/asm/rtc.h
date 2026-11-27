/* Rainyday x86-64: the battery-backed clock (the CMOS clock, irq.c). */
#ifndef RAINYDAY_ASM_RTC_H
#define RAINYDAY_ASM_RTC_H

#include <stdint.h>

uint64_t rtc_epoch(void);               /* seconds since 1970 */
void rtc_get(int t[6]);                 /* year, month, day, hour, minute, second */
void rtc_set(const int t[6]);
int64_t days_from_civil_k(int64_t y, unsigned m, unsigned d);
/* the alarm: month, day, hour, minute, second (the day and month in the
   registers the FADT names, when it names them); on: armed, its interrupt
   enabled (what ACPI's RTC wake needs). rtc_alarm_reach: how far ahead it
   can be set, in seconds (a day without a day register, as Linux's; with
   one, within the month; with a month register too, within the year) */
void rtc_alarm_hw(int on, int mon, int mday, int hour, int min, int sec);
uint64_t rtc_alarm_reach(void);

#endif
