/* compile with --freestanding: a static initialiser containing a POINTER CAST is
 * refused ("not a constant this compiler can place in .data", AST node kind 39).
 * Hits NULL (((void *)0)) in every struct initialiser (CFATTACH_DECL, LIST_HEAD_
 * INITIALIZER, quirk tables) and every link-set entry ((const void *)&sym). */
static int x;
static const void *const entry = (const void *)&x;      /* __link_set_make_entry */
static void *p = ((void *)0);                             /* NULL */
struct lh { void *first; };
struct hl { struct lh list; int n; };
static struct hl h = { ((void *)0) };                    /* LIST_HEAD_INITIALIZER */
const void *f(void) { return h.list.first ? entry : p; }
