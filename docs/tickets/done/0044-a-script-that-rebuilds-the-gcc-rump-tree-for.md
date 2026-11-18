---
id: 0044
type: chore
area: build
prio: 55
parent: 
blocked-by:
owner: rainyday
created: 2026-11-18
summary: The gcc rump build rumpnic links against lived in a swept /tmp; a script rebuilds it into a durable directory with its compile log, so rumpnic and the pxx rump work (frank-user) can rely on it.
---

# 0044 A script that rebuilds the gcc rump tree for rumpnic

docs/rump-nic.md describes the build in prose (NetBSD 6e3f6e42f352,
buildrump.sh 6cccd46, `-fcommon`, our components for re/rge/igc, the
library list); the obj directory itself was in a scratch directory and
is gone. frank-user (pxx's rump linking) needs it, and its compile log
to replay the same sources through pxx (2026-11-18).

`tools/rump-build.sh OUT`: copy the NetBSD tree (`~/rainyday-payload/
netbsd-rump/netbsd` is read-only: another session's), add our components
and the documented edits, build buildrump's tools and the libraries
rumpnic needs with gcc, and record every compiler invocation in
`OUT/cc-commands.log`.

Done when: `tools/rump-build.sh ~/rainyday-payload/rump-gcc` builds from nothing, `make -C drivers RUMP=.../obj rumpnic` links, and tools/rumpnictest.sh passes with it; the path is sent to frank-user.

## Log

- 2026-11-18: opened.
- 2026-11-18: open -> working. given to a background agent of the rainyday session
- 2026-11-18: done (a background agent): tools/rump-build.sh OUT copies SRC (read-only), widens the copy's sparse checkout (build.sh, Makefile.inc, bin/date, usr.bin/what, zstd were missing), adds our re/rge/igc components and the BUS_ADDR_HI32 lines, builds tools then obj/includes/dependall over the 18 directories rumpnic needs, logging every gcc call (cc-commands.log: 471 compiles, every archive member accounted for). -fcommon only for net_stub.c (everywhere breaks emul.c). Built from scratch into ~/rainyday-payload/rump-gcc in 28 min on a busy host; rumpnic links (18.8 MB) and rumpnictest passes with e1000 and rtl8139.
- 2026-11-18: working -> done.
