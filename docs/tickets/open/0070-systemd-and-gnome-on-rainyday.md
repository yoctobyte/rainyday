---
id: 0070
type: umbrella
area: proc
prio: 40
parent: 
blocked-by:
owner:
created: 2026-11-27
summary: Kernel and driver stress from a real desktop stack: a systemd distribution's prebuilt userland to multi-user.target, then GNOME (Mutter on atomic KMS); each failure its own ticket, no userland shims
---

# 0070 systemd and GNOME on Rainyday

"gnome or systemd would be things that challenge the kernel" (the owner,
2026-11-27, through pixx-cc); GNOME built with gcc "just stresses rainyday
kernel and drivers, and that's also a goal". Not for now: an umbrella for
when the kernel's ticket list allows.

1. A systemd distribution's prebuilt userland (Debian or Arch rootfs)
   boots to multi-user.target. Expect: cgroup v2, namespaces, pidfd, the
   mount API (fsopen/fsmount/move_mount), autofs, fanotify,
   signalfd/timerfd, much netlink, seccomp, capabilities, a fuller /proc
   and /sys, logind.
2. GNOME on it: first bochs/virtio-gpu in QEMU, then ford's radeon.
   Mutter needs atomic KMS, GBM/EGL, dma-buf, libinput/evdev, logind seats.

Each failure is its own child ticket, fixed in the kernel: no shims in
userland. The compiler side is pxx's (umbrella-pxx-compiles-systemd,
umbrella-pxx-compiles-the-gnome-c-base, pxx c47892bf2c).

Done when: a stock Debian or Arch userland reaches multi-user.target and a
GNOME session runs on Rainyday, in QEMU and on ford.

## Log

- 2026-11-27: opened.
- 2026-11-27: Step 1 started: tools/systemdtest.sh boots Arch's bootstrap root (systemd 262) unchanged from an ext2 disk. Fixed on the way: statx's STATX_MNT_ID and STATX_ATTR_MOUNT_ROOT (and uid/gid, which it left 0); /proc/self/fd/N of a directory read /dev/null (fs_name gave fs_path's length as an error), so systemd's mounts through /proc/self/fd failed ENOTDIR; trace= shows mount's target. systemd now mounts /proc, /sys, /dev and stops at cgroup2 (ENODEV): child ticket.
- 2026-11-27: systemd now reaches multi-user.target (services fail to start: next). Fixed on the way: a new mount namespace's end took the RAM root's mount-point count down for its bottom mount, so the parent lost its disk root (unshare -m true was enough: systemd's generators run so); faccessat2 AT_EMPTY_PATH (and unknown flags EINVAL); utimensat on an O_PATH descriptor with "" and AT_EMPTY_PATH; clone3 CLONE_CLEAR_SIGHAND (glibc's posix_spawn); /proc/<pid>/fdinfo (pos, flags, mnt_id, ino; a pidfd's Pid and NSpid); trace=+NAME traces every call, mount-family calls always, openat's dirfd.
- 2026-11-28: Further: a file mounted on a file (bind of /proc/sys/kernel/hostname over itself) named by where it is mounted (fs_name; mountinfo's mount point too): systemd's /proc/self/fd/N of it read /sys/kernel/domainname, so services' namespaces failed; /proc/<pid>/oom_score_adj (kept and inherited, lowering needs CAP_SYS_RESOURCE; no OOM killer weighs it yet); fsconfig after fsmount reconfigures (systemd's credentials tmpfs made read-only once written: every mount of it). tmpfiles, sysusers and the credential units start now; journald next (everything else's logs go there). trace= shows mount sources and flags, fsopen/fsconfig keys, and what /proc/self/fd/N names.

2026-11-28: journald runs. It gave up with EPERM: it puts /proc/sys/kernel/hostname
in epoll for change notification, and our epoll refused all regular files.
/proc/sys/kernel/{hostname,domainname} and /proc/PID/{mounts,mountinfo} now count
their changes (sethostname, the sysctl write, every mount, umount, move,
remount, mount_setattr and fsconfig reconfigure). poll gives POLLPRI|POLLERR
once per change, and EPOLLET on them is edge-triggered (systemd's mountinfo
watch had spun at 100% on level-triggered readiness). Unix sockets with
SO_PASSCRED now get SCM_CREDENTIALS: the sender for datagrams, the peer for
streams, placed after any SCM_RIGHTS. Without them systemd dropped every
sd_notify, so READY=1 never arrived. trace=+NAME now also works under seccomp
and shows the text of a sendmsg. Still failing: dbus-broker, logind, udevd and
userdbd with their sockets.

2026-11-28: services sandboxed by systemd (userdbd, udevd, dbus-broker) failed
with 203/EXEC because their new root was empty. systemd binds the root under
/run/systemd/mount-rootfs, runs pivot_root(".", ".") there, then
umount2(".", MNT_DETACH). Our umount took the cwd's own mount (the new root)
and detached its submounts. Linux follows the mounts on the target
(LOOKUP_MOUNTPOINT), so the old root that pivot_root put on top goes. Fixed in
sys_umount; pivottest has the case. Still failing: logind, and tmp.mount once.

2026-11-28: **systemdtest PASSes** (gcc and pxx): Arch's systemd 262 reaches
multi-user.target with no unit failed. journald, udevd, dbus-broker, userdbd
and logind all run. The last fix was /sys/class/tty/tty0/active telling VT
switches (logind gave up with EPERM when it put it in epoll). systemdtest is now
in precommit (when the Arch root is unpacked).
Open: (a) a mount unit (tmp.mount or dev-mqueue.mount) sometimes fails once
with "Mount process finished, but there is no mount" (protocol), then succeeds
on retry. systemd saw the mount helper's exit before the mountinfo change; an
ordering race between the pidfd/SIGCHLD and the libmount monitor's nested
epoll. (b) is-system-running still says "starting" when the report runs
(getty/jobs). (c) minor: /dev/kmsg, fs.file-max/nr_open, NETLINK_LIST_MEMBERSHIPS
EFAULT, TCGETS2. Next: step 2 (GNOME).

2026-11-28: the mount-unit "protocol" race is fixed. libmount watches
mountinfo with EPOLLPRI|EPOLLERR|EPOLLET in its own epoll, nested in
systemd's. The outer epoll's readiness check went through file_poll, which
marked the change as told, so the inner epoll_wait never saw it. epoll now
counts changes per entry for these files. user/mntwatchtest checks that the
change is seen no later than the mount helper's exit (in units' quick list).
Two systemdtest boots, no FAILED lines.
2026-11-28: "starting" in the report is right: the only pending job is sdreport's
own (a oneshot after multi-user.target), as on Linux. The report now lists the
other pending jobs ("sd: job:"); there are none.

2026-11-28: step 2 groundwork: tools/sdrun.sh keeps a disk image of the Arch root
(networkd, resolved) and runs one command in it as a service, so pacman can
install GNOME on Rainyday itself. Fixed: SOL_NETLINK NETLINK_LIST_MEMBERSHIPS
(sd-netlink asks for the size with no buffer: EFAULT); empty dumps for
RTM_GETNEXTHOP and other rtnetlink types (networkd quit on EOPNOTSUPP);
fchownat(fd, "", AT_EMPTY_PATH) on a non-directory or O_PATH descriptor
(ENOTDIR: the executor's RuntimeDirectory= and tmpfiles); IFA_FLAGS and
IFA_CACHEINFO in address messages (resolved needs IFA_FLAGS). pacman-key
--init/--populate works. Open: networkd's DHCP stays "pending" (no DNS server
for resolved); the /run/systemd directory link count underflows
(4294967288); syscalls 303 name_to_handle_at and 250 keyctl unsupported.
Host disk 97% full: GNOME's packages wait for space (owner).

2026-11-28: **pacman works on Rainyday** (sdrun.sh): networkd's DHCP, resolved's DNS,
HTTPS downloads, signatures, install (nano). Fixed on the way:
- sysfs uevent files are writable (0644) and a written action sends the device's
  synthetic uevent, as Linux. udevadm trigger's coldplug had produced nothing.
- class devices (net, tty, block...) have their "subsystem" link. sd-device takes
  the subsystem from it, and udevadm trigger enumerated only PCI without it.
- rtnetlink notifications: address, route and link changes go to the groups'
  listeners (bind groups and NETLINK_ADD/DROP_MEMBERSHIP). A route is told back
  as it was asked, since we keep only the gateway and subnets.
- NETLINK_PKTINFO: sd-netlink drops a message unless it knows the group it came
  to. networkd had stayed "configuring".
- getsockopt IP_MTU on a connected socket (resolved sent nothing on MTU 0).
Open: name_to_handle_at (303), keyctl
(250) and bpf (321) unsupported (they fall back). GNOME's packages wait for
disk space on plexus (97% full).
2026-11-28: RAM directories count their links (2, plus one per subdirectory). mkdir had never added the parent's, but rmdir took it away: /run/systemd wrapped to 2^32-8. Checked in misctest.

2026-11-28: **GNOME's login screen runs on Rainyday.** gdm and gnome-shell run
on Wayland in QEMU, drawn through the bochs display via drmhost (Linux's DRM
driver as a process, a unit before logind). The image is the sdrun.sh one with
pacman's gnome and gdm, and the test command is `GPU=bochs tools/sdrun.sh KERNEL
'systemctl start gdm; ...'` with a screendump. Fixed on the way:
- journald: SO_COOKIE (it asserts its length).
- AF_UNIX: MSG_PEEK copies the SCM_RIGHTS descriptors.
- prctl: PR_SET_NAME keeps 15 characters (it kept 14).
- fcntl and flock locks work on sockets. systemd locks its namespace storage socket.
- Network namespaces (CLONE_NEWNET, PrivateNetwork=: accounts-daemon). A new
  namespace has a loopback, down, and nothing else. Sockets, connections and
  loopback packets carry their namespace. Ports, abstract names, rtnetlink and
  lookups are per namespace; the devices stay in the first.
- setfsuid(-1)/setfsgid(-1) only ask now. gdm's worker had set fsuid to
  0xFFFFFFFF, lost CAP_DAC_OVERRIDE and could not open tty1.
- Sockets answer FIONREAD and TIOCOUTQ. dbus-broker asks before each write and
  exited on ENOTTY, which took the system bus away.
- tmpfs takes uid= and gid= options. logind's /run/user/UID had been root's, so
  user@UID failed and the session bus had no systemd1.
- EPOLLET on ordinary files is a real edge: a rise, or news after EAGAIN or a
  short write. A socket's EPOLLOUT had been told on every wait, and dbus-broker
  spun at 100%. Checked in epolledgetest.
Open:
- upower: "Failed to set up user namespacing" (CLONE_NEWUSER, PrivateUsers=).
- "Failed to query network nsid" (RTM_GETNSID).
- gdm: "no primary GPU" (boot_vga). Non-fatal.
- Logging in to a user session (a test user), then virtio-gpu, then ford's radeon.
- Sockets used from another network namespace than their own take the caller's.

2026-11-28: **A GNOME user session runs.** gdm logs in a test user automatically
(AutomaticLogin=tester in the image's /etc/gdm/custom.conf), and gnome-shell
shows its overview: dock, search, workspaces. User namespaces now exist, so
upower runs: the privileged make them, and uid_map/gid_map take the same ids
inside, once. /proc/<pid>/comm is writable by the process's own threads.
Open:
- RTKit is not installed (pipewire asks for it).
- gnome-shell-calendar-server: libecal is missing (a package).
- "pthread_setname error: Permission denied" was in one run and not seen since.
- Next: virtio-gpu, then ford's radeon.
2026-11-28: The same user session runs on virtio-gpu (GPU=virtio, drmhost-virtio):
gdm, autologin and gnome-shell's overview, with no unit failed. Rendering is
mesa's software path. Left for this ticket: ford's radeon, which waits for ford.
2026-11-29: rtnetlink answers RTM_GETNSID with RTM_NEWNSID, NETNSA_NSID -1 (not assigned: no namespace has an id here); a dump is empty. systemd's "Failed to query network nsid" came from this. Checked in nstest.
2026-11-29: sysfs gives VGA controllers (class 0x0300) a boot_vga, as Linux does: 1 on the first, gated ones included (mutter's primary GPU; on ford, the radeon). QEMU's bochs-display and virtio-gpu-pci are display class 0x0380, which has no boot_vga on Linux either, so gdm's "no primary GPU" stays in those runs. Checked in misctest, with one VGA card and with two.
2026-11-29: Inside a user namespace, ids outside its uid_map/gid_map show as the overflow ids (65534), as Linux shows them. Before a map is written, that is every id. This covers stat and statx, getuid, geteuid, getgid, getegid, getresuid, getresgid and getgroups. The kernel's own checks still use the real ids, since ids are never translated here. Checked in nstest.
2026-11-29: A socket acts in its own network namespace, whoever uses it. During a syscall on a socket (fd_sock, read and write, ioctl) the thread's net_use is set to the socket's namespace, and net_now takes it before the caller's own; it is cleared when the syscall ends. A socket made outside and sent to from inside a new namespace now reaches the outside's loopback, and its interface ioctls see the outside's lo. Checked in nstest; systemdtest PASS.
- 2026-11-29: systemd's remaining kernel complaints on the Arch boot, fixed: (1) a pids controller (cgroup.c; systemd's TasksMax=, 'Failed to read pids.max'): listed in cgroup.controllers at the root and under a parent with +pids, pids.max/current/peak/events in the children, a fork past a pids.max EAGAIN (cgroup_can_fork, counted and told in pids.events), Linux's rules (no +pids in a non-root cgroup with processes, no -pids while a child has it, no process into a cgroup with it on: EBUSY; an unknown controller ENOENT); in cgrouptest. (2) /proc/PID/status's ShdPnd, SigIgn, SigCgt ('Failed to check for reload signal handler'). (3) /proc/sys/fs/nr_open (RLIMIT_NOFILE's ceiling, at most NFILE: EINVAL past, so systemd's bump steps down) and fs/file-max (kept; no system-wide table); (2) and (3) in rlimittest. (4) KDSIGACCEPT ('Failed to enable kbrequest handling'): CAP_KILL and the VT's permission, SIGKILL and 0 refused; Alt+Up (the keymap's KeyboardSignal, KDGKBENT shows K_SPAWNCONSOLE there as Linux's default) signals the process, if still the one that asked; in inputtest (a uinput Alt+Up; strict when the console has a screen: ISO=1). The mqueue mount's earlier failure did not come back. systemdtest PASS on gcc and pxx with one complaint left: 'Failed to find module autofs4' (no autofs here).
- 2026-11-29: name_to_handle_at and open_by_handle_at (systemd's way to compare files and mounts; it fell back before). A 16-byte handle (inode number, the filesystem's device), EOVERFLOW with the size for a short buffer, the mount id (64-bit with AT_HANDLE_MNT_ID_UNIQUE), AT_HANDLE_FID taken; opening needs CAP_DAC_READ_SEARCH and looks through what of the mount's tree is in memory (all of a tmpfs; on a disk filesystem what was looked up since it was read in), else ESTALE as Linux's for a file gone; O_PATH for directories; the rest of the open shared with openat (open_found, open_at's second half). user/handletest (runs on Linux the same): links give one handle, the mount id is statx's, read back, ESTALE once gone, EPERM without the capability; gcc and pxx; in the quick units.
- 2026-11-29: autofs (systemd's last complaint, 'Failed to find module autofs4', gone: systemdtest PASS with no complaint left). fs/autofs.c: protocol 5, direct mounts, as systemd's .automount units drive it (x-systemd.automount in fstab, binfmt_misc): mount -t autofs with fd=,pgrp=,minproto=,maxproto=,direct (indirect and offset refused); a walk that goes into the mount (a name looked up in it, a create in it, or the root opened; not stat, not '..', not the daemon's process group) sends a missing_direct packet (struct autofs_v5_packet, 304 bytes) down the pipe and sleeps (interruptibly) until READY or FAIL with its token, then walks on into what was mounted over it; others coming meanwhile wait on the same request. A pipe nobody reads, CATATONIC, or the unmount: everyone let go with ENOENT, no more packets. /dev/autofs (misc 10:235) with auto_dev-ioctl 1.1: VERSION, PROTOVER 5, PROTOSUBVER, OPENMOUNT (an O_PATH fd on the autofs root, without a trigger), CLOSEMOUNT, READY, FAIL, SETPIPEFD, CATATONIC, TIMEOUT (kept, nothing expires), REQUESTER (zeros), EXPIRE (EAGAIN), ASKUMOUNT, ISMOUNTPOINT (AUTOFS_SUPER_MAGIC). /sys/class/misc/{autofs,fuse,uinput,tun}: systemd looks for the first before loading the module. user/autofstest (runs on Linux the same): the test as the daemon, a child in another group: stat does not trigger, open waits, the packet, a tmpfs mounted over, READY, the file read; FAIL gives ENOENT; a closed pipe ENOENT without a hang; ASKUMOUNT busy/free; gcc and pxx; quick units. Not here: expiry by the kernel (the daemon unmounts), indirect maps (automount(8)'s).
- 2026-11-29: sdrun.sh fixes: the QEMU monitor socket goes under /tmp (a deep TMPDIR overran the 108-byte unix path and QEMU never started), and ESC[?25l-style escapes are stripped so 'sdrun: exit' is seen after pacman. A fresh image needs 'pacman-key --init && pacman-key --populate archlinux' first. Image /tmp/rainyday-sdimg/sd.img: install of gnome gdm rtkit evolution-data-server ran, exit 0, but sdrun printed none of the command's output (its grep shows nothing after the cmd), so the packages are not confirmed. Next: fix sdrun's output capture, check pacman -Q, boot gdm with GPU=bochs and look for RTKit/libecal complaints.
- 2026-12-01: **GNOME's login screen again, with RTKit and libecal installed** (pacman: rtkit 0.14, evolution-data-server 3.62.2, gnome-shell 51.1, gdm 51.2). The image is now /scratch/rainyday/sd.img (plexus's /tmp gets cleaned: the old one was lost). Fixed on the way:
- sdrun.sh: the command's output is printed again (it waited for a 'Rainyday's command' status line systemd.show_status=0 hides); a missing work directory stops it; a new image is made aside and renamed when whole (a failed run had left a broken one in place).
- MSG_NOSIGNAL is honoured (it was ignored: every send to a gone peer raised SIGPIPE). systemd-userdbd's workers died of it whenever a client left, so logind, dbus and polkit user lookups waited out their timeouts; logind stopped answering and the screen stayed black. sigpipetest.
- TCP as Linux: data for a connection its program closed gets a RST; a RST in CLOSE_WAIT is EPIPE (the next send's SIGPIPE too). sigpipetest's TCP case.
- A thread's /proc/<tid> (/proc/self/task/<tid>) belongs to its thread's ids (it stayed root's: procfs_owner updated only the leader's), so pthread_setname_np works for non-root programs (pipewire, wireplumber: 'pthread_setname error: Permission denied'). threadnametest.
- setpriority(PRIO_PROCESS, tid) acts on that one thread (it matched only process ids, so a thread's id was ESRCH, and 0 changed every thread): RTKit's 'Failed to set nice level ... No such process' and gnome-shell's KMS thread priority. threadnametest.
- NETLINK_KOBJECT_UEVENT unicast to a socket's port (root, same netns, the sender's port given): udevd's manager hands workers their events so; each handoff had failed ('Worker did not accept message: Connection refused'), the worker killed and another forked. ueventtest.
Open: in one run gnome-shell was gone (gnome-session up without it, no coredump, journal silent); not seen again after the udev fix, cause not found. Linux's proc_tid_comm_permission (a thread group may write its threads' comm whatever their owner) is not done: needed only by a non-dumpable process. Left as is: gsd-power's backlight assertion (no backlight on bochs), malcontent-timerd's user namespace step (ECHILD), flatpak checks.
- 2026-12-04: Linux's proc_tid_comm_permission (open from 12-01): a thread group may read and write its threads' /proc/<pid>/task/<tid>/comm whatever their owner (a non-dumpable process's files are root's; a thread that changed its own ids is another uid's), beside procfs_own_fd_dir's /proc/self/fd rule. threadnametest (as root): a thread switches itself to uid 2000 by the raw call, its sibling at uid 1000 renames it and reads the name back; gcc. Not run on the old kernel (weekend: little testing).
- 2026-12-04: 2026-12-04 GNOME boot (gdm started, bochs, gcc kernel at 1402413): gnome-shell up, no failed unit, and no malcontent-timerd or ECHILD message in the journal any more (left as is on 12-01; likely the namespace fixes of ultrareview 2: setgroups, the five-line maps).
- 2026-12-04: getsockopt(IPPROTO_IP, IP_OPTIONS) on a TCP socket answers length 0, as Linux for a connection without IP options (reported by pixx-cc: OpenSSH 10's sshd drops every connection whose answer is not empty, 'with IP opts: 00 00 00 00'; unknown options had all answered 4 zero bytes). tcptest checks it on an accepted connection; gcc.
- 2026-12-04: ptrace: the fork and vfork syscalls (pxx's C library forks so; glibc uses clone) called proc_fork with flags 0, which ptrace_fork read as a thread-like clone: a tracer with PTRACE_O_TRACEFORK got no fork event (strace -f, gdb's follow-fork), and pxx-built ptracetest failed 'fork event' and then hung. Now SIGCHLD as Linux (the exit signal was SIGCHLD anyway). ptracetest's traced fork is the raw syscall; gcc-built and pxx-built both pass. The pxx replay (UNITCC=pxx, pxx 7b7f3e6e21, the quick list less syscall32test): 94/95 with ptracetest apart, the one left altstacktest 'thread has none' (fixed in pxx, not yet published).
- 2026-12-04: ssh into Rainyday works end to end (a copy of pixx's nodisx-iso-alpine disk, our gcc kernel at 878fc0d, Limine under OVMF moving it to 0x900000, e1000, OpenSSH 10.3's sshd): key exchange (mlkem768x25519), public-key login as root, commands run ('uname -sr': Linux 6.0.0-rainyday). Note for pixx: that disk's limine.conf has default_entry 2, which is the Linux entry (Limine counts from 1).
- 2026-12-04: dbus-broker disconnected gnome-shell ("Peer :1.13 is being disconnected as it passed fewer file descriptors than its header declared"), likely the intermittent 'gnome-shell gone': dbus-broker gives passed descriptors to the message holding the last byte of the read that brought them, since Linux ends that read where the send carrying them ends; ours read on into the next message. Now a read with descriptors stops at the end of their send (urights.end, cut to what was sent on a partial send). scmtest stream_fd_ends (passes on Linux too); the GNOME boot keeps gnome-shell, no disconnect. Also logged: descriptors lost at recvmsg (control room short, no descriptor free) are now reported in the kernel log.
- 2026-12-04: systemd's probes for bpf, add_key, request_key, keyctl and open_tree_attr no longer logged as unsupported (bpf and open_tree_attr ENOSYS quietly, as on a Linux without them; the key calls are real now, 0075): the GNOME boot's log keeps only real gaps (colord-sane's syscall 173).
- 2026-12-04: malcontent-timerd's "Failed to set up user namespacing: No child processes": systemd's (sd-pidns-child), init of a new pid namespace, opens a pidfd on its helper by the pid it sees and waits by it; pidfd_open kept that namespace number as if global, so the pidfd named another process (ECHILD). pidfd_open and SO_PEERPIDFD now keep the global pid. pidnstest: the same sequence (fork, pidfd_open, unshare(CLONE_NEWUSER), waitid P_PIDFD) inside a namespace; the GNOME boot no longer logs it. Also: the pxx replay (tests built by pxx latest-f4eff2acb9, syscall32test aside) 97/97.
- 2026-12-04: /proc/<pid>/root (a symlink: the process's root as the reader names it, "/" unchrooted): pipewire's and xdg-desktop-portal's flatpak checks opened it and failed (ENOENT; the portal refused gnome-shell's Screencast settings). pivottest checks it (self, a directory, .flatpak-info ENOENT, a chrooted child's).
- 2026-12-04: cgroups: cpu.stat (usage_usec, user_usec, system_usec) in every cgroup, root included: the live threads below it and those that exited there (charged up the tree as each exits). systemd's "Failed to get CPU usage: No such file or directory" for a unit gone. cgrouptest: a child's 200 ms stay counted after it exits.
- 2026-12-04: statmount and listmount (fusermount3 called listmount; util-linux 2.41's libmount uses both where there): unique ids 2^31 + the mount id, the caller's namespace only, listmount in id order (reversed, paged by param; from the root everything, from a mount what is beneath it), statmount's basic, sb, type, root, mount point, source, namespace id and supported mask; no propagation (private). user/listmounttest, in the quick list (passes on Linux too).
- 2026-12-04: iopl and ioperm: EPERM (as Linux in lockdown; a driver reaches its device's ports through the gate), no longer logged as unsupported (colord-sane's parallel-port probe). misctest.
- 2026-12-04: From systemd's own unit tests (262.1, six picked for today's changes; test-pidref, test-pidfd-util, test-mount-util, test-cgroup-util pass): unix sockets autobind (bind with only the family: an abstract name of five hex digits, a second autobind keeps it; scmtest, passes on Linux); fstatfs on a namespace file says NSFS_MAGIC (systemd's is_our_namespace refused them: EUCLEAN); PR_SET_MM ARG_START/ARG_END (systemd's rename_process; /proc/PID/cmdline reads the new place, the environment only joined when right after the arguments; misctest). Next from the same tests: SO_PEERGROUPS gives one group of five; setresuid to an id a user namespace does not map must be EINVAL.
- 2026-12-04: More from systemd's tests: SO_PEERGROUPS (the peer's supplementary groups when it connected; ERANGE with the length wanted; it fell through to a generic answer of one int before; scmtest, passes on Linux), test-socket-util now passes. In a user namespace an id its map leaves out is EINVAL for set[res][ug]id, setre[ug]id and setgroups (setfs[ug]id: unchanged), as Linux's make_kuid; nstest. A user namespace's owner (the euid that made it, now kept: NS_GET_OWNER_UID tells it) may join it without CAP_SYS_ADMIN, from the first one (joining gains nothing here). Left different on purpose: joining a mount namespace still wants CAP_SYS_ADMIN even after joining its user namespace (Linux gives the joiner every capability in there; here capabilities are not scoped by user namespace, so that would let a process without CAP_SYS_ADMIN leave the mount view it was confined to). test-namespace-util's 'drop CAP_SYS_ADMIN, enter user and mount namespace' case fails on that (EPERM, not EINVAL); its other cases pass or skip (translated maps).
- 2026-12-04: nftables' netlink (NETLINK_NETFILTER) opens: systemd-networkd's 'Failed to open nftables netlink socket' at every boot is gone (the last kernel errno in the GNOME journal). No packet filter yet, so the socket tells the truth: the generation, empty dumps (nft list ruleset: empty, rc 0), and every change refused with EOPNOTSUPP (nft add table: 'Operation not supported'), deleting what is not there ENOENT; never a ruleset taken and not enforced. CAP_NET_ADMIN for every message, as Linux. nfttest (in the quick list). A real filter (tables, chains, rules with payload/meta/cmp/immediate/counter, hooks at IPv4 input and output) is its own piece of work: not started.
- 2026-12-05: Regression from d2f5589 (NSFS_MAGIC), found in a GNOME boot: statfs told NSFS_MAGIC for anything with st_dev 4, and RAM filesystems are numbered 1, 2, 3, 4... so /proc read as nsfs: systemd-tmpfiles and systemctl said '/proc/ is not mounted', systemd-tmpfiles-setup.service failed. Now a namespace file is known by what it is (ns_file), and RAM filesystems skip 0:4 (the namespace files', as Linux's nsfs). nstest checks statfs on a namespace file, on /proc, and that no mount reads as nsfs (fails on the old kernel). The boot: tmpfiles-setup active, the message gone. Same boot, left alone: networkd's 'Cannot enable promote_secondaries' (no /proc/sys/net here; with one address an interface it means nothing), gsd-power's backlight assertion (no backlight in QEMU).
- 2026-12-05: systemd-nspawn as a container stress test (`mount --bind / /ct;
  systemd-nspawn -q -D /ct --volatile=yes /usr/bin/true` exits 0). Gaps closed:
  "" with AT_EMPTY_PATH from AT_FDCWD is the working directory (statx, fstatat,
  faccessat, utimensat, fchmodat2, name_to_handle_at; was EBADF, path_pick);
  cgroup namespaces (CLONE_NEWCGROUP: /proc/<pid>/cgroup from the namespace's
  root with "/.." above it, a cgroup2 mounted inside rooted there); /proc/kmsg;
  devpts's own ptmx (nspawn links /dev/ptmx to pts/ptmx). misctest, cgrouptest.
- 2026-12-05: systemd-nspawn -b boots a whole systemd in the container to multi-user
  (logind, dbus-broker; `--volatile=yes --bind-ro=/etc/machine-id`, since an empty /etc
  is a first boot that prompts, as on Linux). Fixed on the way: MS_BIND|MS_REC lost a
  file bound onto a file beneath it (a file's mount point is placed by the directory it
  was found in, `dparent`; directories by `parent`), so dbus-broker under
  ProtectSystem=full read an empty /etc/machine-id (ENOMEDIUM, five restarts, failed).
  mnttest. Left: machine-id-commit fails with the ro bind (expected).
- 2026-12-05: systemd's test-vpick, test-stat-util, test-mountpoint-util, test-chase,
  test-mount-util pass; test-fs-util gets past everything below. Fixed: a trailing '/'
  wants a directory ("file/": ENOTDIR for every lookup; "link/" follows even for lstat;
  every such path passed before); linkat's flags (AT_SYMLINK_FOLLOW through
  /proc/self/fd/N, AT_EMPTY_PATH with CAP_DAC_READ_SEARCH, else ENOENT as Linux before
  6.10; Landlock: EXDEV for both; an unlinked file ENOENT); /proc/self/fd/N of an
  unlinked file is the file itself (it went to /dev/null by its text: systemd's
  fd_reopen would have got the wrong file); a file made by O_CREAT knows its mount
  (move_mount onto it was EINVAL; a symlink can now be mounted onto it); /proc/mounts
  a link to self/mounts; readlinkat "" of a non-link ENOENT; a hole punched to the end
  of a file frees its last page or block too (ramfs and ext2; st_blocks stayed 1).
  misctest, mnttest, falloctest (ext2/ext4 fsck clean).
- 2026-12-05: test-fs-util, test-tmpfile-util, test-xattr-util pass. Fixed: an unlinked,
  still-open file's /proc link reads "/dir/name (deleted)" (ramfs keeps the name; ext2's
  showed it as if still there); /proc/self/fd/N of an O_PATH symlink is the symlink, not
  what it names (the magic hook now gives a place with its mount); lseek SEEK_DATA and
  SEEK_HOLE (were EINVAL: RAM files by their pages, ext2 by its block map, else Linux's
  generic answer; ENXIO past the end); inode times (0077). Left on purpose: after "/" is
  bound on "/", "/" here follows the new mount (a process without its own root sees the top
  of its namespace's root: the boot mounts the root disk over rootfs that way); Linux keeps
  "/" on the old one until chroot("/.."), so test-fd-util's path_is_root_at case differs.
  misctest, falloctest (ext2/ext4).
- 2026-12-05 (2): test-fileio, test-recurse-dir, test-copy (only fs-verity skips) pass.
  Fixed: names of 64 bytes or more were cut in readdir of ext2 directories (getdents' name
  buffer); a read-only /proc file written by root is EIO (was taken silently); sendfile with
  an end not open that way is EBADF at once (a pipe's read end into itself waited forever),
  copy_file_range of pipes EINVAL (the kinds before the modes, as Linux); O_TMPFILE (RAM,
  ext2/ext4; elsewhere EOPNOTSUPP): made as "#N", unlinked at once, linkable by linkat of
  /proc/self/fd/N unless O_EXCL. tmpfiletest (also on the ext disks), splicetest, misctest.
- 2026-12-05 (3): test-process-util passes: setpriority honours RLIMIT_NICE (a nice value down
  to 20 - the limit without CAP_SYS_NICE; was EACCES for any lowering); rlimittest. Batch also
  passing: test-socket-util, test-capability-util, test-cgroup-util, test-signal-util,
  test-memfd-util, test-pidref. test-namespace stops at a translated map ("0 1 1", ids are not
  translated here: known gap, above).
- 2026-12-05 (4): test-procfs-util passes: /proc/sys/kernel/threads-max (the task table's size;
  root may lower it, 20 at least; fork and clone EAGAIN past it); rlimittest. Batch also
  passing: test-time-util, test-user-util, test-env-util, test-conf-files, test-rm-rf,
  test-dirent-util, test-mkdir, test-sleep-config, test-random-util.
- 2026-12-05 (5): test-sysctl-util passes: /proc/sys/net/ipv4/ip_forward and
  conf/{all,default,lo}/forwarding (0: nothing is routed here; 0 written is taken, else
  EOPNOTSUPP). /proc/<pid>/status has Cpus_allowed, Cpus_allowed_list, Mems_allowed(_list)
  (test-execute's CPUAffinity= case). ioprio_set: the realtime class wants CAP_SYS_NICE or
  CAP_SYS_ADMIN, unknown classes EINVAL. misctest, rlimittest.
- 2026-12-05 (6): /dev/kmsg (1:11): one record a read, "prio,seq,usec,-;text" with the numbers
  one after another (lines overwritten or cleared still counted), EINVAL for a short buffer,
  EPIPE once when the reader fell behind, SEEK_SET/END/DATA, poll (the tick wakes readers);
  "<N>text" written goes into the log (facility 0 made LOG_USER), not onto the console. Reading
  wants CAP_SYSLOG, as syslog here. journald now has the kernel's messages (journalctl -k).
  kmsgtest (passes on Linux too, read-only). pid_max is real: writable (301..4194304), pids
  wrap there to 300 past any still in use (pid, thread group, process group, session), also
  within a pid namespace (they counted up forever before; the 32768 shown was never true);
  systemd-sysctl sets 4194304 and no unit fails at boot now. rlimittest. The test image
  (/scratch/rainyday/sd.img) got diffutils (test-execute runs /usr/bin/cmp). test-execute's
  unprivileged half passes; next: BindPaths= as root (exit 226).
- 2026-12-05 (7): /proc/mounts and mountinfo escape space, tab, newline and backslash as \ooo
  (as Linux; systemd's BindPaths= of a path with a space bound it again and again, never
  finding it in mountinfo, then gave up with 226/NAMESPACE). access(W_OK) on a read-only mount
  is EROFS for files, directories and symlinks (devices, FIFOs, sockets still writable), before
  the permissions. mnttest (checked on Linux too, in a private mount namespace).
- 2026-12-05 (8): /proc/PID/mounts and mountinfo describe that process's mount namespace, not
  the reader's (test-execute's ProtectKernelModules= propagation case). mnttest.
- 2026-12-05 (9): mountinfo's filesystem options for a tmpfs show mode=, uid=, gid= where not
  the defaults, as Linux (TemporaryFileSystem=/var:mode=0700). mnttest.
- 2026-12-05 (10): a mount option given twice ("mode=0755,...,mode=0700"): the last counts, as
  Linux (systemd puts its defaults first). mnttest. Also: ext2/4 refused a clean hash-tree
  /bin written by Linux 6.18 (its root block's last bytes look like a checksum tail; a block
  has its tail only when the entries stop there), reported by pixx-7c, checked on their disk.
- 2026-12-05 (11): mount propagation (0078, done): test-execute passes whole (it stopped at
  TemporaryFileSystem=, reading mountinfo's optional field). Boot: no failed unit; nspawn runs.
- 2026-12-05 (12): TIOCGPTPEER (a pty's slave opened from its master; test-terminal-util
  got past pty_open_peer). Unix stream listen queue up to 4096 as Linux's somaxconn (was
  128: test-varlink's 333-connection overload got EAGAIN and timed out); a stream socket's
  64 KiB ring now made at its first byte, so queued connections cost little. ttytest,
  unixqtest (new, quick list). test-varlink passes; acl-util, journal, loopback, path,
  unit-file, bus-creds, uid-range pass; socket-bind skips (no BPF).
- 2026-12-05 (13): TIOCNOTTY by a session leader frees the terminal (the session loses it,
  SIGHUP+SIGCONT to its foreground; ENOTTY when not one's own), as Linux's
  disassociate_ctty; TIOCGPKT (0) and TIOCPKT (off only) on a pty master; a TIOCGPTPEER
  slave is on devpts for fstatfs. ttytest. test-terminal-util passes.
- 2026-12-05 (14): real-time signals queue (each sigqueue of a signal 32 and up taken once,
  in order, with its value: sigtimedwait, signalfd, handlers; SIG_IGN drops the queued;
  at most RLIMIT_SIGPENDING or 4096 per process, EAGAIN past it). rtsigtest (new, quick
  list). test-event passes; stat-util, mount-util, mountpoint-util, chase, path-util, fdset,
  io-util, sd-device, ask-password-api pass.
- 2026-12-05 (15): rtnetlink: RTM_NEWLINK/SETLINK by name (ifindex 0), a new link of a
  kind (IFLA_LINKINFO) EOPNOTSUPP as Linux without the module (test-local-addresses skips
  its dummy part), attribute types without NLA_F_NESTED/NET_BYTEORDER. NETLINK_SOCK_DIAG
  with unix_diag, one socket by inode (af_unix_get_qlen). An abstract name's lookup no
  longer finds an accepted socket's copy of it (a second connect to an autobound
  listener was ECONNREFUSED; the name stayed taken after the listener closed).
  rtnltest, unixdiagtest (new, quick list), unixqtest. test-local-addresses and
  test-socket-netlink pass; network-tables, in-addr-util, firewall-util pass.
- 2026-12-13: systemd's own unit tests, a batch (every fourth of 376, 94 run; sdrun.sh fixed first: systemd's OSC 3008 marks ran into 'sdrun: start', so every output was dropped while the run said exit 0). Seven failed; fixed:
  - test-event (pidfd): a pidfd's fdinfo said Pid: -1 from exit on; Linux keeps the pid until reaped (sd_event_add_child_pidfd reads it for a child already gone: ESRCH). pidtest.
  - test-journal-interleaving: a file mapping past the file's end read zeros; now SIGBUS (BUS_ADRERR) for a regular file's page wholly past its end, and a shrinking truncate takes the cut pages out of every mapping (private copies too, as Linux's unmap_mapping_range), so the journal's SIGBUS handling sees the vacuumed file. sigbustest (new; passes on Linux).
  - test-dhcp6-client: recvmsg/recvfrom on AF_UNIX gave the sender as an unnamed name of length 2; Linux gives length 0 for an unnamed peer (the test tells its socketpair by that) and a connected peer's bound name otherwise. Unconnected datagrams: still 0 (the sender is not kept with a datagram). unixfromtest (new).
  - test-resolved-stream: a TCP connect refused left the socket refusing every later connect; now a socket whose connect failed (never connected) gives its error once and may connect again, as Linux's TCP_CLOSE. tcpretrytest (new).
  - test-nss-hosts: my harness (run as ./name); passes run by its path.
  Left: test-namespace-util wants EINVAL where we give EPERM: an owner joining a user namespace gains no capabilities here (our namespaces' model), so the next setns of its mount namespace is refused; the join fails either way. test-udev.py: see below.
- 2026-12-13 (2): device numbers as Linux's 32-bit dev_t (DEV: minor low 8 bits, major 12, minor high 12; the same as before for minors under 256): a minor over 255 ran into the major (makedev(4095, 89999) came back 0xfff8f; test-udev.py's big-number case). statx and ext2's on-disk number use it whole. devnumtest (new; tmpfs in the units, ext2 on sd.img; passes on Linux). test-udev.py: 167 passed (its three remove cases pass too now).
- 2026-12-13 (3): the second quarter of systemd's unit tests (94 more): eight failed. Fixed:
  - test-cgroup-setup: a process moved into a cgroup with a child cgroup was EBUSY; Linux refuses only where controllers are on for the children (subtree_control, cgroup_migrate_vet_dst). cgrouptest checks it.
  - test-resolved-link: NETLINK_USERSOCK (netlink family 2) refused; now as Linux: between programs, to a port or to groups (CAP_NET_ADMIN's), within the network namespace, not back to the sender; port 0 (the kernel) ECONNREFUSED, after the groups had it. usersocktest (new; passes on Linux as root).
  Open (features, each its own step): test-fiemap (FS_IOC_FIEMAP), test-reread-partition-table and test-loop-util (loop partition scanning, BLKRRPART), test-netlink (genl controller's notify group), test-sd-device (an enumerator re-scan: 2 devices gone), test-fstab-generator.sh (timed out at 60 s; may just be slow).
- 2026-12-13 (4): the third quarter (94 more): two failed. test-sysusers.sh hung: an anonymous pipe reopened through /proc/<pid>/fd waited for a writer as a named FIFO does (bash's <(echo hi): the writer gone before cat opened /dev/fd/63, so the open never returned). Now as Linux's fifo_open (!is_pipe): no wait for an anonymous pipe; its data, then end of file. accesstest checks it. test-dlopen-so: the image has no libapparmor (not the kernel's).
- 2026-12-13: the last quarter (94): test-fiber-ops failed on F_SETPIPE_SZ (we had none: pipes fixed at 64 KiB); now F_GETPIPE_SZ/F_SETPIPE_SZ, a pipe's size a power of two of pages up to 64 KiB (more: EPERM, as a user past pipe-max-size; under its fill: EBUSY); pipesztest (ok on Linux), test-fiber-ops passes. Left: test-execute (timed out at 600 s; many services, not looked at), test-namespace (the userns capability model, as test-namespace-util), test-fd-util (Linux's quirk: after a bind mount on /, '/..' steps into the new mount while '/' stays the old root; not copied).
- 2026-12-17: loop partitions (test-reread-partition-table passes; was ENOTTY). A loop with LO_FLAGS_PARTSCAN (LOOP_CONFIGURE, SET_FD then SET_STATUS64) scans its table: loopNpM as 259:(N*16+M), Linux's extended numbers (a loop has no minors of its own for them); LOOP_CLR_FD takes them away; without PARTSCAN, BLKRRPART and BLKPG are EINVAL, as Linux's GENHD_FL_NO_PART. BLKPG (add, del, resize: what sfdisk, parted and systemd's reread_partition_table use): a taken number or an overlap is EBUSY, unaligned EINVAL, an absent one ENXIO, a moved start on resize EINVAL; an open or mounted partition is EBUSY for BLKPG del and BLKRRPART (each block device now counts its open descriptors; a partition's opens hold its loop against autoclear and LOOP_CLR_FD). /sys: a partition's directory is now under its disk's (devices/virtual/block/DISK/PART, as Linux's: sd-device finds a disk's partitions there), its files made when read (dev, uevent with DEVTYPE and PARTN, size, start, partition, ro), with class/block and dev/block links, made and removed after boot with add/remove uevents (a change on resize); disks gain partscan, ext_range and loop/partscan. user/partscantest (quick list): ok on gcc and pxx; blktest, looptest, blkcachetest, devhosttest, ueventtest pass. test-blockdev-util and test-loopback pass. test-loop-util now stops at loop block size 4096 (LOOP_SET_BLOCK_SIZE, LOOP_CONFIGURE's block_size: only 512 for now), next.
- 2026-12-17 (2): loop logical block sizes: LOOP_CONFIGURE's block_size and LOOP_SET_BLOCK_SIZE take a power of two from 512 to 4096 (else EINVAL; a mounted loop or a held partition EBUSY); BLKSSZGET/BLKPBSZGET/BLKIOMIN and queue/*_block_size say it, the size is whole blocks, and a partition table is read in those blocks (an MBR's or GPT's numbers times 8 at 4096; BLKPG wants that alignment); back to 512 at LOOP_CLR_FD. partscantest checks it (gcc, pxx). test-loop-util passes (its mkfs part skips: the Arch image has no mkfs.vfat/mkfs.ext4); test-reread-partition-table still passes. Next of the open list: test-sd-device (test_sd_device_enumerator_filter_subsystem_trial_many).
- 2026-12-17 (3): test-sd-device passes. Its re-scan by subsystem lost /sys/class/dmi and /sys/class/dmi/id: the DMI id files were a plain directory under class/, which sd-device's full scan takes as a device and a scan by subsystem never finds. Now as Linux's: devices/virtual/dmi/id (the same files, plus modalias and a uevent with MODALIAS=dmi:bvn..:svn..:pn..: for udev's hwdb), subsystem -> class/dmi, class/dmi/id a link to it. udevadm info /sys/class/dmi/id: P: /devices/virtual/dmi/id, U: dmi.
- 2026-12-17 (4): test-netlink passes (its dummy-interface part skips, as on a kernel without the module). nlctrl's family now lists its multicast group "notify" (id 0x10, as Linux's; nothing is sent to it, as no family comes or goes here): sd_genl_add_match was ENOENT. Links now carry IFLA_CARRIER, IFLA_GROUP, IFLA_NUM_TX_QUEUES and IFLA_NUM_RX_QUEUES. genltest checks the group and joins it.
- 2026-12-17 (5): FS_IOC_FIEMAP (test-fiemap passes; filefrag -v works): a new filesystem op, ext2/3/4's from its block map (indirect blocks and extents alike, written back first): runs of blocks next to each other in the file and on the disk, FIEMAP_EXTENT_LAST on the file's last, fm_extent_count 0 counts them, unknown flags EBADR with them handed back; tmpfs and the rest EOPNOTSUPP, FIBMAP EINVAL. user/fiemaptest (quick list; on ext4 in the systemd image: two extents, their bytes read from the device at their physical offsets are the file's; on tmpfs EOPNOTSUPP), gcc and pxx. Of the open list only test-fstab-generator.sh is left (a swap from the command line in an initrd: its expected output differs; not looked at yet).
- 2026-12-17 (6): test-fstab-generator.sh's one failure (test-20-swap-from-cmdline): "Swap not supported, ignoring swap entry": the generator looks for /proc/swaps, and the kernel has no swap (as Linux without CONFIG_SWAP, where the same test fails the same way). Not a bug to fix here: swap is a feature of its own, undecided by the owner (0067's S4 note). With it, the 12-13 open list is done: loop partitions, BLKPG, loop block sizes, the sd-device re-scan, genl's notify group and FIEMAP all pass.
- 2026-12-22: GNOME boot on 7631f29 (rainyday-userspace): no failed unit, the gdm login screen drawn. /sys/class/tty/console/active (systemd-getty-generator's 'Failed to get active kernel consoles'): tty0, as Linux without console= (the serial ports show the VT consoles here); vttest checks it. rtkit: not reproduced on a second boot (the KMS thread made nice -15, pipewire RT 20: SCHED_RR, nice and its capability drop work); the first boot's activation timeout (25 s) taken as load, watched for. Left as is: bpf for networkd's sysctl monitor (ENOSYS), modules-load's crypto_user (no modules).
- 2026-12-23: test-execute passes whole on 3c1f774 (143 tests under the user and the system manager, about 3 minutes on seven): the 600 s timeout of 12-13 was no standing hang; its cause was not looked for.
- 2026-12-23: all 376 of systemd's unit tests on afe935e: 9 fail. Fixed: test-seccomp (syncfs of a bad descriptor succeeded; now EBADF, misctest). Ours, left: test-umask-util (/proc/PID/status has no Umask line: procfs, the kernel session's); test-fd-util (a mount over /: here / is always the topmost mount for every process without a chroot, on Linux they stay below it until chroot("."), and only .. at the root goes onto it; fs_root_path's design, a step of its own if anything needs it). Known or not the kernel's: test-namespace and test-namespace-util (ids in a user namespace are not translated; no capabilities on joining one), test-fstab-generator (no swap), test-dlopen-so (no libapparmor in the image), test-nss-hosts and test-nss-users (want to be run by their path).
- 2026-12-24: 12-24: test-umask-util's Umask line came in 6a03ea3b, after that run (afe935e): fixed. test-namespace(-util) needs real ID translation in user namespaces (ns.c maps only N N count, the privileged only), and capabilities on joining one: unprivileged user namespaces are a well-known attack surface, so that is the owner's decision (assurance goal), not taken here.
- 2026-12-24: systemd's limits on units tried with the new controllers (tools/systemdlimits-guest.sh): MemoryMax=, CPUQuota=, TasksMax= work; the device rules did not (0206: fixed, IPAddressDeny= and IPAccounting= with them); ping of an IPv6 address failed for want of IPV6_RECVERR (added). Without effect: RestrictNetworkInterfaces=, SocketBindDeny= (they need BTF programs)
- 2026-12-24: socket timeouts (SO_RCVTIMEO, SO_SNDTIMEO) did nothing: ping hung between packets; done (socktimeotest). More options like that: the ticket 'Socket options taken and ignored'
- 2026-12-24: sysctls a server or a container sets, each a network namespace's own: net.ipv4.ip_unprivileged_port_start (Docker sets 0: a container's ordinary user may bind port 80; it was EACCES), ip_local_port_range (49152-65535 unless set; none left: bind EADDRINUSE, sendto and connect EAGAIN, where port 0 was used), tcp_keepalive_time, _intvl, _probes, net.core.somaxconn (128 at most: more is EOPNOTSUPP, each connection not yet accepted has 512 KiB of buffers). sysctltest, dockercheck-guest.sh. Left: kernel.core_pattern (no core dumps here), promote_secondaries, vm.max_map_count is not changed.
- 2026-12-24: 12-24: owner's decision (with the kernel session): no real user namespaces. They stay privileged only, ids mapped as they are, no capabilities gained: translation and a root inside a namespace would expose a large part of the kernel to fake root, a known attack surface, for little (systemd's test-namespace and test-namespace-util, systemd-nspawn --private-users, rootless podman and Docker). Those two tests count as expected failures, not bugs. Instead: browsers and Flatpak sandbox through seccomp and Landlock (and setuid bubblewrap); untrusted containers run in a VM each (KVM's isolation, not namespace code). If a browser's sandbox needs more, a sandbox-only namespace that only takes away (an empty network namespace, a pid namespace, chroot to an empty directory, nothing granted): a ticket of its own (0209).
- 2026-12-24: fs.inotify.max_user_watches, max_user_instances and max_queued_events, root's to set (Docker hosts and IDEs raise them), counted by user as Linux: the one who made the instance. It was 8192 watches for all users together (one user could take them all), and instances had no bound. Defaults: a watch for each 16 KiB of memory (8192 to 1048576), 128 instances, 16384 events. Watches are found by inode in a hash that grows: an event walked every watch there was. /proc/PID/fdinfo lists an instance's watches. inotest (two users at their limits at once, the queue's overflow); it passes on Linux too but for the limits, which need root. gcc, pxx, clang.
- 2026-12-24: promote_secondaries (systemd's sysctl.d sets it) and FRA_PROTOCOL are there: ticket 0210, an interface's IPv4 addresses. Left for networkd: accept_ra's "Permission denied", nexthop objects.
- 2026-12-24: policy rules ask for all that `ip rule` can name but goto, l3mdev and tunnel ids (those refused): from, to, iif, oif, tos, ipproto, sport, dport, uidrange, IPv4 and IPv6; dumped, and deleted by them. As Linux, a source the socket did not choose is not known when its route is looked up. `ip route get` takes from, iif, uid, ipproto and ports. ruletest: the same on Linux 6.18 and here. accept_ra's "Permission denied": networkd is not root; net's sysctls are CAP_NET_ADMIN's to write, as Linux (sysctltest). Left for networkd: nexthop objects.
- 2026-12-24: nexthop objects (net/nexthop.c), networkd's for IPv6 routers: made, replaced (the routes follow), deleted, told, gone with their interface; groups refused (no multipath). IPv6 addresses were never told to rtnetlink's listeners and IPv6 routes went to IPv4's group: told now, when added, usable, run out, deleted. A route's lifetime and src for IPv6 (both taken and dropped before). nexthoptest: the same on Linux 6.18 and here. Not told: lo's own ::1 and 127.0.0.1 when it comes up.
- 2026-12-24: `ip link add ... type vlan` (802.1Q, 802.1ad) and `type dummy` (net/vlan.c), networkd's VLAN= and [NetDev] Kind=dummy; `ip neigh add, change, replace, del` with permanent entries, IPv4 and IPv6; an interface set down forgets its neighbours. vlantest: the same on Linux 6.18 and here. Refused: a VLAN on a VLAN, priority maps, GVRP, loose binding, proxy ARP, a bridge's fdb by hand. /sys/class/net/X/mtu showed 1500 whatever was set, iflink always the interface's own number: both right now.
- 2026-12-24: a route's mtu, advmss and hoplimit (networkd's MTUBytes=, dhcpcd's mtu) were taken and dropped: they count now, IPv4 and IPv6, and are shown; IP_MTU always said 1500, says the path's; IPV6_MTU is new. What no route here can do is refused where it was dropped: several gateways (RTA_MULTIPATH), tunnels (RTA_ENCAP), a TOS or a source of its own, realms, other metrics. routemtutest: the same on Linux 6.18 and here.
- 2026-12-24: core dumps: done as 0213 (kernel.core_pattern, systemd-coredump, coredumpctl).
- 2026-12-25: GNOME boot regression since 8c8b93a6 (0206's device programs), bisected on seven: systemd now enforces logind's DeviceAllow=char-drm, looked up by name in /proc/devices, which had no '226 drm'; logind's open of /dev/dri/card0 was refused (TakeDevice EPERM, gnome-shell 'No GPUs found', gdm looping). /proc/devices now lists every major served (2e796674; misctest). Boot whole again; systemctl freeze/thaw of user@60578.service works (cgroup.freeze, 0215): frozen 1, running, the shell lives on. The GNOME image for seven is at seven:testing/projects/rainyday/gnome/ (sd.img, drmhost).
