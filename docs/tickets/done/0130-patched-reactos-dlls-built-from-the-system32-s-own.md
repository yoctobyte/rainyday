---
id: 0130
type: chore
area: proc
prio: 55
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: core patched DLLs from 56ca095 (the system32's commit, read from ntoskrnl, build stops on a mismatch); shell set from 0db2415; import check
---

# 0130 Patched ReactOS DLLs built from the system32's own commit (56ca095), pinned

0129's follow-up (poke, 12-12): the patched DLLs other than ntdll were still built from 0db2415, over a
system32 that is 56ca095. A version gap like 0129's makes quiet, odd bugs.

Two groups, since everything from 56ca095 is not possible: shell32 has 9.6k lines of NT6 shell work after
56ca095 (IShellItem, SHCreateItemFromParsingName, IFileDialog), and shcore came after it. Rebuilding that would
mean rebuilding 0db2415.
- core, from the system32's commit: ntdll, kernel32, user32, ws2_32, iphlpapi, winmm, comctl32, uxtheme, dwmapi;
  ftp, taskmgr, msconfig. These share private ABIs with the system32's DLLs (ntdll, kernel32, csrss, win32k,
  gdi32), which is where a gap hurts.
- shell set, from 0db2415 (ROS_SHELL_COMMIT): shell32, comdlg32, shlwapi, shcore, kernelbase_ros. They reach the
  rest by public exports only; tools/ros-imports-check.py proves every import of OUT resolves in the mix.

ros-build.sh reads the commit from ROS_SYSTEM32's ntoskrnl and stops when ROS_COMMIT differs.
not/reactos/56ca095/ holds the versions of patches that needed porting: 0007 (fuzz), 0008 (spec by name, plus
Windows 7's processor-group calls, which 56ca095 lacks) and 0014 (CMake). It also holds 0023, which supplies what
0008's exports need and 56ca095 does not have: kernel32_vista's thread pool and GetSystemDefaultLocaleName, the
DEP calls, and SetSearchPathMode (checked and kept, not yet followed by SearchPath).
Checked: the export lists of the new core DLLs against the 0db2415 builds (nothing lost); the import check
(PASS on the mix; a negative test, shell32 alone over the ISO, names the 4 missing kernel32 calls).

Done when: ros-build pinned, the suite and apps-check pass on its output, installed as ros-patched.

## Log

- 2026-12-12: opened.
- 2026-12-12: open -> done. ros-build pinned to the system32's commit; suite PASS and apps-check PASS on its output; installed as /scratch/rainyday/ros-patched
