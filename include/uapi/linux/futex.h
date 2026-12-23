/* Rainyday uapi: <linux/futex.h>, for programs built where Linux's headers are
   not (ticket 0174: drivers/gpu built on the machine by pxx alone). Numbers are
   Linux's (facts of its ABI, see PROVENANCE.md); the words are ours. Only what
   our own programs there use. */
#ifndef RAINYDAY_UAPI_LINUX_FUTEX_H
#define RAINYDAY_UAPI_LINUX_FUTEX_H

#define FUTEX_WAIT              0
#define FUTEX_WAKE              1
#define FUTEX_PRIVATE_FLAG      128             /* never shared between processes */
#define FUTEX_WAIT_PRIVATE      (FUTEX_WAIT | FUTEX_PRIVATE_FLAG)
#define FUTEX_WAKE_PRIVATE      (FUTEX_WAKE | FUTEX_PRIVATE_FLAG)

#endif
