---
id: 0209
type: feature
area: security
prio: 45
parent: 0015
blocked-by:
owner:
created: 2026-12-24
summary: Firefox's and Chromium's sandboxes on Rainyday without real user namespaces (0070's decision): seccomp and Landlock as complete as they need; if not enough, a sandbox-only namespace that only takes away
---

# 0209 Browser sandboxes without user namespaces: seccomp and Landlock as they need, maybe a sandbox-only namespace

What and why.

Done when: 

Owner's decision (0070, 12-24): no real user namespaces. A user namespace
makes a browser's sandbox stronger and the kernel's attack surface larger,
and most exploits went through the second part. What a browser wants is
only to take things away from itself, which needs no fake root.

Plan:
1. List what Firefox's and Chromium's sandboxes call on Linux without
   unprivileged user namespaces: seccomp-bpf filters (which actions, flags,
   SECCOMP_RET_TRAP/USER_NOTIF, TSYNC), Landlock (ABI version, file and
   network rules), prctl(PR_SET_NO_NEW_PRIVS), the setuid sandbox helper's
   needs (Chromium), and what each does when a call is refused.
2. Check each against Rainyday's seccomp and Landlock; fill the gaps, each
   with a test that also passes on Linux.
3. Run both browsers in the test VM with their sandboxes on and check
   that they report them active (about:support, chrome://sandbox).
4. Only if a sandbox still falls short: a sandbox-only namespace, made
   unprivileged, that only takes away: an empty network namespace, a new
   pid namespace, chroot to an empty directory. No capabilities, no
   mounts, no netfilter, no device setup, no id translation.

Done when: Firefox and Chromium run on Rainyday with their sandboxes
reported active, without real user namespaces.

## Log

- 2026-12-24: opened.
- 2026-12-24: 12-24: step 4 first (the owner: implement it, opt-out-able): the sandbox-only user namespace (ns.c, CONFIG_SANDBOX_NS ?= y). Without CAP_SYS_ADMIN a process may make a user namespace, with pid, network and IPC ones beside it or inside it later, nothing else (mount, UTS, cgroup, time: EPERM); entering it sets no_new_privs for good; no capabilities; its creator writes its own uid and gid maps only (one line, its own id; gid after setgroups deny); chroot is allowed in it (fs/mount.c). Opt-out: CONFIG_SANDBOX_NS=n (none, as before; no sysctl file), or /proc/sys/user/max_user_namespaces 0 (ENOSPC, as Linux; default 1024). sandboxnstest (new): all of that as nobody, and the off switch; ok on gcc and pxx; with CONFIG_SANDBOX_NS=n it says skipped. credtest, misctest, landlocktest, seccomptest, ptracetest ok; i686 builds. A test that changes ids first must set PR_SET_DUMPABLE again, as on Linux, or its /proc/self files are root's.
