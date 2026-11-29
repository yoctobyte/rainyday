/* Rainyday: the kernel's self-tests (ktest.c). */
#ifndef RAINYDAY_KTEST_H
#define RAINYDAY_KTEST_H
void ktest_param(const char *name);     /* ktest=NAME */
void ktest_start(void);                 /* once init runs */
#endif
