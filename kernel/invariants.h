/* Rainyday: the core's invariants, checked as it runs (mm/invariants.c,
   the unit CONFIG_INVARIANTS; ticket 0054). invariants=N on the command
   line: every Nth return to user mode looks at everything, and panics
   with what broke. Off (the unit left out, or N 0): nothing. */
#ifndef RAINYDAY_INVARIANTS_H
#define RAINYDAY_INVARIANTS_H

#include "config.h"

#ifdef CONFIG_INVARIANTS
extern int invariants_every;
void invariants_tick(void);
int invariants_param(const char *v);    /* N; -1: not a number */
static inline void invariants_check(void)
{
    if (invariants_every)
        invariants_tick();
}
#else
static inline void invariants_check(void) {}
static inline int invariants_param(const char *v)
{
    (void)v;
    return -1;
}
#endif

#endif
