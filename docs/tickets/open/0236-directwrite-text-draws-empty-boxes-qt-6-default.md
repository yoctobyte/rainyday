---
id: 0236
type: bug
area: gate
prio: 3
parent: 0152
blocked-by:
owner:
created: 2026-12-30
summary: Qt 6.11's DirectWrite font engine draws every glyph as an empty box under NOT (KeePassXC); GDI's engine draws right
---

# 0236 DirectWrite text draws empty boxes (Qt 6 default font engine)

What and why.

Done when: 

## Log

- 2026-12-30: opened.
- 2026-12-30: 12-29: KeePassXC 2.8.0 (Qt 6.11.2) on sys-aj: with the default font engine (DirectWrite, dwrite.dll) every glyph is drawn as an empty box, in menus, labels and buttons alike. The log has no font errors. With APPENV=QT_QPA_PLATFORM=windows:fontengine=gdi everything draws (job 89e3). Until this is fixed the apps-check keepassxc entry sets that. Next: what dwrite gives Qt (the font collection's families, GetGlyphIndices, the glyph run's outline or bitmap) in a small test program.
- 2026-12-30: 12-30: Audacity 4 (Qt 6.10, Qt Quick) draws no Qt Quick text with either font engine, while its QPainter-drawn labels show. That may be a separate cause (its theme fonts: see 0234).
- 2026-12-30: 12-30: two causes. (1) HKLM ...\Windows NT\CurrentVersion\Fonts was empty, and Wine's dwrite builds its system font collection from that key alone: 0 families (ntdwrite, user/ntdwrite.c, found it). NOT's registry now lists C:\ReactOS\Fonts' OpenType files each start (nt_reg.c fonts_key). (2) dwrite's Unix side (FreeType: outlines, bitmaps, metrics) is missing. notdwft.dll is Wine 11's dlls/dwrite/freetype.c, unchanged, built as PE with ReactOS's FreeType 2.10 (tools/notdwft-build.sh, into Wine's out). notext's Unix call dispatcher hands it the calls that come from dwrite.dll. Probe (job c348): 21 families, Arial found, glyph 36, ink: right. KeePassXC's window draws all its text on Qt's default DirectWrite engine, so the GDI-engine workaround is removed from apps-check. Not yet done: notdwft.dll for i386 (WINE_ARCH=i386 tools/notdwft-build.sh; notext's 32-bit dispatcher); ntdwrite in the full suite (it needs dwrite.dll staged there).
- 2026-12-30: 12-30: 32-bit too. The i386 notext.dll's Unix call dispatcher variable was 0, so a 32-bit Wine DLL's first Unix call called address 0. It is now set, and routes dwrite's calls to notdwft.dll i386 (WINE_ARCH=i386 tools/notdwft-build.sh, in Wine's out-i386; WOW32 dir wow32-am on seven). 32-bit ntdwrite (job fd18, putty32 run): 21 families, Arial found, glyph 36, ink: right. ntdwrite in the full suite is committed, not landed; it waits for the next full run.
