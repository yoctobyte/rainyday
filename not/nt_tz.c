/* NOT: the host's time zone (ticket 0117: NOT follows the host's settings).
   The zone: $TZ (":/path", ":Name", "Name" under /usr/share/zoneinfo; a bare POSIX rule like "CET-1CEST,M3.5.0,M10.5.0/3"
   too), else /etc/localtime. Its TZif file gives the offset in force now (the 64-bit transition table) and, in its
   footer, the POSIX rule for the years ahead, whose "Mm.w.d/time" dates are NT's own form (month, week 1-5 with 5 the
   last, weekday, local time). Read again when /etc/localtime (or the file $TZ names) changes: tz_tick, once a second.
   Published: the shared page's TimeZoneBias and TimeZoneId (kernel32's GetLocalTime, FileTimeToLocalFileTime), and
   RTL_TIME_ZONE_INFORMATION for SystemCurrentTimeZoneInformation (GetTimeZoneInformation). No ReactOS tool runs for it.
   No zone readable: UTC, as before. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "not.h"

static struct {
    int ok;                             /* a zone read (else UTC) */
    char path[512];                     /* its file ("" for a rule in $TZ itself) */
    struct timespec mtime;
    int64_t *at;                        /* transitions (Unix seconds), ascending */
    uint8_t *ty;                        /* each one's type */
    int n;
    int32_t off[64];                    /* the types: UTC offset (seconds east), DST */
    uint8_t dst[64];
    int ntypes, first;                  /* (first: the type before the first transition) */
    /* the footer's rule */
    int rule;                           /* it has DST dates */
    int32_t std_off, dst_off;           /* seconds east */
    char std_name[32], dst_name[32];
    int16_t sdate[8], ddate[8];         /* TIME_FIELDS: Year Month Day(week) Hour Minute Second Ms Weekday */
    int32_t ssec, dsec;                 /* the rules' local times, unclamped (seconds; may be < 0 or > 24 h) */
} tz;

static int64_t be(const uint8_t *p, int n)
{
    int64_t v = (int8_t)p[0];
    for (int i = 1; i < n; i++)
        v = v << 8 | p[i];
    return v;
}

/* a POSIX offset "[+-]hh[:mm[:ss]]": seconds, as written (west positive) */
static const char *posix_hms(const char *s, int32_t *v)
{
    int sign = 1;
    if (*s == '+' || *s == '-')
        sign = *s++ == '-' ? -1 : 1;
    if (*s < '0' || *s > '9')
        return 0;
    int32_t h = 0, m = 0, sec = 0;
    while (*s >= '0' && *s <= '9')
        h = h * 10 + (*s++ - '0');
    if (*s == ':') {
        s++;
        while (*s >= '0' && *s <= '9')
            m = m * 10 + (*s++ - '0');
        if (*s == ':') {
            s++;
            while (*s >= '0' && *s <= '9')
                sec = sec * 10 + (*s++ - '0');
        }
    }
    *v = sign * (h * 3600 + m * 60 + sec);
    return s;
}

static const char *posix_name(const char *s, char *out, size_t n)
{
    size_t k = 0;
    if (*s == '<') {
        for (s++; *s && *s != '>'; s++)
            if (k + 1 < n)
                out[k++] = *s;
        if (*s == '>')
            s++;
    } else
        for (; (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z'); s++)
            if (k + 1 < n)
                out[k++] = *s;
    out[k] = 0;
    return k >= 3 ? s : 0;
}

/* a date "Mm.w.d[/time]" into TIME_FIELDS (time: local, default 2:00; outside 0-23 h clamped: NT's form has no more) */
static const char *posix_date(const char *s, int16_t *f, int32_t *sec)
{
    if (*s != 'M')
        return 0;                       /* (Jn, n: day numbers, rare: no DST dates then) */
    int m = (int)strtol(s + 1, (char **)&s, 10);
    if (*s++ != '.')
        return 0;
    int w = (int)strtol(s, (char **)&s, 10);
    if (*s++ != '.')
        return 0;
    int d = (int)strtol(s, (char **)&s, 10);
    int32_t t = 7200;
    if (*s == '/' && !(s = posix_hms(s + 1, &t)))
        return 0;
    if (m < 1 || m > 12 || w < 1 || w > 5 || d < 0 || d > 6)
        return 0;
    *sec = t;
    if (t < 0)
        t = 0;
    if (t > 23 * 3600 + 59 * 60 + 59)
        t = 23 * 3600 + 59 * 60 + 59;
    memset(f, 0, 16);
    f[1] = (int16_t)m, f[2] = (int16_t)w, f[3] = (int16_t)(t / 3600), f[4] = (int16_t)(t / 60 % 60), f[5] = (int16_t)(t % 60);
    f[7] = (int16_t)d;
    return s;
}

/* the footer's rule: "STD off [DST [off] [,start[/t],end[/t]]]" */
static int posix_rule(const char *s)
{
    int32_t o;
    tz.rule = 0;
    if (!(s = posix_name(s, tz.std_name, sizeof tz.std_name)) || !(s = posix_hms(s, &o)))
        return -1;
    tz.std_off = tz.dst_off = -o;
    tz.dst_name[0] = 0;
    if (!*s)
        return 0;
    if (!(s = posix_name(s, tz.dst_name, sizeof tz.dst_name)))
        return -1;
    tz.dst_off = tz.std_off + 3600;
    if (*s && *s != ',') {
        if (!(s = posix_hms(s, &o)))
            return -1;
        tz.dst_off = -o;
    }
    if (*s == ',' && (s = posix_date(s + 1, tz.ddate, &tz.dsec)) && *s == ',' && posix_date(s + 1, tz.sdate, &tz.ssec))
        tz.rule = 1;
    return 0;
}

static int tzif_read(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < 44 || st.st_size > (1 << 20)) {
        close(fd);
        return -1;
    }
    uint8_t *b = malloc((size_t)st.st_size + 1);
    ssize_t got = b ? read(fd, b, (size_t)st.st_size) : -1;
    close(fd);
    if (got != st.st_size || memcmp(b, "TZif", 4)) {
        free(b);
        return -1;
    }
    b[got] = 0;
    const uint8_t *p = b, *end = b + got;
    int ver = b[4], tsz = 4;
    for (int pass = 0; pass < 2; pass++) {
        if (p + 44 > end)
            break;
        int64_t isut = be(p + 20, 4), isstd = be(p + 24, 4), leap = be(p + 28, 4), tim = be(p + 32, 4), typ = be(p + 36, 4),
                chr = be(p + 40, 4);
        const uint8_t *d = p + 44;
        int64_t len = tim * tsz + tim + typ * 6 + chr + leap * (tsz + 4) + isstd + isut;
        if (tim < 0 || typ <= 0 || typ > 64 || chr < 0 || d + len > end)
            break;
        if (pass == 1 || !ver) {        /* (the 64-bit block when there is one) */
            free(tz.at), free(tz.ty);
            tz.at = malloc(sizeof *tz.at * (size_t)(tim + 1));
            tz.ty = malloc((size_t)tim + 1);
            if (!tz.at || !tz.ty)
                break;
            for (int64_t i = 0; i < tim; i++) {
                tz.at[i] = be(d + i * tsz, tsz);
                tz.ty[i] = d[tim * tsz + i] < typ ? d[tim * tsz + i] : 0;
            }
            tz.n = (int)tim;
            const uint8_t *t = d + tim * tsz + tim, *names = t + typ * 6;
            tz.ntypes = (int)typ;
            tz.first = 0;
            for (int i = 0; i < typ; i++) {
                tz.off[i] = (int32_t)be(t + 6 * i, 4);
                tz.dst[i] = t[6 * i + 4];
                if (!tz.dst[i] && !tz.first)
                    tz.first = i;       /* (RFC 8536: the first standard type, else type 0) */
            }
            if (tz.dst[tz.first])
                tz.first = 0;
            /* names for a zone without a footer: the last standard and DST types' */
            tz.std_name[0] = tz.dst_name[0] = 0;
            for (int i = tz.n - 1; i >= 0 && (!tz.std_name[0] || !tz.dst_name[0]); i--) {
                int k = tz.ty[i];
                char *nm = tz.dst[k] ? tz.dst_name : tz.std_name;
                uint8_t ix = t[6 * k + 5];
                if (!nm[0] && ix < chr)
                    snprintf(nm, 32, "%.31s", (const char *)names + ix);
                if (!tz.dst[k] && !tz.std_off)
                    tz.std_off = tz.off[k];
                if (tz.dst[k] && !tz.dst_off)
                    tz.dst_off = tz.off[k];
            }
            if (!tz.std_name[0] && chr > 0)
                snprintf(tz.std_name, sizeof tz.std_name, "%.31s", (const char *)names + t[6 * tz.first + 5]);
            if (pass == 1 && d + len < end && d[len] == '\n') {     /* the footer */
                const uint8_t *f = d + len + 1, *nl = memchr(f, '\n', (size_t)(end - f));
                if (nl && nl > f) {
                    char rule[256];
                    snprintf(rule, sizeof rule, "%.*s", (int)(nl - f), (const char *)f);
                    posix_rule(rule);
                }
            }
            break;
        }
        p = d + len;
        tsz = 8;
    }
    free(b);
    if (!tz.at)
        return -1;
    tz.mtime = st.st_mtim;
    return 0;
}

static void tz_load(void)
{
    const char *e = getenv("TZ");
    char path[512] = "";
    tz.ok = 0;
    tz.rule = 0;
    tz.n = 0;
    tz.std_off = tz.dst_off = 0;
    snprintf(tz.std_name, sizeof tz.std_name, "UTC");
    snprintf(tz.dst_name, sizeof tz.dst_name, "UTC");
    if (e && *e) {
        const char *nm = *e == ':' ? e + 1 : e;
        if (*nm == '/')
            snprintf(path, sizeof path, "%s", nm);
        else if (!strstr(nm, ".."))
            snprintf(path, sizeof path, "/usr/share/zoneinfo/%s", nm);
        if (!path[0] || access(path, R_OK) < 0) {
            path[0] = 0;
            if (*e != ':' && !posix_rule(e)) {      /* ("CET-1CEST,M3.5.0,M10.5.0/3" itself) */
                tz.ok = 1;
                tz.path[0] = 0;
                return;
            }
        }
    } else
        snprintf(path, sizeof path, "/etc/localtime");
    if (path[0] && !tzif_read(path)) {
        tz.ok = 1;
        snprintf(tz.path, sizeof tz.path, "%s", path);
    }
    if (!tz.ok) {                       /* (none: UTC, whatever a failed rule left) */
        tz.rule = 0;
        tz.std_off = tz.dst_off = 0;
        snprintf(tz.std_name, sizeof tz.std_name, "UTC");
        snprintf(tz.dst_name, sizeof tz.dst_name, "UTC");
    }
}

/* days since 1970-01-01 of a civil date (proleptic Gregorian), and back (H. Hinnant's) */
static int64_t days_of(int64_t y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

static int64_t year_of(int64_t days)
{
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097, doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    return yoe + era * 400 + (mp >= 10);
}

/* a rule's date in year y as Unix time: the w-th weekday d of month m (5: the last), at its local time, in the
   offset in force before the switch (before: seconds east) */
static int64_t rule_utc(int64_t y, const int16_t *f, int32_t sec, int32_t before)
{
    int64_t d1 = days_of(y, f[1], 1);
    int wd1 = (int)(((d1 % 7) + 11) % 7);                       /* (1970-01-01: Thursday, 4) */
    int day = 1 + (f[7] - wd1 + 7) % 7 + 7 * (f[2] - 1);
    int mdays = (int)((f[1] == 12 ? days_of(y + 1, 1, 1) : days_of(y, f[1] + 1, 1)) - d1);
    while (day > mdays)
        day -= 7;
    return (d1 + day - 1) * 86400 + sec - before;
}

/* the offset (seconds east) and DST at Unix time t */
static void tz_at(int64_t t, int32_t *off, int *dst)
{
    *off = 0, *dst = 0;
    if (!tz.ok)
        return;
    if (tz.n && t < tz.at[tz.n - 1]) {
        int lo = 0, hi = tz.n;          /* (the last transition at or before t) */
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (tz.at[mid] <= t)
                lo = mid + 1;
            else
                hi = mid;
        }
        int k = lo ? tz.ty[lo - 1] : tz.first;
        *off = tz.off[k], *dst = tz.dst[k];
        return;
    }
    if (!tz.rule) {                     /* past the table, no rule: its last type (or the footer's fixed offset) */
        if (tz.n)
            *off = tz.off[tz.ty[tz.n - 1]], *dst = tz.dst[tz.ty[tz.n - 1]];
        else
            *off = tz.std_off;
        return;
    }
    int64_t y = year_of((t + tz.std_off) / 86400 - ((t + tz.std_off) % 86400 < 0));
    int64_t start = rule_utc(y, tz.ddate, tz.dsec, tz.std_off), stop = rule_utc(y, tz.sdate, tz.ssec, tz.dst_off);
    int in = start < stop ? (t >= start && t < stop) : !(t >= stop && t < start);
    *off = in ? tz.dst_off : tz.std_off;
    *dst = in;
}

static int tz_loaded;

static void tz_need(void)
{
    if (!tz_loaded) {
        tz_loaded = 1;
        tz_load();
    }
}

/* once a second or so: the zone's file changed (the host's settings): read again */
void tz_tick(void)
{
    tz_need();
    const char *path = tz.path[0] ? tz.path : (getenv("TZ") && *getenv("TZ") ? 0 : "/etc/localtime");
    if (!path)
        return;
    struct stat st;
    if (stat(path, &st) < 0 ? tz.ok : st.st_mtim.tv_sec != tz.mtime.tv_sec || st.st_mtim.tv_nsec != tz.mtime.tv_nsec ||
                                          !tz.ok) {
        int was = tz.ok;
        tz_load();
        if (tz.ok || was)
            fprintf(stderr, "not: time zone %s (%s)\n", tz.ok ? tz.std_name : "UTC", tz.ok ? tz.path : "none readable");
        tz_registry();
    }
}

/* the zone as the registry's TimeZoneInformation (a later ReactOS's kernel32, Wine's locale code, reads it there:
   RtlQueryDynamicTimeZoneInformation, 0149), from tz_rtl's; volatile, NOT's own */
void tz_registry(void)
{
    static const char key[] = "\\Registry\\Machine\\System\\ControlSet001\\Control\\TimeZoneInformation";
    uint8_t z[172];
    tz_rtl(z);
    if (!z[4])                          /* (no zone readable: UTC, by name too) */
        z[4] = 'U', z[6] = 'T', z[8] = 'C', z[88] = 'U', z[90] = 'T', z[92] = 'C';
    uint16_t w[33];
    uint32_t zero = 0;
    for (int which = 0; which < 2; which++) {
        const uint8_t *n = z + (which ? 88 : 4);
        int i = 0;
        for (; i < 32 && (n[2 * i] || n[2 * i + 1]); i++)
            w[i] = (uint16_t)(n[2 * i] | n[2 * i + 1] << 8);
        w[i] = 0;
        reg_put(key, which ? "DaylightName" : "StandardName", 1 /* REG_SZ */, w, (uint32_t)(i + 1) * 2);
        if (!which)
            reg_put(key, "TimeZoneKeyName", 1, w, (uint32_t)(i + 1) * 2);
    }
    reg_put(key, "Bias", 4 /* REG_DWORD */, z, 4);
    reg_put(key, "StandardBias", 4, z + 84, 4);
    reg_put(key, "DaylightBias", 4, z + 168, 4);
    reg_put(key, "StandardStart", 3 /* REG_BINARY */, z + 68, 16);
    reg_put(key, "DaylightStart", 3, z + 152, 16);
    reg_put(key, "DynamicDaylightTimeDisabled", 4, &zero, 4);
    /* and the zone's own key in Time Zones, named as TimeZoneKeyName (kernel32 opens it: no key, TIME_ZONE_ID_INVALID):
       Std, Dlt, Display and TZI (Bias, StandardBias, DaylightBias, StandardDate, DaylightDate: 44 bytes) */
    char zk[256];
    snprintf(zk, sizeof zk, "\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\%s",
             tz.ok && tz.std_name[0] ? tz.std_name : "UTC");   /* (the same as z's: tz_rtl's name) */
    for (int which = 0; which < 2; which++) {
        const uint8_t *n = z + (which ? 88 : 4);
        int i = 0;
        for (; i < 32 && (n[2 * i] || n[2 * i + 1]); i++)
            w[i] = (uint16_t)(n[2 * i] | n[2 * i + 1] << 8);
        w[i] = 0;
        reg_put(zk, which ? "Dlt" : "Std", 1, w, (uint32_t)(i + 1) * 2);
        if (!which)
            reg_put(zk, "Display", 1, w, (uint32_t)(i + 1) * 2);
    }
    uint8_t tzi[44];
    memcpy(tzi, z, 4);
    memcpy(tzi + 4, z + 84, 4);
    memcpy(tzi + 8, z + 168, 4);
    memcpy(tzi + 12, z + 68, 16);
    memcpy(tzi + 28, z + 152, 16);
    reg_put(zk, "TZI", 3, tzi, 44);
}

/* now: the bias (UTC - local, 100 ns units, as the shared page's TimeZoneBias) and TimeZoneId (0 unknown, 1 standard,
   2 daylight) */
void tz_now(int64_t *bias, uint32_t *id)
{
    tz_need();
    int32_t off;
    int dst;
    tz_at((int64_t)time(0), &off, &dst);
    *bias = -(int64_t)off * 10000000;
    *id = !tz.ok || !tz.rule ? 0 : dst ? 2 : 1;
}

/* RTL_TIME_ZONE_INFORMATION (172 bytes) */
void tz_rtl(uint8_t *z)
{
    tz_need();
    memset(z, 0, 172);
    int32_t off;
    int dst;
    tz_at((int64_t)time(0), &off, &dst);
    int32_t std = !tz.ok ? 0 : tz.rule ? tz.std_off : off;    /* (no rule: what is in force now, as the standard) */
    int32_t bias = -std / 60;
    memcpy(z, &bias, 4);
    for (int i = 0; tz.std_name[i] && i < 31; i++)
        z[4 + 2 * i] = (uint8_t)tz.std_name[i];
    const char *dn = tz.dst_name[0] ? tz.dst_name : tz.std_name;
    for (int i = 0; dn[i] && i < 31; i++)
        z[88 + 2 * i] = (uint8_t)dn[i];
    if (tz.ok && tz.rule) {
        memcpy(z + 68, tz.sdate, 16);
        memcpy(z + 152, tz.ddate, 16);
        int32_t db = -(tz.dst_off - tz.std_off) / 60;
        memcpy(z + 168, &db, 4);        /* DaylightBias (StandardBias 0) */
    }
}
