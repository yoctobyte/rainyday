/* Rainyday aarch64: user memory is paged and can fault: read and write
   copy their data through a kernel buffer (syscall.c, ticket 0024) */
#ifndef ASM_UACCESS_H
#define ASM_UACCESS_H
#define UACCESS_DIRECT 0
#endif
