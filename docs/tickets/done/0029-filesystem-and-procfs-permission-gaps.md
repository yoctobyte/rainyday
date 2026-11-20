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
- 2026-11-20: fixed in branch fix-fsp: fs_path writes from the end back, always terminated, no 64-name limit (-ERANGE); /proc/<pid>/cwd gives ENAMETOOLONG, readlinkat and walk take generated link text up to PATH_MAX (kmalloc'd); getcwd ENAMETOOLONG past PATH_MAX. walk is iterative over links: 40 followed per lookup in all (ELOOP), 8 nested (a link before the end of its path; Linux nests 40, kept at 8 for the stack), link text copied (no pointer into a link across a disk read). procfs_locked(): no create/unlink/rmdir/link/rename/chmod/chown in /proc for any process (root too); remove_entries clears whatever /proc/<pid> holds, add_entries cleans a leftover; fd/ns links kzalloc'd and kept as named children of fd/ and ns/ until the process goes, a held one (O_PATH) then reads ENOENT and is freed on close. cred_new_inode strips S_ISGID (with g+x) for a non-member without CAP_FSETID in a set-gid dir. protected_hardlinks/protected_symlinks on, /proc/sys/fs knobs (0/1). faccessat without AT_EACCESS: real root's permitted caps or none (unless NO_SETUID_FIXUP); faccessat2 AT_SYMLINK_NOFOLLOW. utimensat takes flags (NOFOLLOW, EMPTY_PATH; others EINVAL). chdir and fchdir check search permission. Test user/fsperm.c (quick list): ok on Linux (user parts), gcc, pxx; the old kernel fails cwdlink (junk), loops, proc, setgid, hardlink, symlink, access, utimens, chdir. Left: protected_fifos/regular not done; Linux nests links 40 deep, here 8.
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059
