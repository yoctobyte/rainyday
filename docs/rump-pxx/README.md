# Trial: NetBSD's rump kernel through pxx (2026-11-15)

Fact-finding for the real-hardware drivers (ticket 0011's "rest of USB",
NICs): can pxx, at commit 4225bfacc1, build NetBSD-current's rump kernel
with USB, xHCI, umass and if_wm? gcc 15.2 is the reference. Nothing was
ported; the NetBSD tree (6e3f6e42f352, sparse clone) and the build lived
in a scratch directory. `repros/` holds the minimal C cases (`run.sh`
compiles each with gcc and pxx; `RESULTS.txt` is its output at
4225bfacc1). gcc accepts every one.

## Result

**No.** 126 of 485 compiles succeed under pxx; nothing links with pxx
alone; `rump_init()` never ran on pxx code. None of the target drivers
compiles (xhci, xhci_pci, usb, uhub, umass, sd, if_wm, mii). The gcc
reference build works: 485 compiles (468 C, 17 `.S`), and a test program
boots the rump kernel ("NetBSD 11.99.11 (RUMP-ROAST)") and attaches
`xhci0` to a stubbed PCI bus; 11.8 MB.

So rump stays the plan for the rest of USB and the NICs, and is a pxx
work list first (lockstep: no workarounds in Rainyday). Until then the
drivers Rainyday needs soonest are its own (igb, ACPI's EC).

## Progress by pass

| pass | added | compiled |
|---|---|---|
| A | raw flags, translated (`pxxcc.py`) | 7/485 (`#error __PTRDIFF_TYPE__`) |
| B | gcc's 397 predefined macros | 7 (`_Pragma`) |
| F | `--freestanding`, va_list, prototypes, builtin stubs | **126/485** |
| G | asm templates patched (analysis only) | 150/456 |
| deep | every asm template blanked (analysis only) | 180/456 |

## Compiler gaps, by files blocked

"First": files where it is the first error; "exposed": kernel files (of
456) whose preprocessed text has the construct.

| # | gap | first | exposed | repro |
|---|---|---|---|---|
| 1 | gcc's predefined macros (`__SIZE_TYPE__`, `__PTRDIFF_TYPE__`, `__WCHAR_TYPE__`, `__INT*_TYPE__`, `__ELF__`; `__GNUC__` is 2.7) | 453 | 456 | g01 |
| 2 | the `_Pragma` operator | 441-453 | ~456 | g02 |
| 3 | asm in unused static inline functions is still assembled; the assembler lacks invpcid, `%dr0-7`, fnstcw, rep, `.pushsection` | 168+169 | 206 | g20, g14c |
| 4 | constraint alternatives (`"=qQ"`) | 62 | 280 | g14a |
| 5 | `"=m"`/`"+m"` outputs; `N`, `A`, `=@cc`, `%k`, named operands, `asm goto` | behind 3 | 206 | g14b, g14c |
| 6 | pointer casts in static initialisers under `--freestanding` (NULL, `(void *)&sym`, link-set entries) | 50 | 115 | g19 |
| 7 | `__typeof__` of a pointer, struct or function | 113 | 399 | g05 |
| 8 | a parenthesised function typedef as a member type | 27 | 278 | g07 |
| 9 | `typedef struct {..} const T;` | ~16 | 52 | g06 |
| 10 | `__builtin_offsetof` (also `a.b`, `b[2]`) | 16 | 328 | g12 |
| 11 | `__builtin_va_list` as a type; variadic definitions under `-nostdinc` | 7 | 453 uses | g09, g22 |
| 12 | `typedef int A, B;`: B is not a type | 11 | 17 | g23 |
| 13 | crtl header synthesis ignores `-nostdinc`/`--freestanding` | 141 | most | g03 |
| 14 | `__typeof_unqual__` | 131 | 399 | g04 |
| 15 | `__builtin_memcpy`/`memset`/`strlen` need a prototype | 3 | 453 | g10 |
| 16 | `__builtin_ffs` needs crtl | 33 | - | g11 |
| 17 | builtins: return/frame_address, prefetch, unreachable, isnan, types_compatible_p; `__builtin_constant_p` in a constant expression | 2-3 each | up to 453 | g13, g24 |
| 18 | multi-declarators (`extern pf_t a, b;`, function pointers, const pointers) | 2 | few | g08, g18 |
| 19 | `__asm__(".hidden x")` inside a function | 3 | 7 | g21 |
| 20 | `extern const char s[]; const char s[] = "..";` under `--freestanding` | 3 | - | g25 |
| 21 | member lookup (`p_list` in `struct proc`) | 11 | - | (not reduced) |
| 22 | case ranges, `__int128`, `__label__` | 0-1 | 1 | g15-g17 |

## Silent gaps: accepted, and the object is wrong

These matter most: they pass compilation and fail at link or run time.

| # | gap | repro |
|---|---|---|
| S1 | `section` attribute ignored, no `__start_`/`__stop_` symbols: link sets do not exist | s01 |
| S2 | constructors/destructors dropped in `--emit-obj` (no `.init_array`): rump finds no components | s02 |
| S3 | file-scope `asm()` ignored: `__strong_alias`/`__weak_alias` vanish | s03 |
| S4 | asm labels (`__asm("bar")`) ignored | s04 |
| S5 | `weak` ignored | s05 |
| S6 | `mode(__DI__)` gives size 4 (gcc 8) | s06 |
| S7 | a cast to a union compiles and faults at run time | s07 |
| S8 | `__thread` in `--emit-obj` becomes one shared global (rump's curlwp) | s08 |
| S9 | visibility hidden ignored | s09 |
| S10 | `extern T *const a, *const b;`: b is *defined* (4 bytes of .bss) | s10 |
| S11 | a function declared through a function typedef (`d_open_t yopen;`) becomes a 4-byte object | s11 |

## Tool gaps

- No assembler for `.S` files (17, including `atomic.S`, no C fallback).
- No nm, objcopy (`-x`, `--redefine-syms`: rump's `rumpns_` renaming),
  ar, lorder, tsort in the pxx path (host binutils work on pxx objects).
- `pxx --link` takes no archives or foreign objects.
- No gcc-style CLI (`-c`, `-o`, `-imacros`, `-D X`, `-std=`, `-f`/`-m`).
- Each object carries its own runtime copy (~14 KB; 1.4 KB freestanding).
- crtl lacks `pthread_rwlock_t`, `clockid_t`, `posix_memalign`,
  `socketpair`, `arc4random_buf` (librumpuser).

## Rump bit-rot gcc hits too (for the record)

`rumpuser_dl.c` and `<sys/evcnt.h>`; `MKPIC=no`; gcc 15's
unterminated-string-initialization (`NOGCCERROR=yes`); `BUS_ADDR_HI32`
missing from rump's `sys/bus.h` (the only edit to NetBSD's tree, 6
lines); `rumpcomp_userfeatures_pci.h`; `bus_dmatag_subregion` (stubbed);
libnofifovfs needed for `fifo_vnodeop_p`.

## gcc reference

`buildrump.sh -s netbsd -T tools -j3 tools`, then
`brrumpmake -j3 -f Makefile.mine obj dependall`. Kernel flags (the whole
xhci.c line: `xhci-gcc-cmd.txt`): `-O2 -ffreestanding -fno-strict-aliasing
-ftrivial-auto-var-init=pattern -mno-red-zone -mno-sse -msoft-float
-std=gnu11 -nostdinc -DRUMP_USE_CTOR -DRUMP_CURLWP=RUMP_CURLWP___THREAD
-imacros opt_rumpkernel.h -D_RUMPKERNEL -c`; then `objcopy -x`, the
`rumpns_` renaming (`nm -go` and `objcopy --redefine-syms`), `ar`.

## Suggested order for pxx

1. Predefined macros, `_Pragma` (1, 2).
2. Inline asm (3-5).
3. Pointer casts in static initialisers (6).
4. typeof, `__typeof_unqual__`, `__builtin_offsetof` (7, 10, 14).
5. Declarators (8, 9, 12, 18; S10, S11).
6. Freestanding builtins, no header synthesis under `-nostdinc` (11, 13, 15, 16).
7. Correct objects (S1-S9).
8. Tools: a `.S` assembler, nm/objcopy/ar equivalents, a linker that
   takes archives and makes `__start_`/`__stop_`.

## Re-measured (2026-11-18, pxx 6ee4a858b8)

Pass F, rebuilt, with the same tree (6e3f6e42f), gcc 15.2 reference, flags
(`--emit-obj --freestanding --system-libs`, gcc's 397 predefined macros
by `-include`) and 25-line shim layer. The compile list came out at **488**
(470 C, 18 `.S`) instead of 485 (468, 17); the gcc build was redone from
the trial's recorded steps.

| pass | shims | compiled |
|---|---|---|
| F | the trial's layer | **233/488** (was 126/485) |
| N | none: `_Pragma`, `__typeof_unqual__`, `__builtin_va_list`, `__builtin_mem*`, return/frame_address, prefetch, unreachable are native now | 233/488, the same files |
| G | analysis only: ten instructions blanked in `cpufunc.h` | 392/488 |

gcc's predefined macros are still needed (`__GNUC__` is below 4 in pxx).
At G every target driver but one compiles: xhci, xhci_pci, ehci, usbdi,
uhub, umass, sd, if_wm, mii, mii_physubr. usb.c does not (g29).

First error, pass F: 204 files stop at one inline-asm instruction
(`fnclex`, g26), 18 are `.S`, 33 are the rest of the table below.
First error, pass G (78 files):

| # | gap | first | repro |
|---|---|---|---|
| 1 | x87 and system instructions in `cpufunc.h`'s static inlines (used or not): fnclex, fnstcw, fnstsw, fldcw, fnsave, frstor, fwait, clts, wbinvd, invd | 204 (F) | g26 |
| 2 | "expected ')'" at a call: through a member typed by a parenthesised function typedef (`if_llatbl.h` `llt->llt_lookup(...)`, 26), through `(*(ops[off]))(v)` (`VOCALL`, 1) | 27 | g27, g34 |
| 3 | member lookup on large kernel structs (`p_list` in `struct proc`, `_sysctl_parent` in `struct sysctlnode`, `if_extflags`, `sc_lock`, `pe_pending`, `v_un`, `kte_list`, `tqe_next`); not reproduced outside the files | 19 | (not reduced) |
| 4 | static initialisers under `--freestanding`: `__builtin_offsetof` (kind 39) 9, `__BIT(0) \| __BIT(1)` (kind 5) 5, `__typeof__(fn) *p = &f` and domain structs (kind 35) 5, `pci_quirks` (kind 67) 2 | 21 | g28, g29, g30 |
| 5 | librumpuser (hosted): crtl lacks `pthread_rwlock_t`, `clockid_t`, `posix_memalign`, `arc4random_buf`; `assert` under `--freestanding` (`__pxx_assert_fail`); `sys/evcnt.h` (bit-rot gcc hits too) | 7 | - |
| 6 | `sizeof(T [n - 1])` with a run-time `n` folded as a constant | 1 | g31 |
| 7 | `__builtin_constant_p(x) ? .. : fn(x)` as an array size | 1 | g32 |
| 8 | GNU named variadic macro (`args...`, `##args`) with no arguments | 1 | g33 |
| 9 | `expected ':'` in `ieee80211_crypto.h` (`cip->ic_demic(...)` in `?:`) | 1 | (not reduced) |

`repros/RESULTS-6ee4a858b8.txt`: g01-g25 now compile except g16
(`__int128`). The s* cases compile, but whether their objects are right
was not re-checked. Nothing was linked.

## Re-measured (2026-11-18, pxx 066259624a)

Pass F again, with the same tree, flags, shims and list as above
(`harness/`; 35 min at `JOBS=3`).

| pass | compiled |
|---|---|
| F | **436/488** (233 at 6ee4a858b8; G, with `cpufunc.h` blanked, was 392) |

The C side is 436 of 470; the 18 `.S` files remain (no assembler). The
`cpufunc.h` instructions (old row 1) all assemble now, so pass G
(blanking them) is no longer needed and was not rerun. Pass N was not
rerun either: at 6ee4a858b8 it matched F file for file. Every target
driver compiles: xhci, xhci_pci, ehci, usb, usbdi, uhub, umass, sd,
if_wm, mii, mii_physubr.

First error, pass F (34 C files):

| # | gap | first | repro |
|---|---|---|---|
| 1 | large translation units: past roughly 2030 struct/union tags (named, anonymous or forward; syscallargs.h alone brings thousands of anonymous ones), later structs go wrong. You see "no member named" (`p_list` 6, `_sysctl_parent` 6, `v_un`, `kte_list`), "taken from an INCOMPLETE type" (`if_extflags` 2, `sc_lock`), "stray token" (`tqe_next`, vfs_mount.c), or "expected ':'" in `ieee80211_crypto.h` (if_43.c, the old row 9). The failing files have about 4400-4900 tags; the passing ones checked (usb.c, xhci.c, if_wm.c) have 500-1100 | 19 | g35, g38 |
| 2 | static initialisers under `--freestanding`: `&arr[__arraycount(arr)]` in `struct domain` (kind 35) 7; `(const void *)(const uint8_t[]){...}` (kind 39) 1 | 8 | g36, g37 |
| 3 | librumpuser (hosted): crtl lacks `pthread_rwlock_t`, `clockid_t`, `posix_memalign`; `pthread_create` maps to the internal `__pxx_crtl_pthread_create` (2); `sys/evcnt.h` | 6 | - |
| 4 | a struct named by pointer in a block, then defined in the same block, stays incomplete (kern_module.c `pend_stack`) | 1 | g39 |

Row 1 is the old row 3 (member lookup on big structs) plus the old row 9,
and it has a cause now: a count, not a construct. g35 shows it in 15
lines: 2100 forward declarations, then `cip->n > 0 ? cip->fn(1) : 1`
gives "expected ':'". With 100 declarations, or without `?:`, it compiles.
A short prefix does not trigger the `p_list` form, so g38 is
uvm_swapstub.c preprocessed and reduced by cvise to 4800 lines; it still
holds about 1900 struct/union bodies. Of the old row 3, `pe_pending`
was a different bug (row 4).

`repros/RESULTS-066259624a.txt`: g01-g34 and s01-s12 all compile; g35-g39
fail as described.

## Re-measured (2026-11-18, pxx 4f9d6eab29)

Pass H. No frozen `latest` had this commit yet, so pxx was built from
`git archive 4f9d6eab29` at its self-host fixedpoint. Pass H changes three
things from pass F:

- C files use `layer-none.h`. `layer.h` includes crtl's `stdarg.h` and then
  `#undef`s `va_start` and the rest, which broke `rumpuser.c`.
  `harness/pass.sh` now defaults to `layer-none.h`.
- `.S` files are assembled, not skipped. They go through pxx's GNU-as front
  end with only the file's own `-I`/`-D`/`-U`, and without the `-include`
  shims: those are C declarations, and gcc's build doesn't feed them to
  the assembler either. See `harness/pxxcc.py`.
- The tree: `gccbuild/tools/compat/include/sys/evcnt.h` and `sys/stdint.h`
  had gone missing, most likely to the /tmp sweep. buildrump itself only
  copies `queue.h` there; these two had been added by hand for
  `rumpuser_dl.c`, and gcc's `.d` file records them. `evcnt.h` is
  NetBSD's own. `compat/include` comes first on every command line, so
  `sys/stdint.h` (`harness/compat-sys-stdint.h`) chooses: the host's
  `<stdint.h>` for hosted librumpuser (`-DLIBRUMPUSER`), and NetBSD's own
  for everything else. gcc compiles `rumpuser_dl.c` and `subr_evcnt.c`
  with it.

| pass | compiled |
|---|---|
| H | **487/488**: C 469/470, `.S` 18/18 (pass F at 066259624a: 436) |

The 18 `.S` files are NetBSD's x86-64 string routines, the atomics, byte
swaps, ffs, and libkern's random/scanc/skpc. They all produce x86-64 ELF
objects. frank-user linked them into a gcc harness, and they agree with
glibc on 20,000 random cases each.

The one file left:

| # | gap | files | repro |
|---|---|---|---|
| 1 | librumpuser (hosted): crtl's `<dlfcn.h>`, which pxx uses under `--system-libs`, has no `dlinfo()` and no `RTLD_DI_LINKMAP`. glibc declares both under `_GNU_SOURCE`, which `rumpuser_port.h` defines. The host's `<link.h>` and `struct link_map` work. | 1 (`rumpuser_dl.c`) | g40 |

`repros/RUN-4f9d6eab29.txt`: g01–g39 and s01–s12 all compile; g40 fails as
described. `repros/RESULTS-4f9d6eab29.txt` holds the pass.
