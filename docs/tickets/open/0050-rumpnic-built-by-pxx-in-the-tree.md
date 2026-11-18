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
