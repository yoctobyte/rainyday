/* confine: a driver process giving up root once it holds its device: the
   user's ids, no new privileges, and a seccomp filter that lets through
   only the system calls it names (anything else fails with EPERM; another
   architecture's calls kill it). */
#ifndef CONFINE_H
#define CONFINE_H

#include <sys/types.h>

/* USER: a name in /etc/passwd, or UID[:GID]; -1 if neither */
int confine_user_ids(const char *user, uid_t *uid, gid_t *gid);

/* the filter: the n system call numbers in allowed (x86-64's), for all
   of the process's threads; -1 and errno set if it could not be installed */
int confine_syscalls(const int *allowed, int n);

/* both, in order: become user (no supplementary groups), no new
   privileges, then the filter; -1 with a message on stderr (prefixed
   with who) on failure */
int confine_become(const char *who, const char *user, const int *allowed, int n);

#endif
