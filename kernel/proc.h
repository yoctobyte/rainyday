/* Gibux: processes. */
#ifndef GIBUX_PROC_H
#define GIBUX_PROC_H

#include <stdint.h>
#include <stddef.h>

#define KSTACK_SIZE (16 * 1024)
#define NFILE       64

#define PROT_READ   1
#define PROT_WRITE  2
#define PROT_EXEC   4

struct vma {
    uint64_t start, end;        /* page-aligned, end exclusive */
    int prot;
    struct vma *next;
};

struct file;
struct inode;

struct proc {
    int pid;
    uint64_t pml4;              /* physical */
    uint64_t kstack_top;        /* kernel virtual */
    struct vma *vmas;
    struct vma *heap;           /* the brk region, grown by brk() */
    uint64_t brk;
    uint64_t mmap_next;         /* anonymous mmaps are placed below this (top-down) */
    struct file *files[NFILE];
    struct inode *cwd;
};

extern struct proc *current;

/* user memory (mm/uvm.c) */
struct vma *uvm_new(struct proc *p, uint64_t start, uint64_t end, int prot);  /* may be empty */
int uvm_add(struct proc *p, uint64_t start, uint64_t end, int prot);
struct vma *uvm_find(struct proc *p, uint64_t va);
int uvm_fault(struct proc *p, uint64_t va, int write);
int uvm_range_ok(struct proc *p, uint64_t va, uint64_t n);
int uvm_string_ok(struct proc *p, uint64_t va, uint64_t max);
int uvm_remove(struct proc *p, uint64_t lo, uint64_t hi);
void uvm_free_all(struct proc *p);

/* Load the static ELF64 executable ip into p's (empty) address space and
   build the initial stack. Fills in the entry point and the stack pointer. */
int elf_exec(struct proc *p, struct inode *ip, char *const argv[], char *const envp[],
             uint64_t *entry, uint64_t *user_rsp);

/* Create the first process running path (cwd is its working directory). */
void proc_start_init(const char *path, char *const argv[], const char *cwd)
    __attribute__((noreturn));

void proc_exit(int status) __attribute__((noreturn));

/* Called with the exit status when the last process is gone. */
void kernel_shutdown(int status) __attribute__((noreturn));

#endif
