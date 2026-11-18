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
