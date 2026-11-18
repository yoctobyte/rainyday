---
id: 0020
type: bug
area: proc
prio: 95
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: memfd_create and the xattr calls strlen a user string twice; a racing thread overflows a kernel stack buffer.
---

# 0020 User strings are copied once

Audit C8. `syscall.c:2376` (`memfd_create`: `char full[260]`), `:3598`
(`xattr_name`: `name[256]`). The quick fix is a bounded copy into the
kernel buffer once and only that copy used afterwards
(`strncpy_from_user`-like, even before 0024 makes it fault-safe).

Then look for the pattern everywhere: `grep -n 'strlen((const char \*)'`
and every `uvm_string_ok` whose string is read again after the check (path
lookup, `sethostname`, `prctl(PR_SET_NAME)`, netlink names, mount
options).

Done when: no kernel code reads a user string twice (a list of the call sites checked, in this log), and `user/stringtest.c` races a NUL toggle against memfd_create and setxattr for a few seconds with no crash; gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
- 2026-11-18: open -> working. claimed by rainyday
- 2026-11-18: fixed: uvm_strncpy (mm/vma.c) copies a user string reading each byte once; user_string(va, max, slot) copies into the thread's own buffers (4 slots, made on first use, freed with the thread). Every user_path site in syscall.c (21), mount.c's ustr (11: mount, umount, pivot_root, fsopen, fsconfig...), memfd_create and xattr names copy once and use only the copy; execve's path and copy_strv's second pass are bounded copies. Found on the way (audit C9): copy_strv read argv twice into a heap buffer sized by the first read: heap overflow, reproduced on the old kernel ('panic: kfree: corrupt block header'). Left: the getdents compat path post-processes the user's buffer in place (only the caller's own memory: 0024). user/stringtest.c (quick list): ok on Linux, gcc and pxx at -smp 2/4; panics the old kernel. Units 55/55 at -smp 4, make test/test-sh, Alpine from disk (pxx kernel), both.
- 2026-11-18: working -> done.
