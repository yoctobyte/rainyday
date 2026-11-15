/* gcc prints 5; the pxx executable segfaults */
int printf(const char *, ...);
union u { int i; float f; };
int main(void) { union u x = (union u)5; printf("%d\n", x.i); return 0; }
