---
id: 0149
type: chore
area: build
prio: 45
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: One ReactOS commit for all of NOT's userland instead of two (56ca095 core, 0db2415 shell): no current x64 system32 to match exists upstream; options for the owner
---

# 0149 NOT's userland on one ReactOS commit

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Found 2026-12-13: iso.reactos.org's x64 live CDs (the only x64 kind is msvc-win-dbg) all hold one ISO, built 2026-04-29 at 56ca095: the file named g0db2415 (dev-1354) is byte-identical to ours (SHA-256 b9774ab7...), and the newest, dev-1444-g5f2bf27, has the same date and size and its ntoskrnl says 56ca095; none has 0db2415's own kbdit142.dll. The x64 builder has not changed its output since April; x86 builds are current. So the tests' system32 cannot move to 0db2415 or later by download. Options: (A) build the whole system32 ourselves with clang-cl from one commit (ninja's livecd/bootcd targets; we build ~20 DLLs that way today): one commit, nothing prebuilt, but a long build at -j2 and every test then on all-new binaries; the clean end state. (B) everything at 56ca095: port 0db2415's Vista shell code (0012, 0019's shell items) back: ReactOS rewriting, which the owner ruled out. (C) keep the two trees until ReactOS's x64 builder is current again; not/upstream.conf already pins both. Recommended: C now, A as its own project when wanted. Owner's call (morning list).
- 2026-12-13: open -> blocked.
