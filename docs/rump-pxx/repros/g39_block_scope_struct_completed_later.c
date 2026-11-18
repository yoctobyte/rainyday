/* A struct first named (by pointer) inside a function, then defined in
   the same block: the pointer's member access finds it INCOMPLETE ("taken
   from an INCOMPLETE type"). C: the tag declared in the block is the one
   the later definition completes. kern_module.c (module_autoload's
   pend_stack, SLIST_HEAD(pend_head, pend_entry)). 1 file of F2. */
struct pending_t;
int f(struct pending_t *pending)
{
	static struct pend_head { struct pend_entry *slh_first; } pend_stack;
	struct pend_entry {
		struct { struct pend_entry *sle_next; } pe_entry;
		struct pending_t *pe_pending;
	} my;
	if (pend_stack.slh_first != 0)
		pending = pend_stack.slh_first->pe_pending;
	my.pe_pending = pending;
	pend_stack.slh_first = &my;
	return pending != 0;
}
