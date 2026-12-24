/* Rainyday s390x: the wall clock is the TOD clock, whose 0 is in 1900 (timer.c). No alarm. */
#ifndef RAINYDAY_ASM_RTC_H
#define RAINYDAY_ASM_RTC_H

#include <stdint.h>

#define ARCH_RTC                        /* (arch/common/rtc.c asks these) */
int64_t rtc_fw_get(void);
static inline void rtc_fw_set(const int t[6]) { (void)t; }      /* (the machine's: not ours to set) */

uint64_t rtc_epoch(void);               /* seconds since 1970 */
void rtc_get(int t[6]);                 /* year, month, day, hour, minute, second */
void rtc_set(const int t[6]);
int64_t days_from_civil_k(int64_t y, unsigned m, unsigned d);
static inline void rtc_alarm_hw(int on, int mon, int mday, int hour, int min, int sec)
{
    (void)on; (void)mon; (void)mday; (void)hour; (void)min; (void)sec;
}
static inline uint64_t rtc_alarm_reach(void) { return 86400; }

#endif
