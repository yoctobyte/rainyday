/* Rainyday: /dev/rtc0, the hardware clock (the CMOS RTC), for hwclock:
   reading and setting its date and time. The clock keeps UTC or local
   time as the system chose; it is only read here, not interpreted. */
#include <stdint.h>
#include "../fs.h"
#include "../proc.h"
#include "../cred.h"
#include "../errno.h"
#include "../uaccess.h"
#include "asm/rtc.h"

#define RTC_RD_TIME  0x80247009
#define RTC_SET_TIME 0x4024700A

struct rtc_time {                       /* struct tm's first nine fields */
    int sec, min, hour, mday, mon, year, wday, yday, isdst;
};

long rtc_ioctl(uint64_t req, unsigned long arg)
{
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
