---
id: 0236
type: bug
area: gate
prio: 3
parent: 0234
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
