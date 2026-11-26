#ifndef SYSRQ_H
#define SYSRQ_H
/* Magic SysRq (sysrq.c, ticket 0062) */
extern int sysrq_mask;                  /* kernel.sysrq */
void sysrq_handle(int key, int checked);        /* checked: the mask applies */
int sysrq_key(int code, int value);     /* a keyboard's key (Linux code; 0 up, 1 down, 2 repeat): 1 if SysRq's */
int sysrq_serial(int port, int brk, char c);    /* a serial byte (brk: with a BREAK): 1 if SysRq's */
#endif
