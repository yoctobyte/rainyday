/* confine: a driver process giving up root once it holds its device: an
   empty root in a mount namespace of its own, the user's ids, no new
   privileges, and a seccomp filter that lets through only the system
   calls it names (anything else fails with EPERM; another architecture's
   calls kill it; tgkill, when named, reaches only its own threads, so
   instances of a driver sharing a user cannot signal each other). */
#ifndef CONFINE_H
#define CONFINE_H

#include <sys/types.h>

/* USER: a name in /etc/passwd, or UID[:GID]; -1 if neither */
int confine_user_ids(const char *user, uid_t *uid, gid_t *gid);

/* the filter: the n system call numbers in allowed (x86-64's), for all
   of the process's threads; -1 and errno set if it could not be installed */
int confine_syscalls(const int *allowed, int n);

/* the calling thread's root and working directory: an empty read-only
   tmpfs, in a mount namespace of its own (needs root); -1 and errno set */
int confine_empty_root(void);

/* all, in order: the empty root, become user (no supplementary groups),
   no new privileges, then the filter; -1 with a message on stderr
   (prefixed with who) on failure. Everything the driver needs from the
   filesystem is opened before. */
int confine_become(const char *who, const char *user, const int *allowed, int n);

/* a root of its own like confine_empty_root's, but with these paths in it
   (bind mounts, each where it was): rw writable, ro read-only, each list
   ending with 0; the rest read-only and empty. For a driver that opens
   what it drives as it comes (usbhid -b: /dev/bus/usb). -1, errno set */
int confine_root_with(const char *const *rw, const char *const *ro);

/* every capability gone (the bounding set too), the ids kept: root that
   may open only what root owns, and change nothing else; with no new
   privileges, so that nothing gets them back */
int confine_drop_caps(void);

#endif
