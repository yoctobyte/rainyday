/* __RENAME(x) = __asm(x): CHECK nm shows foo, gcc shows bar */
int foo(int) __asm("bar");
int foo(int x) { return x + 1; }
