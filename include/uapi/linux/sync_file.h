/* Rainyday uapi: <linux/sync_file.h>, for programs built where Linux's headers
   are not (as futex.h here): asking a fence's descriptor how it stands. Numbers
   and the layout are Linux's (facts of its ABI, see PROVENANCE.md); the words
   are ours. */
#ifndef RAINYDAY_UAPI_LINUX_SYNC_FILE_H
#define RAINYDAY_UAPI_LINUX_SYNC_FILE_H

#include <linux/types.h>
#include <sys/ioctl.h>                  /* _IOWR */

struct sync_file_info {
    char name[32];
    __s32 status;                       /* 1 signaled, 0 not yet, negative an error */
    __u32 flags;
    __u32 num_fences;                   /* in: how many the array holds; out: how many there are */
    __u32 pad;
    __u64 sync_fence_info;              /* the array's address (0: none wanted) */
};

#define SYNC_IOC_FILE_INFO      _IOWR('>', 4, struct sync_file_info)

#endif
