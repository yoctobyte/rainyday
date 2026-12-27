---
id: 0228
type: feature
area: proc
prio: 45
parent: 0200
blocked-by:
owner:
created: 2026-12-27
summary: MinGit (Git for Windows 2.47.1) in both bitnesses: init, add, commit, log
---

# 0228 Git for Windows (MinGit) in 32 and 64 bits

What and why.

Done when: 

## Log

- 2026-12-27: opened.
- 2026-12-27: Three gaps found: (1) NtQuerySecurityObject missing, and (2) ntmarta.dll (advapi32 loads it by name for GetNamedSecurityInfo) not in the VM's system32s: Git's ownership check failed, 'dubious ownership'. Now every object's owner is the token's user, group None, DACL Everyone (ntm3 checks it), and ntmarta is in both closures. (3) NtOpenProcess opened only the caller itself: Git's waitpid for its maintenance child failed; now a process NOT started is opened by its id (ntjob checks it). Jobs 9187 (both PASS, no waitpid error), rulswtest default 6f20 PASS; WOW32 with wow32-ah pending.
- 2026-12-27: rulswtest WOW32 with wow32-ah PASS (67be).
- 2026-12-27: open -> done. MinGit passes in both bitnesses; the suites pass
