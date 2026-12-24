---
id: 0202
type: bug
area: arch
prio: 1
parent: 0200
blocked-by:
owner:
created: 2026-12-24
summary: NOT delegates set_thread_area for a new 32-bit thread; the kernel answers ENOSYS because arch_dispatch decodes tf, not the delegated nr and args
---

# 0202 delegated set_thread_area and arch_prctl get ENOSYS: arch_dispatch reads the trapframe's call, not the delegated one

NOT delegates Linux calls to a client thread: RULSW_LINUX, through rulsw.c's forward(), which runs
`syscall_run(tf, w.rep.nr, a[0..5])`, then `dispatch_args(tf, nr, a0..a5)`. dispatch_args' switch uses `nr` and `a0..a5`.
Its fallback is `arch_dispatch(tf)` (kernel/syscall.c ~6748), and every arch's arch_dispatch decodes
`tf_nr(tf)`/`tf_arg(tf, n)`. For a delegated call those are the thread's NT call (its trapframe), not the delegated one.
So a delegated set_thread_area (205), get_thread_area (211) or arch_prctl (158) gets -ENOSYS.

Found by 0200 (32-bit programs). A new 32-bit thread needs its own TLS descriptor, its TEB32 as fs's base.
NOT sets it when the thread starts, by delegating set_thread_area on it (not/nt_thread.c, thread_start).
NOT's log: `thread 263: its 32-bit fs not set (-38)`. The thread keeps its creator's copied descriptor, runs on the
first thread's TEB32, and its exit frees the first thread's activation context stack. The process then crashes in
ExitProcess (nthello32: "thread has the first thread's TEB").

Fix idea: arch_dispatch(tf, nr, a0..a5), or dispatch_args passing its nr/args on. Every arch's arch_dispatch then reads
those instead of tf.

Done when: a delegated set_thread_area on a client thread sets that thread's slot. rulswtest's nthello32 (with
ROS_SYSWOW64) prints "nthello32: thread ok".

## Log

- 2026-12-24: opened.
- 2026-12-24: 12-24: fixed. dispatch_args' fallback is now arch_dispatch_args(tf, nr, a[6]): the call's own number and arguments, not the trapframe's. x86-64 has its own (arch_prctl, set_thread_area, get_thread_area, iopl/ioperm by nr and a[]), and its arch_dispatch(tf) wraps it. The other ports keep theirs through a weak default (arch_dispatch(tf) when nr is tf's), so none of their files changed. 8 units on gcc and pxx, aarch64 builds, check-units ok. nthello32's 'thread ok' still to be seen in rulswtest (rainyday-userspace's setup: ROS_SYSWOW64, clang-cl).
- 2026-12-24: open -> done. checked by rainyday-userspace on d12f1673's kernel: rulswtest PASS, nthello32 prints 'thread ok' and exits 5
