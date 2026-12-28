/* Rainyday: adjtimex and clock_adjtime. The realtime clock's discipline, as
   NTP daemons (and adjtime()) use it: a frequency correction and a tick
   length, applied every tick; an offset slewed away at no more than
   500 ppm; a step (ADJ_SETOFFSET); the status bits, maximum and estimated
   error, time constant and TAI offset, kept and reported. The kernel PLL
   and FLL themselves are not modelled: an ADJ_OFFSET is slewed as given. */
#include <stdint.h>
#include "proc.h"
#include "cred.h"
#include "errno.h"
#include "lib/string.h"
#include "uaccess.h"

#define ADJ_OFFSET            0x0001
#define ADJ_FREQUENCY         0x0002
#define ADJ_MAXERROR          0x0004
#define ADJ_ESTERROR          0x0008
#define ADJ_STATUS            0x0010
#define ADJ_TIMECONST         0x0020
#define ADJ_TAI               0x0080
#define ADJ_SETOFFSET         0x0100
#define ADJ_MICRO             0x1000
#define ADJ_NANO              0x2000
#define ADJ_TICK              0x4000
#define ADJ_OFFSET_SINGLESHOT 0x8001
#define ADJ_OFFSET_SS_READ    0xA001

#define STA_PLL     0x0001
#define STA_INS     0x0010
#define STA_DEL     0x0020
#define STA_UNSYNC  0x0040
#define STA_NANO    0x2000
#define STA_RONLY   0xFF00              /* PPSSIGNAL .. CLK: the kernel's own */

#define TIME_OK     0
#define TIME_INS    1
#define TIME_DEL    2
#define TIME_ERROR  5

#define MAXFREQ     (500LL << 16)       /* 500 ppm, scaled */
#define MAXSLEW_PPM 500
#define TICK_US     (1000000 / HZ)

struct timex_k {
    uint32_t modes;
    int32_t pad0;
    int64_t offset, freq, maxerror, esterror;
    int32_t status, pad1;
    int64_t constant, precision, tolerance;
    int64_t time_sec, time_usec;
    int64_t tick, ppsfreq, jitter;
    int32_t shift, pad2;
    int64_t stabil, jitcnt, calcnt, errcnt, stbcnt;
    int32_t tai;
    int32_t pad3[11];
};
_Static_assert(sizeof(struct timex_k) == 208, "struct timex");

static int64_t freq;                    /* ppm << 16 */
static int64_t tick_us = TICK_US;
static int64_t slew_ns;                 /* what is still to be slewed away */
static int64_t frac;                    /* the frequency's part of a ns, << 16 */
static int status = STA_UNSYNC;
static int64_t maxerror = 16000000, esterror = 16000000, constant = 2;
static int tai;

/* every tick: the frequency, the tick length, and the slew */
void timex_tick(void)
{
    const int64_t tick_ns = 1000000000 / HZ;
    int64_t ns = (tick_us - TICK_US) * 1000;
    /* freq ppm << 16: tick_ns * freq / 1e6 ns, << 16 */
    frac += freq * tick_ns / 1000000;
    ns += frac / 65536;
    frac %= 65536;
    if (slew_ns) {
        int64_t most = tick_ns * MAXSLEW_PPM / 1000000;
        int64_t step = slew_ns > most ? most : slew_ns < -most ? -most : slew_ns;
        slew_ns -= step;
        ns += step;
    }
    if (ns)
        realtime_shift(ns);
    static int n;                       /* (its own count: ticks has gone on by many already when
                                           this runs for each of them, after an idle halt) */
    if (++n >= HZ) {
        n = 0;
        if (maxerror < 16000000)
            maxerror += 500;            /* it grows by the tolerance, 500 us a second */
    }
}

/* a 32-bit program's (its first calls: longs of 32 bits): the same fields,
   each one word */
struct timex_old {
    uint32_t modes;
    int32_t offset, freq, maxerror, esterror, status, constant, precision, tolerance;
    int32_t time_sec, time_usec, tick, ppsfreq, jitter, shift, stabil, jitcnt, calcnt, errcnt, stbcnt;
    int32_t tai, pad[11];
};
_Static_assert(sizeof(struct timex_old) == 128, "old struct timex");

static long adjust(struct timex_k *t)
{
    uint32_t m = t->modes;
    if ((m & 0x8000) && (m & ADJ_OFFSET_SINGLESHOT) != ADJ_OFFSET_SINGLESHOT)
        return -EINVAL;                 /* (ADJ_ADJTIME alone: Linux's timekeeping_validate_timex) */
    if (m && m != ADJ_OFFSET_SS_READ && !capable(CAP_SYS_TIME))
        return -EPERM;
    if ((m & ADJ_TICK) && (t->tick < 900000 / HZ || t->tick > 1100000 / HZ))
        return -EINVAL;
    if (m & ADJ_SETOFFSET) {
        int64_t sub = t->time_usec;
        if (!(m & ADJ_NANO) ? (sub < 0 || sub >= 1000000) : (sub < 0 || sub >= 1000000000))
            return -EINVAL;
    }
    int64_t old_slew = slew_ns;
    if ((m & ADJ_OFFSET_SINGLESHOT) == ADJ_OFFSET_SINGLESHOT) {
        if (m != ADJ_OFFSET_SS_READ)
            slew_ns = t->offset * 1000; /* adjtime(): microseconds */
    } else {
        if (m & ADJ_NANO)
            status |= STA_NANO;
        if (m & ADJ_MICRO)
            status &= ~STA_NANO;
        if (m & ADJ_STATUS)
            status = (status & STA_RONLY) | (t->status & ~STA_RONLY);
        if (m & ADJ_FREQUENCY)
            freq = t->freq > MAXFREQ ? MAXFREQ : t->freq < -MAXFREQ ? -MAXFREQ : t->freq;
        if (m & ADJ_MAXERROR)
            maxerror = t->maxerror;
        if (m & ADJ_ESTERROR)
            esterror = t->esterror;
        if (m & ADJ_TIMECONST)
            constant = t->constant < 0 ? 0 : t->constant;
        if (m & ADJ_TAI)
            tai = (int)t->constant;
        if (m & ADJ_TICK)
            tick_us = t->tick;
        if (m & ADJ_OFFSET) {
            int64_t off = t->offset;
            int64_t lim = (status & STA_NANO) ? 500000000 : 500000;
            off = off > lim ? lim : off < -lim ? -lim : off;
            slew_ns = (status & STA_NANO) ? off : off * 1000;
        }
        if (m & ADJ_SETOFFSET)
            realtime_shift(t->time_sec * 1000000000 +
                           ((m & ADJ_NANO) ? t->time_usec : t->time_usec * 1000));
    }

    /* what it is now */
    int ss = (m & ADJ_OFFSET_SINGLESHOT) == ADJ_OFFSET_SINGLESHOT;
    memset(t, 0, sizeof *t);
    t->modes = m;
    if (ss)
        t->offset = old_slew / 1000;    /* adjtime()'s old delta, microseconds */
    else
        t->offset = (status & STA_NANO) ? slew_ns : slew_ns / 1000;
    t->freq = freq;
    t->maxerror = maxerror;
    t->esterror = esterror;
    t->status = status;
    t->constant = constant;
    t->precision = 1;
    t->tolerance = MAXFREQ;
    int64_t sec, nsec;
    realtime_now(&sec, &nsec);
    t->time_sec = sec;
    t->time_usec = (status & STA_NANO) ? nsec : nsec / 1000;
    t->tick = tick_us;
    t->shift = 0;
    t->tai = tai;
    if (status & STA_UNSYNC)
        return TIME_ERROR;
    return (status & STA_INS) ? TIME_INS : (status & STA_DEL) ? TIME_DEL : TIME_OK;
}

static long adjtimex_old(unsigned long ut)
{
    struct timex_old o;
    struct timex_k t;
    if (copy_from_user(&o, ut, sizeof o))
        return -EFAULT;
    memset(&t, 0, sizeof t);
#define EACH(X) X(modes) X(offset) X(freq) X(maxerror) X(esterror) X(status) X(constant) X(precision) X(tolerance) \
    X(time_sec) X(time_usec) X(tick) X(ppsfreq) X(jitter) X(shift) X(stabil) X(jitcnt) X(calcnt) X(errcnt) X(stbcnt) X(tai)
#define WIDEN(f) t.f = o.f;
#define NARROW(f) o.f = (__typeof__(o.f))t.f;
    EACH(WIDEN)
    long r = adjust(&t);
    memset(&o, 0, sizeof o);
    EACH(NARROW)
    if (r >= 0 && copy_to_user(ut, &o, sizeof o))
        return -EFAULT;
    return r;
}

long sys_adjtimex(unsigned long ut, int old)
{
    if (old)
        return adjtimex_old(ut);
    struct timex_k t;
    if (copy_from_user(&t, ut, sizeof t))
        return -EFAULT;
    long r = adjust(&t);
    if (r >= 0 && copy_to_user(ut, &t, sizeof t))
        return -EFAULT;                 /* (applied, as Linux) */
    return r;
}

long sys_clock_adjtime(int clock, uint64_t ut, int old)
{
    if (clock == 0)
        return sys_adjtimex(ut, old);
    if (clock == 1 || clock == 4 || clock == 7 || (clock >= 2 && clock <= 11))
        return -EOPNOTSUPP;             /* a clock that cannot be adjusted */
    return -EINVAL;
}
