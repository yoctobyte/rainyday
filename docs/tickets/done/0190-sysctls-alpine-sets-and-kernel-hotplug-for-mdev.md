---
id: 0190
type: feature
area: net
prio: 40
parent: 
blocked-by:
owner: rainyday (kernel)
created: 2026-12-23
summary: Alpine's stock sysctl.conf: the 14 names it sets that Rainyday lacked, each real or EOPNOTSUPP; mdev's /proc/sys/kernel/hotplug
---

# 0190 sysctls Alpine sets, and kernel.hotplug for mdev


Found by the ports session on Alpine 3.25: its stock /etc/sysctl.conf
sets 14 names Rainyday did not have, and mdev's OpenRC service fails
without /proc/sys/kernel/hotplug.

Each is real or refused ("what is taken is enforced"):
- real: net.ipv4.conf.{all,default}.rp_filter (strict and loose, on
  packets from the wire), net.ipv4.tcp_rfc1337 (a RST in TIME_WAIT
  ignored), net.ipv4.ping_group_range (the groups that may open ping
  sockets; everyone by default, as before), kernel.panic (panic=).
- one value, the one Rainyday already has: tcp_syncookies 1;
  accept_redirects, secure_redirects, accept_source_route 0 (IPv4, and
  IPv6's two); ipv6 use_tempaddr 0 (no temporary addresses: Alpine's 2
  is EOPNOTSUPP, RFC 8981 not done); kernel.unprivileged_bpf_disabled
  1 or 2 (no bpf(2) at all).
- left: kernel.hotplug (a helper the kernel runs at each uevent, as
  mdev's old mode wants; uevents go to netlink already, mdev -d reads
  those).

Done when: user/sysctltest passes (gcc and pxx), and the hotplug question is settled.

## Log

- 2026-12-23: opened.
- 2026-12-23: the 14 names in (kernel/fs/procfs.c's table, net.c's rp_ok, tcp.c's rfc1337, socket.c's ping_group_ok). user/sysctltest (in the quick list): ok, gcc and pxx; martiantest tcptest tcpclosetest inet6test misctest aslrtest panictest ok. Left: kernel.hotplug. Alpine's init.d/mdev writes /sbin/mdev there and wants the kernel to run it at each uevent (call_usermodehelper). That is a root process the kernel starts itself, from any context: worth doing carefully, after 0163's credential class (the helper's credentials, namespaces, environment). Until then the file is absent and mdev's service fails, as before; mdev -d (netlink) works.
- 2026-12-23: kernel.hotplug: /proc/sys/kernel/hotplug takes an absolute path or nothing (CAP_SYS_ADMIN; Alpine's init.d/mdev start and stop). At each of the kernel's own uevents (all nine sysfs.c sites now go through uevent_out: netlink, then the helper) a process of init's runs it: root, the first namespaces, cwd /, the console on 0-2, argv the helper and SUBSYSTEM, the environment HOME, PATH and the event's KEY=VALUE pairs. Made as a kernel thread whose first run execs the helper in its own context (proc.c's hotplug_run: the exec may sleep), then leaves for user mode; at most 64 at once. sysctltest: the helper set and read back, a relative path EINVAL, a uinput device made, the helper ran for its "add" as root, child of init, argv[1] "input"; emptied: ok on gcc and pxx kernels (ueventtest, inputtest ok).
- 2026-12-23: open -> done. the Alpine sysctls and kernel.hotplug
