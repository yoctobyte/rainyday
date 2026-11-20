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
- 2026-11-19: Part 1: fd_get/fd_get_raw hold the file until the syscall returns (fd_release_held in syscall_dispatch and do_exit; fd_peek for poll/select/epoll scans; file_put without close's POSIX-lock drop). Device and FIFO files hold their inode (f->held; FIFO held before fifo_open sleeps). Unix sendto re-finds its destination by serial after a sleep. uvm_fault holds the inode across fs_page and redoes the fault if the region changed. kmalloc.poison=1 (units default): freed blocks filled, checked on reuse. user/closetest: the HEAD kernel fails it (wrong data, kernel page fault); fixed: 61/61 units with poisoning, closetest 60 s on gcc and pxx.
- 2026-11-19: Audit of every sleep (2026-11-19): a user access can sleep too (a cold file-backed page), so a pointer kept across a copy is kept across a sleep. Confirmed, to fix: do_wait rusage copy before proc_free (sibling reaps twice); vfork parent pointer left after a signal; ptrace SETREGS/SETFPREGS/REGSET/SETSIGINFO copy into a reaped tracee's kstack; uvm_access restores v->prot through a freed vma, uses t->mm after exit; procvm/procfs mem loops keep q across copies; semtimedop reads ops from user memory twice and after a sleep; semctl GETALL/SETALL; IPC_SET (shm, sem, msg) writes a reused slot; msgrcv frees m twice; msgsnd queues to a removed queue; inotify, unix msg_recv, dgram_recv, tun_read copy out while holding a queue entry; unix stream_send copies into a freed peer ring; tcp_send room stale after the copy (sbuf overflow); epoll_ready walks a freed item; epoll_ctl reads ev after the lookup; F_SETLKW installs a lock after its fd closed; nbd DISCONNECT uses n->f after clear_sock. Plausible: loop LOOP_CLR_FD under loop_rw, uinput SETUP/ABS_SETUP against DESTROY, two concurrent tcp/unix stream readers. epoll items match files by address (a reused file revives an item): a serial wanted.
- 2026-11-19: Part 2, the audit's confirmed list: wait4/waitid fill rusage in the kernel, copy out after the reap; a vfork parent woken by a signal clears the child's pointer to it; ptrace copies the tracer's data in before looking the tracee up and makes its answers in kernel buffers; uvm_access takes the caller's mm (mm_hold) and stops if the process's is no longer it, and faults with a flag instead of changing v->prot; procvm and /proc/pid/mem hold the mm across their copies; semtimedop, semctl, shmctl, msgctl, msgsnd, msgrcv work on kernel copies (copied in before, out after); inotify, unix and udp receive and tun read take the entry off the queue before the copy (a peek copies it); unix stream and tcp send copy into the kernel first and look at the room again; unix datagram send copies before choosing the destination and re-finds it; epoll_ctl copies the event in first, epoll_wait collects into a kernel buffer; fcntl copies the flock once, and a lock taken while its fd was closed goes; nbd DISCONNECT looks again after its waits. Also found by kmalloc.poison: an mqueue's count pointer into a freed IPC namespace. Not reproduced in the units (their files are in RAM: no fault sleeps); covered by review and the poisoned suite. Left: the plausible ones (loop CLR_FD under I/O, uinput SETUP against DESTROY, two concurrent stream readers) and epoll items matched by file address; to 0024 the general copy-in rule.
- 2026-11-20: Part 3, the leftovers (branch fix-misc): epoll entries go with their file's last close (struct file counts its entries, file_put calls epoll_forget; epolls that watched anything are on a list), so a new file at a freed one's address is never taken for an old entry; closetest's epoll round shows it (old kernel: the old entry reports and EPOLL_CTL_ADD of the new file is EEXIST; now ok on Linux, gcc, pxx). Loop: loop_rw counts its I/O in the file (busy); unbind marks the device clearing, syncs, refuses new I/O, waits for busy to reach 0, and only then closes the file; a second LOOP_CLR_FD, SET_STATUS64 or autoclear meanwhile is EBUSY or waits; closetest's loop round reads under LOOP_CLR_FD (units' files are in RAM, so no read sleeps there: the old kernel passes it too; by review). uinput SETUP/ABS_SETUP against DESTROY: not a bug once u->dev is never 0 (0031): they re-check created and re-read u->dev after the copy, and u lives with the held file. Two concurrent unix or tcp stream readers: not a bug since 0024 stage 2 (data goes to a kernel buffer: nothing sleeps between the emptiness check and taking the bytes, and the ring/tcb live as long as the held socket). Nothing known left from the audit of sleeps.
- 2026-11-20: open -> done. merged to main 2026-11-20; pre-commit set green on gcc and pxx; leftovers in 0059
