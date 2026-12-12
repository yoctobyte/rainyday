---
id: 0121
type: bug
area: fs
prio: 3
parent: 
blocked-by:
owner:
created: 2026-12-12
summary: /proc fd magic links of sockets and pipes followed by text, so stat fails; Linux resolves them to the inode
---

# 0121 stat() of /proc/PID/fd/N fails (ENOENT) for a socket or pipe: Linux gives its inode (S_ISSOCK/S_ISFIFO)

A process inspecting another's fds (NOT, lsof, systemd, ls -l /proc/self/fd style tools) stat()s /proc/PID/fd/N. On Linux a socket's or pipe's link resolves to its inode; here it gives ENOENT.

Done when: stat(/proc/self/fd/N) of a socket gives S_ISSOCK and of a pipe S_ISFIFO; open() of a pipe's link opens that pipe; a socket's open gives ENXIO, as on Linux.

## Log

- 2026-12-12: opened.
- 2026-12-12: Found by userspace (0120), 12-12. kernel/fs/procfs.c fd_magic follows a fd link by its text unless the file has no name left. A socket's text is "socket:[N]" and a pipe's (without an inode) "pipe:[N]": no such path, so stat()/open() of /proc/PID/fd/N give ENOENT. On Linux the magic link goes to the inode itself (stat: S_ISSOCK/S_ISFIFO; open of a pipe's link works and is a common trick; a socket's open gives ENXIO). Seen: NOT's fd_device_type stat()s the client's /proc fd, got ENOENT for not-gpu's socketpair and took it for the console, so it ran OEM->UTF-8 over the bytes: the vtest stream was corrupted. NOT now reads the link's name when stat fails (no kernel dependency), so nothing in userspace waits on this. Proposed: in fd_magic, sockets and pipes resolve to their own inode, like unlinked files do.
- 2026-12-12: open -> done. fixed: a pipe's or socket's /proc/PID/fd/N, followed, is an inode of its own per descriptor (S_IFIFO 0600 / S_IFSOCK 0777, st_ino the pipe:[N]/socket:[N] number, the process's uid), as Linux's pipefs/sockfs; opened, a pipe's joins the same pipe (as /dev/stdin in a pipeline), a socket's is ENXIO. user/accesstest checks stat, the open and ENXIO.
