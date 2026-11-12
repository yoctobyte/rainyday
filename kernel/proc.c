/* Gibux: process creation and exit. Rung 2: one process, no scheduler. */
#include "proc.h"
#include "mm.h"
#include "kprintf.h"
#include "panic.h"
#include "lib/string.h"
#include "arch/x86_64/trap.h"
#include "arch/x86_64/layout.h"

static struct proc init_proc;
static char init_kstack[KSTACK_SIZE] __attribute__((aligned(16)));
struct proc *current;

static char *const init_envp[] = { "PATH=/bin", "HOME=/", "TERM=vt100", 0 };

void proc_start_init(const void *image, size_t size, char *const argv[])
{
    struct proc *p = &init_proc;
    p->pid = 1;
    p->pml4 = vm_create();
    if (!p->pml4)
        panic("init: out of memory");
    p->kstack_top = (uint64_t)(init_kstack + KSTACK_SIZE);
    p->mmap_next = USER_STACK_TOP - USER_STACK_SIZE - (1UL << 30);

    uint64_t entry, user_rsp;
    if (elf_exec(p, image, size, argv, init_envp, &entry, &user_rsp) < 0)
        panic("init: cannot load the program");

    current = p;
    vm_switch(p->pml4);
    cpu_set_kernel_stack(p->kstack_top);

    struct trapframe *tf = (struct trapframe *)(p->kstack_top - sizeof *tf);
    memset(tf, 0, sizeof *tf);
    tf->rip = entry;
    tf->cs = USER_CS;
    tf->rflags = 0x202;                 /* IF */
    tf->rsp = user_rsp;
    tf->ss = USER_DS;
    kprintf("gibux: starting %s (pid 1), entry %#lx\n", argv[0], entry);
    trap_return(tf);
}

void proc_exit(int status)
{
    kprintf("gibux: pid %d exited with status %d\n", current->pid, status);
    /* no other process yet: stop the machine, with the status for QEMU */
    machine_halt(status == 0 ? 0x10 : 0x11);
}
