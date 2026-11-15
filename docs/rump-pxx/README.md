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
work list first (lockstep: no workarounds in Gibux). Until then the
drivers Gibux needs soonest are its own (igb, ACPI's EC).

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
