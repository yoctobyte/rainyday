# The rump-pxx harness (pass F/N/G of ../README.md)

Kept here because the work directory lives in a scratchpad. R is the work
directory:
- `netbsd/`: a copy of NetBSD's tree with `sparse.txt`'s sparse checkout,
  plus the README's 6-line `BUS_ADDR_HI32` edit in rump's `sys/bus.h`;
- `buildrump.sh/`;
- `gccbuild/`;
- `scripts/` (these files);
- `shim/` (`gcc-predef.h`, `layer.h`, `layer-none.h`).

1. `tools.sh tools`: buildrump's tools.
2. `mk.sh MAKEFILE TARGET LOG`: the gcc reference build.
3. Its compile lines become `gccbuild/cc-commands.log`. The recorded one
   is `cc-commands.log.gz`, with its paths under the original work
   directory: rewrite them with sed to $R.
4. `pass.sh F` (the trial's shims), `pass.sh N "$R/shim/layer-none.h"` (no
   shims), `PXXEXTRA=... pass.sh G`. Each prints the counts and the first
   errors grouped. pxx is ~/pxx-frozen/latest unless pxxcc.py is told
   otherwise.
