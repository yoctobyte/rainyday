/* compile with --freestanding: kern/vers.c (header declares extern const char ostype[];)
 * "needs run-time initialisation" -- without the extern line it compiles */
extern const char ostype[];
const char ostype[] = "NetBSD";
