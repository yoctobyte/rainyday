/* Rainyday riscv64: the battery-backed clock (arch/common/rtc.c, if there is one;
   else the time starts at 0 until something sets it). */
#ifndef RAINYDAY_ASM_RTC_H
#define RAINYDAY_ASM_RTC_H

#include <stdint.h>
#include "asm/layout.h"

uint64_t rtc_epoch(void);               /* seconds since 1970 */
void rtc_get(int t[6]);                 /* year, month, day, hour, minute, second */
void rtc_set(const int t[6]);
int64_t days_from_civil_k(int64_t y, unsigned m, unsigned d);
static inline void rtc_alarm_hw(int on, int mon, int mday, int hour, int min, int sec)
{
    (void)on; (void)mon; (void)mday; (void)hour; (void)min; (void)sec;
}
#ifdef ARCH_SUSPEND
uint64_t rtc_alarm_reach(void);         /* (the chip's is set as the machine goes to sleep: rtc_wake_at) */
#else
static inline uint64_t rtc_alarm_reach(void) { return 86400; }
#endif

#endif
