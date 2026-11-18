/* net/if_spppsubr.c SPPP_LOG: a GNU named variadic macro (args...) with
 * ##args, called with no variadic arguments: "undeclared identifier 'args'" */
void log(int, const char *, ...);
#define LOG(lvl, fmt, args...) log((lvl), fmt, ##args)
void f(void) { LOG(1, "no args\n"); LOG(2, "%d\n", 3); }
