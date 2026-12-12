/* NOT: the host's locale as NT's (ticket 0117: NOT follows the host's settings).
   The user's locale (formats: dates, numbers, currency) from LC_ALL, LC_TIME, LANG; the UI language from LC_ALL,
   LANGUAGE's first, LC_MESSAGES, LANG: POSIX "ll_TT[.codeset][@mod]" to an LCID, by language and territory, else the
   language's main one. "C", "POSIX" and unknown ones: en-US, as before. The system locale (the ANSI code page) stays
   en-US: NOT ships 1252's tables. ReactOS's kernel32 has each locale's data in its resources; NOT only names it. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "not.h"

static const struct { const char *ll, *tt; uint16_t lcid; } locales[] = {
    /* (per language its main territory first: the fallback for the language alone) */
    { "en", "US", 0x0409 }, { "en", "GB", 0x0809 }, { "en", "AU", 0x0C09 }, { "en", "CA", 0x1009 }, { "en", "NZ", 0x1409 },
    { "en", "IE", 0x1809 }, { "en", "ZA", 0x1C09 }, { "en", "IN", 0x4009 }, { "en", "SG", 0x4809 }, { "en", "PH", 0x3409 },
    { "nl", "NL", 0x0413 }, { "nl", "BE", 0x0813 },
    { "de", "DE", 0x0407 }, { "de", "CH", 0x0807 }, { "de", "AT", 0x0C07 }, { "de", "LU", 0x1007 }, { "de", "LI", 0x1407 },
    { "fr", "FR", 0x040C }, { "fr", "BE", 0x080C }, { "fr", "CA", 0x0C0C }, { "fr", "CH", 0x100C }, { "fr", "LU", 0x140C },
    { "es", "ES", 0x0C0A }, { "es", "MX", 0x080A }, { "es", "AR", 0x2C0A }, { "es", "CO", 0x240A }, { "es", "CL", 0x340A },
    { "es", "PE", 0x280A }, { "es", "VE", 0x200A }, { "es", "US", 0x540A },
    { "it", "IT", 0x0410 }, { "it", "CH", 0x0810 },
    { "pt", "PT", 0x0816 }, { "pt", "BR", 0x0416 },
    { "da", "DK", 0x0406 }, { "sv", "SE", 0x041D }, { "sv", "FI", 0x081D }, { "nb", "NO", 0x0414 }, { "no", "NO", 0x0414 },
    { "nn", "NO", 0x0814 }, { "fi", "FI", 0x040B }, { "is", "IS", 0x040F }, { "fy", "NL", 0x0462 },
    { "pl", "PL", 0x0415 }, { "cs", "CZ", 0x0405 }, { "sk", "SK", 0x041B }, { "sl", "SI", 0x0424 }, { "hr", "HR", 0x041A },
    { "sr", "RS", 0x241A }, { "bs", "BA", 0x141A }, { "hu", "HU", 0x040E }, { "ro", "RO", 0x0418 }, { "bg", "BG", 0x0402 },
    { "el", "GR", 0x0408 }, { "tr", "TR", 0x041F }, { "ru", "RU", 0x0419 }, { "uk", "UA", 0x0422 }, { "be", "BY", 0x0423 },
    { "lt", "LT", 0x0427 }, { "lv", "LV", 0x0426 }, { "et", "EE", 0x0425 }, { "ga", "IE", 0x083C }, { "cy", "GB", 0x0452 },
    { "ca", "ES", 0x0403 }, { "eu", "ES", 0x042D }, { "gl", "ES", 0x0456 }, { "mt", "MT", 0x043A }, { "sq", "AL", 0x041C },
    { "mk", "MK", 0x042F }, { "ka", "GE", 0x0437 }, { "hy", "AM", 0x042B }, { "az", "AZ", 0x042C }, { "kk", "KZ", 0x043F },
    { "he", "IL", 0x040D }, { "ar", "SA", 0x0401 }, { "ar", "EG", 0x0C01 }, { "fa", "IR", 0x0429 }, { "ur", "PK", 0x0420 },
    { "hi", "IN", 0x0439 }, { "bn", "IN", 0x0445 }, { "ta", "IN", 0x0449 }, { "te", "IN", 0x044A }, { "mr", "IN", 0x044E },
    { "th", "TH", 0x041E }, { "vi", "VN", 0x042A }, { "id", "ID", 0x0421 }, { "ms", "MY", 0x043E },
    { "zh", "CN", 0x0804 }, { "zh", "TW", 0x0404 }, { "zh", "HK", 0x0C04 }, { "zh", "SG", 0x1004 },
    { "ja", "JP", 0x0411 }, { "ko", "KR", 0x0412 }, { "af", "ZA", 0x0436 }, { "sw", "KE", 0x0441 },
};

/* "nl_NL.UTF-8@euro" (or "nl-NL", "nl") to an LCID; 0 if none */
static uint16_t lcid_of(const char *s)
{
    if (!s || !*s || !strcmp(s, "C") || !strncmp(s, "C.", 2) || !strcmp(s, "POSIX"))
        return 0;
    char ll[8] = "", tt[8] = "";
    size_t i = 0, k = 0;
    while (s[i] && s[i] != '_' && s[i] != '-' && s[i] != '.' && s[i] != '@' && k < sizeof ll - 1)
        ll[k++] = (char)(s[i++] | 0x20);
    ll[k] = 0;
    if (s[i] == '_' || s[i] == '-') {
        i++;
        k = 0;
        while (s[i] && s[i] != '.' && s[i] != '@' && k < sizeof tt - 1)
            tt[k++] = (char)(s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i]), i++;
        tt[k] = 0;
    }
    uint16_t lang_only = 0;
    for (size_t j = 0; j < sizeof locales / sizeof locales[0]; j++)
        if (!strcmp(locales[j].ll, ll)) {
            if (!strcmp(locales[j].tt, tt))
                return locales[j].lcid;
            if (!lang_only)
                lang_only = locales[j].lcid;
        }
    return lang_only;
}

static const char *first_set(const char *const *names)
{
    for (int i = 0; names[i]; i++) {
        const char *v = getenv(names[i]);
        if (v && *v)
            return v;
    }
    return 0;
}

/* the user's locale (formats) */
uint32_t host_user_lcid(void)
{
    static const char *const names[] = { "LC_ALL", "LC_TIME", "LANG", 0 };
    uint16_t l = lcid_of(first_set(names));
    return l ? l : 0x409;
}

/* the UI language: LANGUAGE's first entry ("nl:en") ahead of LC_MESSAGES (but after LC_ALL, as gettext) */
uint16_t host_ui_lang(void)
{
    const char *all = getenv("LC_ALL");
    uint16_t l = lcid_of(all);
    if (!l) {
        const char *lg = getenv("LANGUAGE");
        char first[32] = "";
        if (lg && *lg) {
            size_t n = strcspn(lg, ":");
            snprintf(first, sizeof first, "%.*s", (int)(n < sizeof first - 1 ? n : sizeof first - 1), lg);
        }
        l = lcid_of(first);
    }
    if (!l) {
        static const char *const names[] = { "LC_MESSAGES", "LANG", 0 };
        l = lcid_of(first_set(names));
    }
    return l ? l : 0x409;
}
