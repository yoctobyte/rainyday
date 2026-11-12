/* Gibux: process creation and exit. One process for now, no scheduler. */
#include "proc.h"
#include "mm.h"
#include "fs.h"
#include "kprintf.h"
#include "panic.h"
#include "lib/string.h"
#include "arch/x86_64/trap.h"
#include "arch/x86_64/layout.h"

static struct proc init_proc;
static char init_kstack[KSTACK_SIZE] __attribute__((aligned(16)));
struct proc *current;

static char *const init_envp[] = { "PATH=/bin", "HOME=/", "TERM=vt100", 0 };

void proc_start_init(const char *path, char *const argv[], const char *cwd)
{
    struct proc *p = &init_proc;
    p->pid = 1;
    p->pml4 = vm_create();
    if (!p->pml4)
        panic("init: out of memory");
    p->kstack_top = (uint64_t)(init_kstack + KSTACK_SIZE);
    p->cwd = fs_root();
    if (cwd && fs_lookup(fs_root(), cwd, &p->cwd) < 0)
        panic("init: no such working directory");
    p->files[0] = file_console();
    p->files[1] = file_console();
    p->files[2] = file_console();

    struct inode *ip;
    if (fs_lookup(p->cwd, path, &ip) < 0) {
        kprintf("gibux: init: %s: not found\n", path);
        panic("no init program");
    }
    current = p;
    vm_switch(p->pml4);
    cpu_set_kernel_stack(p->kstack_top);

    uint64_t entry, user_rsp;
    int r = elf_exec(p, ip, argv, init_envp, &entry, &user_rsp);
    if (r < 0) {
        kprintf("gibux: init: %s: cannot execute (error %d)\n", path, -r);
        panic("no init program");
    }

    struct trapframe *tf = (struct trapframe *)(p->kstack_top - sizeof *tf);
    memset(tf, 0, sizeof *tf);
    tf->rip = entry;
    tf->cs = USER_CS;
    tf->rflags = 0x202;                 /* IF */
    tf->rsp = user_rsp;
    tf->ss = USER_DS;
    kprintf("gibux: starting %s (pid 1)\n", path);
    trap_return(tf);
}

void proc_exit(int status)
{
    struct proc *p = current;
    kprintf("gibux: pid %d exited with status %d\n", p->pid, status);
    for (int i = 0; i < NFILE; i++)
        if (p->files[i]) {
            file_close(p->files[i]);
            p->files[i] = 0;
        }
    /* free the user half from the kernel's own page tables */
    vm_switch(vm_kernel_pml4());
    vm_destroy(p->pml4);
    uvm_free_all(p);
    current = 0;
    kernel_shutdown(status);
}
