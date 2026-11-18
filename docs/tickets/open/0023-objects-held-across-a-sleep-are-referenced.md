---
id: 0023
type: bug
area: proc
prio: 85
parent: 0015
blocked-by:
owner:
created: 2026-11-18
summary: fd_get takes no reference: close() from another thread frees the file, pipe or socket under a sleeping read; FIFOs don't hold their inode; uvm_fault keeps a vma across disk I/O.
---

# 0023 Objects held across a sleep are referenced

Audit C2, H6, H7, the unix datagram `sendto` case. Root cause 2.

- `fd_get` (`syscall.c:90`) returns a referenced file; every syscall puts
  it on the way out (`fd_put`). `close` then only drops the table's
  reference. The same for `pidfd_getfd`, `sendfile`, `splice`, epoll's
  watched files.
- Sockets: `net/unix.c:469` (`to` kept across `sleep_on`), `tun_read`,
  tcp `connect`/`accept`: the socket lives while a syscall is in it.
- `fifo_open` and `file_open_dev` take `inode_hold` (`fs/pipe.c:214`,
  `fs/file.c`), dropped on close.
- `uvm_fault` (`mm/uvm.c:60`) looks the region up again after `fs_page`
  and retries if it changed.
- Audit the rest: every `sleep_on`/`wait_*` caller, for pointers held
  across it.

Done when: `user/closetest.c`: threads closing fds that others are blocked in (pipe, unix stream and datagram, tcp, tun, FIFO unlinked while open) for a minute, with the kernel's kmalloc poisoning on (fill freed blocks), no crash and no wrong data; gcc and pxx.

## Log

- 2026-11-18: opened from the first security audit (docs/security-audit-2026-11-18.md).
