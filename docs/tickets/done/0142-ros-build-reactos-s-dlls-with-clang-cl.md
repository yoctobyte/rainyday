---
id: 0142
type: feature
area: build
prio: 70
parent: 
blocked-by:
owner:
created: 2026-12-13
summary: Owner 2026-12-13 (0139): ReactOS's DLLs are built with clang-cl (host LLVM), with tools/ros-clangcl as the wrapper, plus at most one small, marked compatibility patch for what the wrapper can't do. No ReactOS source rewrites. Done when ros-build builds every DLL it builds today with clang-cl, the imports check, the suite, ntinitfault, ntthreadfault, ntmissing, ntgdiprint, ntprint and all 11 apps pass, pseh-check/seh-scopes find no empty scopes, and patch 0035 is dropped.
---

# 0142 ros-build: ReactOS's DLLs with clang-cl

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Done. tools/ros-build.sh builds both trees with clang-cl through tools/ros-clangcl (430 s for the whole set on a warm tree). What it took beyond 0139's experiment, all in the wrapper but one line: msvcrt's MSVC-only MASM sources (cpp_alias, cpp_vtables, __CxxFrameHandler3) and alias.inc's CREATE_ALIAS (oldnames) go through masm2gas.py to LLVM's assembler, whose weak externals search ALIAS as MASM's do (GNU as's search NOLIBRARY, so lld-link left msvcrt's C++ exports and the old POSIX names undefined, and gas's .weakref made none at all); spec2def's generated MASM (stubs, import aliases such as msvcrt's -impsym _swprintf) goes to llvm-ml; the cl shim makes ksamd64.inc's GNU form from the build's own MASM one (no gcc build needed); patch 0008 no longer lists BaseProcessInitPostImport twice at 0x502. tree.patch, the one compatibility patch, gains a single line: comdlg32's Romanian 'at\xE2t' (a Latin-1 byte escape in a UTF-8 file, which llvm-rc refuses) as 'atât'; it is applied file by file, and at 0db2415 two of its parts are upstream already (host-tools, runtmchk), so skipped. Patch 0035 dropped. Checks: ros-imports-check PASS; seh-scopes: no empty or inverted scope in any DLL (kernel32 65 functions 85 scopes, gcc's had 17 empty; ntdll 60, user32 62, comctl32 68, crypt32 93); ntthreadfault, ntinitfault, ntmissing, ntgdiprint, ntprint PASS; suite PASS; apps-check all 11 PASS. seh-scopes now finds an imported __C_specific_handler by its IAT slot and a forwarded one as imported.
- 2026-12-13: open -> done.
