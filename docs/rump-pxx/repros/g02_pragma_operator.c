/* NetBSD sys/cdefs.h: __BEGIN_PUBLIC_DECLS */
#define BEGIN_PUBLIC _Pragma("GCC visibility push(default)")
#define END_PUBLIC _Pragma("GCC visibility pop")
BEGIN_PUBLIC
int x;
END_PUBLIC
