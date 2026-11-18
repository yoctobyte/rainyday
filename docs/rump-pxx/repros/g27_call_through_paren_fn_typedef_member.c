/* net/if_llatbl.h lla_lookup (27 network files): the member's type is a
 * parenthesised function typedef (g07, which now declares fine); the CALL
 * through it fails with "expected ')'". */
struct t; struct e;
typedef struct e *(lk_t)(struct t *, unsigned flags, const void *a);
struct t { lk_t *lk; };
struct e *f(struct t *t, const void *a) { return (t->lk(t, 0, a)); }
