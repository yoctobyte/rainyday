/* sys/cdefs_elf.h __link_set_foreach() expands, inside a function body, to
 * extern decls plus __asm__(".hidden __stop_link_set_x") */
long n(void)
{
	extern int *const __start_x[] __attribute__((__visibility__("hidden")));
	__asm__(".hidden " "__stop_x");
	extern int *const __stop_x[] __attribute__((__weak__)) __attribute__((__visibility__("hidden")));
	return __stop_x - __start_x;
}
