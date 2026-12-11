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
- 2026-12-11: done.
  - **The calls:** NtGdiAddFontResourceW, NtGdiRemoveFontResourceW, NtGdiAddFontMemResourceEx,
    NtGdiRemoveFontMemResourceEx and NtGdiGetFontResourceInfoInternalW (types 0–4, as ReactOS's win32k
    answers; fontview asks for 1 and 2).
    - Added faces come first for their family name.
    - Public ones are everyone's until NOT stops. FR_PRIVATE and memory fonts belong to the process and
      go when it ends.
    - Each TTC face is added. EnumFontFamilies lists the added families; GetFontData gives their bytes.
  - **Parsed outside NOT (not/nt_fontd.c):** stb_truetype trusts what it reads, and a program's font may be
    hostile (a web font, say).
    - A helper forked from NOT parses and draws them. It closes every descriptor but its socket to NOT,
      takes an arena for its memory, then seals itself in seccomp strict mode (read, write, exit). The
      Rainyday kernel supports that mode.
    - NOT checks each answer's sizes and bounds. A helper that dies, lies or takes over 3 s is killed; its
      faces fall back, and the next font forks a new one.
    - On the host, 300 corrupted copies of a font, drawn: the helper crashed 6 times (inside
      stb_truetype), NOT carried on, and /proc showed Seccomp: 1. Junk and truncated files are refused
      before stb sees them.
    - The system's own faces (ReactOS/Fonts) are still read in NOT, as before.
  - **Checks:**
    - user/ntfonts.c in rulswtest: Source Sans Pro (from the CD, staged outside Fonts) added privately from
      its file and then from memory. Each time it is found by name, enumerated, described, draws unlike
      Tahoma, and falls back once removed.
    - fontview C:\ReactOS\Fonts\tahoma.ttf (APP mode) shows the font: title, character set, and samples at
      8 to 36 points.
  - **Not done:**
    - Fonts installed into Fonts (fontview's Install) are not loaded at NOT's next start: the system faces
      are still nt_font.c's table.
    - Family names match on ASCII case only; non-ASCII names enumerate as '?'.
    - No synthetic bold or italic for an added face without that style.
    - GetTextFace returns the name asked for, as before (so ntfonts tells faces apart by GetFontData size).
