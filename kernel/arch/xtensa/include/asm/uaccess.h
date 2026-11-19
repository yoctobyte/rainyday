/* Rainyday Xtensa: user memory is plain memory, checked by range (no MMU,
   nothing faults): read and write hand the user's buffer straight down,
   with no kernel buffer and no second copy (syscall.c, ticket 0024) */
#ifndef ASM_UACCESS_H
#define ASM_UACCESS_H
#define UACCESS_DIRECT 1
#endif
