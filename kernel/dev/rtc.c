/* Rainyday: /dev/rtc0, the hardware clock (the CMOS RTC), for hwclock:
   reading and setting its date and time; and its wake alarm (rtcwake:
   RTC_WKALM_SET/RD, RTC_ALM_SET/READ, RTC_AIE_ON/OFF, and sysfs's
   wakealarm), which wakes the machine from suspend to RAM (ACPI's RTC
   event, set at sleep time when an alarm is armed). The clock keeps UTC or local
   time as the system chose; it is only read here, not interpreted. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../uaccess.h"
#include "asm/rtc.h"
#include "rtc.h"
#include "../kprintf.h"
#include "../lib/string.h"

#define RTC_RD_TIME  0x80247009
#define RTC_SET_TIME 0x4024700A
#define RTC_AIE_ON   0x7001
#define RTC_AIE_OFF  0x7002
#define RTC_ALM_SET  0x40247007
#define RTC_ALM_READ 0x80247008
#define RTC_WKALM_SET 0x4028700F
#define RTC_WKALM_RD  0x80287010

struct rtc_time {                       /* struct tm's first nine fields */
    int sec, min, hour, mday, mon, year, wday, yday, isdst;
};

struct rtc_wkalrm {
    unsigned char enabled, pending;
    struct rtc_time time;
};

/* the alarm: when (seconds since 1970, as the clock counts), armed or not */
static uint64_t alarm_at;
static int alarm_on;

static void to_tm(uint64_t e, struct rtc_time *r)
{
    int64_t days = (int64_t)(e / 86400);
    int64_t y = 1970;                   /* (civil from days, by the year: a few iterations) */
    while (days_from_civil_k(y + 1, 1, 1) <= days)
        y++;
    int m = 1;
    while (m < 12 && days_from_civil_k(y, (unsigned)m + 1, 1) <= days)
        m++;
    r->year = (int)y - 1900;
    r->mon = m - 1;
    r->mday = (int)(days - days_from_civil_k(y, (unsigned)m, 1)) + 1;
    r->hour = (int)(e % 86400 / 3600);
    r->min = (int)(e % 3600 / 60);
    r->sec = (int)(e % 60);
    r->wday = (int)((days % 7 + 11) % 7);
    r->yday = (int)(days - days_from_civil_k(y, 1, 1));
    r->isdst = 0;
}

static int from_tm(const struct rtc_time *r, uint64_t *e)
{
    if (r->year < 70 || r->year > 199 || r->mon < 0 || r->mon > 11 || r->mday < 1 || r->mday > 31 ||
        r->hour < 0 || r->hour > 23 || r->min < 0 || r->min > 59 || r->sec < 0 || r->sec > 59)
        return -EINVAL;
    *e = (uint64_t)(days_from_civil_k(r->year + 1900, (unsigned)r->mon + 1, (unsigned)r->mday) * 86400 +
                    r->hour * 3600 + r->min * 60 + r->sec);
    return 0;
}

static void arm(uint64_t at, int on)
{
    alarm_at = at;
    alarm_on = on;
    struct rtc_time t;
    to_tm(at, &t);
    rtc_alarm_hw(on, t.mon + 1, t.mday, t.hour, t.min, t.sec);
}

/* a time the alarm can be set for: ahead no further than the clock's
   registers reach (else it would go off early: EINVAL, as Linux's) */
static int reachable(uint64_t at)
{
    uint64_t now = rtc_epoch();
    return at <= now || at - now < rtc_alarm_reach() ? 0 : -EINVAL;
}

/* an alarm set for a time to come (ACPI: the RTC event enabled for the sleep) */
int rtc_wake_armed(void)
{
    if (alarm_on && alarm_at <= rtc_epoch())
        arm(alarm_at, 0);               /* (gone off, or past: as Linux's, no longer armed) */
    return alarm_on;
}

/* when that is; 0: none */
uint64_t rtc_wake_time(void)
{
    return rtc_wake_armed() ? alarm_at : 0;
}

/* sysfs's wakealarm: read, when (or nothing); written: seconds since 1970,
   "+N" from now, 0 to clear. A new time while one is armed: EBUSY */
long rtc_wakealarm(const char *s, int write, char *out, size_t n)
{
    if (!write) {
        rtc_wake_armed();
        return alarm_on ? ksnprintf(out, n, "%llu\n", (unsigned long long)alarm_at) : 0;
    }
    int rel = *s == '+';
    uint64_t v = 0;
    for (s += rel; *s >= '0' && *s <= '9'; s++)
        v = v * 10 + (uint64_t)(*s - '0');
    if (*s && *s != '\n')
        return -EINVAL;
    if (v == 0 && !rel) {
        arm(0, 0);
        return 0;
    }
    if (rtc_wake_armed() && !rel)
        return -EBUSY;
    uint64_t at = rel ? rtc_epoch() + v : v;
    if (reachable(at) < 0)
        return -EINVAL;
    arm(at, 1);
    return 0;
}

static long alarm_ioctl(uint64_t req, unsigned long arg)
{
    struct rtc_wkalrm w;
    memset(&w, 0, sizeof w);
    switch (req) {
    case RTC_AIE_ON:
    case RTC_AIE_OFF:
        if (!capable(CAP_SYS_TIME))
            return -EACCES;
        arm(alarm_at, req == RTC_AIE_ON);
        return 0;
    case RTC_ALM_READ:
    case RTC_WKALM_RD:
        w.enabled = (unsigned char)rtc_wake_armed();
        to_tm(alarm_at, &w.time);
        return req == RTC_ALM_READ ? copy_to_user(arg, &w.time, sizeof w.time) : copy_to_user(arg, &w, sizeof w);
    }
    /* RTC_ALM_SET: the time only, today's date (enabled by AIE_ON); WKALM_SET: both */
    if (!capable(CAP_SYS_TIME))
        return -EACCES;
    if (req == RTC_ALM_SET) {
        if (copy_from_user(&w.time, arg, sizeof w.time))
            return -EFAULT;
        uint64_t now = rtc_epoch();
        to_tm(now, &w.time);            /* (the date filled in; the time as given) */
        struct rtc_time t;
        if (copy_from_user(&t, arg, sizeof t))
            return -EFAULT;
        w.time.hour = t.hour, w.time.min = t.min, w.time.sec = t.sec;
        uint64_t at;
        if (from_tm(&w.time, &at) < 0)
            return -EINVAL;
        if (at <= now)
            at += 86400;                /* (the time next comes round) */
        arm(at, alarm_on);
        return 0;
    }
    if (copy_from_user(&w, arg, sizeof w))
        return -EFAULT;
    uint64_t at;
    if (from_tm(&w.time, &at) < 0)
        return -EINVAL;
    if (w.enabled && reachable(at) < 0)
        return -EINVAL;
    arm(at, w.enabled != 0);
    return 0;
}

long rtc_ioctl(uint64_t req, unsigned long arg)
{
    if (req == RTC_AIE_ON || req == RTC_AIE_OFF || req == RTC_ALM_SET || req == RTC_ALM_READ ||
        req == RTC_WKALM_SET || req == RTC_WKALM_RD)
        return alarm_ioctl(req, arg);
    if (req != RTC_RD_TIME && req != RTC_SET_TIME)
        return -ENOTTY;
    struct rtc_time rt, *r = &rt;
    int t[6];
    if (req == RTC_RD_TIME) {
        rtc_get(t);
        int64_t days = days_from_civil_k(t[0], (unsigned)t[1], (unsigned)t[2]);
        r->year = t[0] - 1900;
        r->mon = t[1] - 1;
        r->mday = t[2];
        r->hour = t[3];
        r->min = t[4];
        r->sec = t[5];
        r->wday = (int)((days % 7 + 11) % 7);    /* 1970-01-01 was a Thursday */
        r->yday = (int)(days - days_from_civil_k(t[0], 1, 1));
        r->isdst = 0;
        return copy_to_user(arg, r, sizeof *r);
    }
    if (!capable(CAP_SYS_TIME))
        return -EACCES;
    if (copy_from_user(r, arg, sizeof *r))
        return -EFAULT;
    if (r->year < 100 || r->year > 199 || r->mon < 0 || r->mon > 11 || r->mday < 1 ||
        r->mday > 31 || r->hour < 0 || r->hour > 23 || r->min < 0 || r->min > 59 ||
        r->sec < 0 || r->sec > 59)
        return -EINVAL;
    t[0] = r->year + 1900;
    t[1] = r->mon + 1;
    t[2] = r->mday;
    t[3] = r->hour;
    t[4] = r->min;
    t[5] = r->sec;
    rtc_set(t);
    return 0;
}
