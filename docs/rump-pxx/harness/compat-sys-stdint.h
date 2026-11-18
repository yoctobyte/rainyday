/* buildrump compat (restored 2026-11-18): librumpuser builds hosted and
   takes the host's <stdint.h>; everything else (compat/include is on every
   command line) gets NetBSD's own sys/stdint.h, as it did before this
   directory had one */
#ifdef LIBRUMPUSER
#include <stdint.h>
#else
#include "$R/netbsd/sys/sys/stdint.h"
#endif
