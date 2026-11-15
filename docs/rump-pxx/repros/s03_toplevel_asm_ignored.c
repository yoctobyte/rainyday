/* sys/cdefs_elf.h __strong_alias uses file-scope asm(".global a; a = b").
 * CHECK: nm shows myfunc undefined and alias2 absent */
__asm(".globl myfunc\nmyfunc:\n movl $42,%eax\n ret\n");
int myfunc(void);
int real(void) { return 1; }
__asm(".weak alias2\n.set alias2, real");
int f(void) { return myfunc(); }
