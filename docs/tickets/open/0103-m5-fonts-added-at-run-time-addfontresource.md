---
id: 0103
type: feature
area: proc
prio: 40
parent:
blocked-by:
owner:
created: 2026-12-10
summary: NtGdiAddFontResourceW (and the Ex and memory forms): fonts added at run time, private and public; fontview says tahoma.ttf is not a valid font file
---

# 0103 M5: fonts added at run time (AddFontResource)

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

NtGdiAddFontResourceW is not implemented: fontview says a TrueType file is not a font; apps that bring their own fonts (AddFontResourceEx, AddFontMemResourceEx) get none.

Done when: fontview shows tahoma.ttf; a test adds a private font and draws with it.

## Log

- 2026-12-10: opened.
