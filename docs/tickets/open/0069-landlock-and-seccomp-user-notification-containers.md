---
id: 0069
type: feature
area: security
prio: 60
parent: 0015
blocked-by:
owner:
created: 2026-11-27
summary: containers kept in their walls: Landlock (a program's own file and network limits) and seccomp's user notification (a supervisor answers a call), as Linux has them
---

# 0069 Landlock and seccomp user notification (containers)

The owner, 2026-11-27: support containers, securely. Two Linux interfaces
missing:

- **Landlock** (landlock_create_ruleset 444, add_rule 445, restrict_self
  446): an unprivileged process limits what it, and all it starts, may do
  to files (by path beneath a directory: read, write, execute, make,
  remove, rename/link across: refer, truncate, ioctl on devices) and to
  TCP ports (bind, connect). Layers stack (each restrict_self adds one, at
  most 16); a layer only takes away. Needs no_new_privs or CAP_SYS_ADMIN.
  ABI version as Linux's (LANDLOCK_CREATE_RULESET_VERSION). Today: ENOSYS,
  quietly (26fc0b8): xz and others carry on unsandboxed.
- **seccomp user notification** (SECCOMP_FILTER_FLAG_NEW_LISTENER,
  SECCOMP_RET_USER_NOTIF, the listener fd's ioctls: NOTIF_RECV, SEND,
  ID_VALID, ADDFD; SECCOMP_USER_NOTIF_FLAG_CONTINUE): the call waits while a
  supervisor (LXD, podman/crun, sandboxes) decides its result. Today:
  NEW_LISTENER refused, USER_NOTIF answers ENOSYS. The rest of seccomp is
  there (filters, every action, TSYNC, LOG; seccomptest).

Each with a test in user/ that runs on Linux first, then both kernels,
in units.

Done when: Linux's own Landlock sample (sandboxer) and a seccomp
supervisor (the kernel's seccomp_unotify example's shape: mkdir answered
by the supervisor) behave on Rainyday as on Linux, gcc and pxx kernels.

## Log

- 2026-11-27: opened (the owner's call: containers, securely).
- 2026-11-27: seccomp user notification done (seccomp.c): NEW_LISTENER gives the listener's descriptor (close-on-exec; one on a path, else EBUSY; with TSYNC only with TSYNC_ESRCH); a USER_NOTIF answer waits on the thread's stack for the supervisor: RECV (zeroed struct asked, as Linux; the pid as the supervisor's namespace numbers it), SEND (an errno, a value, or CONTINUE: the call runs), ID_VALID (both numbers), ADDFD (SETFD at a number, closing what was there, or the lowest; SEND: the descriptor is the answer), SET_FLAGS (SYNC_WAKE_UP accepted). A signal: EINTR (SA_RESTART restarts it); WAIT_KILLABLE_RECV: once received only a kill. The listener closed: every waiting call ENOSYS. Poll: POLLIN a call to receive, POLLOUT one received and unanswered, POLLHUP nobody under the filter. GET_ACTION_AVAIL has USER_NOTIF; the uapi header has the structures and ioctls. user/seccompnotif: passes on Linux (5 of 5) and both kernels; in units (84/84 on gcc).
