/* sys/cdefs.h __strict_weak_alias (kern_stub.c, pci_stub.c): a static pointer
 * of type __typeof__(function) * initialised with &other under --freestanding:
 * "AST node kind 35". Spelled int (*p)(int) = &def it is accepted. */
int def(int a) { return a; }
int alias(int);
static __typeof__(alias) *weak_alias_alias = &def;
void *g(void) { return (void *)weak_alias_alias; }
