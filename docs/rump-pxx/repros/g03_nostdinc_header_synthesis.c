/* compile with -nostdinc: a file that declares its own libc-named function
 * makes pxx synthesise #include <netinet/in.h> (or <signal.h>, <string.h>...)
 * from crtl_names.inc; with -nostdinc it is not found, or with kernel -I
 * paths the kernel's own netinet/in.h is pulled in. --system-libs avoids it. */
unsigned int htonl(unsigned int);
unsigned int f(unsigned int x) { return htonl(x); }
