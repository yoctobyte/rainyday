/* nouveau (drivers/gpu): linux/maple_tree.h, the part nouveau's VM_BIND
   regions use (nouveau_uvmm.c): a set of disjoint ranges [index, last],
   here a sorted list (a client has few regions). The caller locks
   (MT_FLAGS_LOCK_EXTERN, its mutex). */
#ifndef RD_NV_LINUX_MAPLE_TREE_H
#define RD_NV_LINUX_MAPLE_TREE_H
#include <linux/types.h>
#include <linux/slab.h>
#include <linux/kernel.h>

#define MT_FLAGS_LOCK_EXTERN	0x300

struct rd_mt_node {
	struct rd_mt_node *next;
	unsigned long index, last;
	void *entry;
};

struct maple_tree {
	struct rd_mt_node *head;
	unsigned int flags;
};

struct ma_state {
	struct maple_tree *tree;
	unsigned long index, last;
	unsigned long from;             /* mas_find's next start */
	int started;
};

#define MA_STATE(name, mt, first, end) \
	struct ma_state name = { .tree = (mt), .index = (first), .last = (end), .from = (first), .started = 0 }

static inline void mt_init_flags(struct maple_tree *mt, unsigned int flags) { mt->head = NULL; mt->flags = flags; }
#define mt_set_external_lock(mt, lock) do { (void)(mt); (void)(lock); } while (0)
static inline bool mtree_empty(const struct maple_tree *mt) { return mt->head == NULL; }
static inline void __mt_destroy(struct maple_tree *mt)
{
	struct rd_mt_node *n, *next;
	for (n = mt->head; n; n = next) { next = n->next; kfree(n); }
	mt->head = NULL;
}

/* the entry at mas->index (its range in index, last), or NULL (the gap's
   range in index, last) */
static inline void *mas_walk(struct ma_state *mas)
{
	unsigned long lo = 0;
	struct rd_mt_node *n;
	for (n = mas->tree->head; n; n = n->next) {
		if (mas->index < n->index) {
			mas->index = lo;
			mas->last = n->index - 1;
			return NULL;
		}
		if (mas->index <= n->last) {
			mas->index = n->index;
			mas->last = n->last;
			return n->entry;
		}
		lo = n->last + 1;
	}
	mas->index = lo;
	mas->last = ULONG_MAX;
	return NULL;
}

/* entry over [index, last], which must be free */
static inline int mas_store_gfp(struct ma_state *mas, void *entry, gfp_t gfp)
{
	struct rd_mt_node **pp = &mas->tree->head, *n = kmalloc(sizeof(*n), gfp);
	if (!n)
		return -ENOMEM;
	n->index = mas->index;
	n->last = mas->last;
	n->entry = entry;
	while (*pp && (*pp)->index < n->index)
		pp = &(*pp)->next;
	n->next = *pp;
	*pp = n;
	return 0;
}

/* removes the entry over mas->index; returns it */
static inline void *mas_erase(struct ma_state *mas)
{
	struct rd_mt_node **pp, *n;
	for (pp = &mas->tree->head; (n = *pp); pp = &n->next)
		if (n->index <= mas->index && mas->index <= n->last) {
			void *e = n->entry;
			*pp = n->next;
			kfree(n);
			return e;
		}
	return NULL;
}

/* the first entry ending at or after the start (mas->index, then just
   past the one found last) and beginning at or before max */
static inline void *mas_find(struct ma_state *mas, unsigned long max)
{
	struct rd_mt_node *n;
	unsigned long from = mas->started ? mas->from : mas->index;
	if (mas->started && mas->from == 0)
		return NULL;            /* (the last one ended at ULONG_MAX) */
	for (n = mas->tree->head; n; n = n->next)
		if (n->last >= from) {
			if (n->index > max)
				return NULL;
			mas->index = n->index;
			mas->last = n->last;
			mas->from = n->last + 1;
			mas->started = 1;
			return n->entry;
		}
	return NULL;
}

#define mas_for_each(mas, entry, max) \
	while (((entry) = mas_find((mas), (max))) != NULL)
#endif
