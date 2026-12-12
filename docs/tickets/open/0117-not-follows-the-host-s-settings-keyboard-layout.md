---
id: 0117
type: feature
area: proc
prio: 45
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: time zone, locale, keyboard layout, DPI and colours from the host desktop, live; no ReactOS tool running for it
---

# 0117 NOT follows the host's settings: keyboard layout, locale, time zone, DPI, colours

The owner's decision of 12-10 (docs/not-owner-decisions.md, Look): NOT follows the host's settings. Keyboard layout and layout switching, locale, time zone, fonts/DPI and colours come from the host desktop, with no ReactOS tool (input.dll, intl.cpl, timedate.cpl) running in the background.

Done when: user/nthost.c (plain suite) checks each: the time zone and local time, the user's locale, DPI and the system colours as the host gives them, and a change while running.

## Log

- 2026-12-12: opened.
- 2026-12-12: Part 1: time zone and locale. not/nt_tz.c reads the host's zone ($TZ: a file, a name, or a bare POSIX rule; else /etc/localtime): the TZif table for the offset now, its footer's POSIX rule for the DST dates (NT's own form). It publishes the shared page's TimeZoneBias and TimeZoneId, re-checked each second (changes, DST), and answers SystemCurrentTimeZoneInformation and SystemTimeOfDayInformation. Against glibc's localtime for 12 zones (southern DST, +5:30, Dublin's negative DST, Lord Howe's 30-minute DST, abolished DST, a bare rule, no zone): no mismatch in 207k-1.2M times each, 1990-2060. Also found: NOT's BASE_STATIC_SERVER_DATA had TermsrvClientTimeZoneId 0, so kernel32 took a terminal server's zero bias for local time. It is now TIME_ZONE_ID_INVALID (offset 0x1AFC). not/nt_locale.c: the user's locale from LC_ALL/LC_TIME/LANG, the UI language from LC_ALL/LANGUAGE/LC_MESSAGES/LANG, about 100 ll_TT to LCID; the system locale stays en-US (1252's tables only). Keyboard layout and switching were already followed (not-x11 and not-wl: BKM_LAYOUT/BKM_KEYMAP). user/nthost.c in the suite (NOT run with TZ=CET-1CEST,M3.5.0,M10.5.0/3 LC_TIME=nl_NL.UTF-8): zone, local time +60, locale 0413 (decimal ',', 'maart'), UI and system 0409. Plain suite PASS.
