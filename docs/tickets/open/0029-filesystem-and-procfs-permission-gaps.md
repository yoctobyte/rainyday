---
id: 0029
type: bug
area: fs
prio: 70
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: readlink /proc/self/cwd leaks kernel stack; a process plants files in its /proc dir for the next pid; symlink lookup hangs the system; setgid dirs, protected links, faccessat, chdir.
---

# 0029 Filesystem and procfs permission gaps

Audit H12, Medium procfs planting, symlink limit, setgid directories;
Low protected links, `faccessat`, `utimensat`, `chdir`, procfs link pool.

- `fs_path` always terminates; the procfs link generators return its
  error (`fs/ramfs.c:659`, `fs/procfs.c:471`, `syscall.c:2607`).
- procfs: no chmod/create/unlink/rename inside it; a reused pid gets a
  clean directory (`fs/procfs.c:1036`); fd/ns link inodes allocated and
  referenced, not a pool of 16.
- `walk` (`fs/ramfs.c:205`): one counter of links followed per lookup,
  40 at most (ELOOP).
- `cred_new_inode` (`cred.c:159`): S_ISGID dropped for non-members.
- `protected_hardlinks` and `protected_symlinks` (Linux's defaults: on).
- `faccessat` without `AT_EACCESS` uses the real ids' capabilities;
  `utimensat` honours `AT_SYMLINK_NOFOLLOW`; `chdir` checks search
  permission.

Done when: `user/fsperm.c`: each case as a user; `readlink` of a long cwd gives ENAMETOOLONG or the path, never junk; 40 links deep and 40 wide is ELOOP fast; Linux, gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
