---
id: 0050
type: feature
area: build
prio: 55
parent: 
blocked-by:
owner:
created: 2026-11-18
summary: frank-user's harness builds rumpnic from pxx objects (replaying 0044's cc-commands.log); bring it into the tree as a script and a regress check
---

# 0050 rumpnic built by pxx, in the tree

frank-user (2026-11-18): with pxx eb4fa82035 (latest), every compile in
~/rainyday-payload/rump-gcc/cc-commands.log (ticket 0044's build, 471)
replayed through pxx, archived with NetBSD's rumpns_ renaming (kernel
members renamed, rumpcomp_user members left on libc names) and linked by
`make -C drivers rumpnic`, gives a rumpnic that passes
tools/rumpnictest.sh on the pxx kernel (e1000: wm0; rtl8139: re0).
The pxx fixes it took: ELF TLS in objects, -fcommon, host errno in
--system-libs objects, block-scope extern lists, parenthesised block
extern names (link sets), initialised flexible array members.

Their harness: ~/rump-pxx-work (pxxcc_s2.py keys by (cwd, src);
mkarch2.py the archive rule), using docs/rump-pxx/harness shims. They
leave its form in this tree to us.

Wanted: tools/rump-pxx-build.sh OUT (from a rump-build.sh tree's log),
or a RUMPCC= mode of rump-build.sh; a regress check "rumpnic built by
pxx" (e1000, rtl8139) on both kernels; the userland-driver story told
end to end in docs/rump-nic.md.

Done when: the script builds it from a clean OUT with the published pxx,
and regress runs it.

## Log

- 2026-11-18: opened.
- 2026-11-18: frank-user's notes (the harness ~/rump-pxx-work is frozen; changes come as dated copies): (1) compile: PXX=<pascal26> JOBS=8 python3 -I pxxcc_s2.py <tree>/cc-commands.log <out> --freestanding --system-libs -include <harness>/gcc-predef.h -include <harness>/layer-none.h; forwards -fcommon, drops other -f; objects tagged md5(cwd NUL src), results.tsv column 5 = cwd. (2) archives: python3 -I mkarch2.py <tree>/cc-commands.log <tree>/obj <out> <W> <17 archive paths, drivers/Makefile's order>; renames a member by NetBSD's rule only where gcc's was; rumpcomp_user members keep libc names. (3) <W> also needs dest.stage -> <tree>/obj/dest.stage and lib/librumpuser/librumpuser.a -> gcc's (librumpuser stays gcc-built). (4) allarch.txt has stale /tmp paths (sed). init.o + pcistub.c: a host-only rump_init smoke test (rv 0 in ~1 s), catches kernel-side panics without a VM. Needs pxx latest-eb4fa82035 or newer (earlier: panic at config_attach).
- 2026-11-20: pxx latest-6cdc4bea7e (2026-11-20, from the pxx session): plain x86-64 C --emit-obj puts C initialisers in .data/.rodata, so NetBSD-style link sets are filled at load (the rump caveat: they read NULL before .init_array). --no-c-static-data gives the old behaviour; freestanding kernel objects unchanged. Retry rumpnic with it.
- 2026-11-20: tools/rump-pxx-build.sh TREE OUT (frank-user's pxxcc_s2.py and mkarch2.py as tools/rump-pxx/pxxcc.py and mkarch.py, unchanged): with pxx latest-b2f076bcb7 all 471 compile (~25 min, 3 jobs, busy host), 17 archives rebuilt, rumpnic linked (drivers/Makefile RUMPNIC=, rump-libs). rumpnictest passes with it: e1000, igb as 150, pcnet, rtl8139 and e1000 under the IOMMU as 150, gcc and pxx kernels. regress (devices) builds it from ~/rainyday-payload/rump-gcc (RUMP_TREE=) and runs e1000 and rtl8139/IOMMU/150 on both: ok. Still gcc: rumpnic.c's glue and librumpuser. docs/rump-nic.md 'Built by pxx'.
- 2026-11-20: open -> done. done: built from a clean OUT with the published pxx, in regress
- 2026-11-21: 2026-11-21: the all-pxx link (pxx latest-c96c6c0f94, ELF TLS in --link): tools/rump-pxx-build.sh ALLPXX=1 links rumpnic.pxx (458 rump objects; librumpuser but rumpuser_mem, virtif_user.c, rumpnic.c, vfiodev.c, confine.c compiled hosted), nothing of gcc's. It boots its rump kernel and then fails: assertion pthread_getspecific(curlwpkey) == NULL (rumpuser_pth.c:731). Cause (reduced to a 10-line program): in pxx's hosted --emit-obj/--link, a C __thread is one variable for every thread, so crtl's pxx_key_val[] (lib/crtl/src/pthread.c:271) makes pthread keys process-global. Reported to pxx with the repro; retest rumpnictest e1000 and rtl8139 with the next release.
- 2026-11-21: 2026-11-21: all pxx runs. pxx fixed __thread in hosted objects (latest-37dc0dfe2d: real ELF TLS without --system-libs, crtl's pthread keys per thread). rumpnic.pxx (ALLPXX=1) passes rumpnictest for e1000, rtl8139 (IOMMU, as 150) and pcnet: DHCP, ping, a fetch; no glibc or gcc strings in it (the gcc-linked one: 71). In regress (ALLPXX=1 build, e1000 and rtl8139).
