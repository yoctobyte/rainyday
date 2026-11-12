/* Gibux: processes. Rung 2 runs one. */
#ifndef GIBUX_PROC_H
#define GIBUX_PROC_H

#include <stdint.h>
#include <stddef.h>

#define KSTACK_SIZE (16 * 1024)

struct proc {
    int pid;
    uint64_t pml4;              /* physical */
    uint64_t kstack_top;        /* kernel virtual */
    uint64_t brk_start, brk;    /* the program break */
    uint64_t mmap_next;         /* next address for an anonymous mmap (grows down) */
};

extern struct proc *current;

/* Load a static ELF64 executable from memory into p's address space and
   build the initial stack (argc, argv, envp, auxv). On success fills in the
   entry point and the user stack pointer. */
int elf_exec(struct proc *p, const void *image, size_t size,
             char *const argv[], char *const envp[],
             uint64_t *entry, uint64_t *user_rsp);

/* Create the first process from an executable image and enter it. */
void proc_start_init(const void *image, size_t size, char *const argv[])
    __attribute__((noreturn));

void proc_exit(int status) __attribute__((noreturn));

#endif
