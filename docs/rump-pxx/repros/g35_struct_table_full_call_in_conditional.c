/* pxx 066259624a: once a translation unit has declared about 2030
   struct/union tags (named, anonymous or forward), a call through a
   function-pointer member of a later struct inside ?: no longer parses:
   "expected ':'" at cip->fn(1). With 100 tags in front it compiles.
   The same call outside ?: compiles. Real case: ieee80211_crypto.h
   (ieee80211_crypto_demic) in sys/compat/common/if_43.c, a file of
   ~4800 tags (syscallargs.h alone has thousands of anonymous structs).
   The 2100 forward declarations below come from the macros. */
#define F1(n) struct f##n;
#define F10(n) F1(n##0) F1(n##1) F1(n##2) F1(n##3) F1(n##4) F1(n##5) F1(n##6) F1(n##7) F1(n##8) F1(n##9)
#define F100(n) F10(n##0) F10(n##1) F10(n##2) F10(n##3) F10(n##4) F10(n##5) F10(n##6) F10(n##7) F10(n##8) F10(n##9)
#define F1000(n) F100(n##0) F100(n##1) F100(n##2) F100(n##3) F100(n##4) F100(n##5) F100(n##6) F100(n##7) F100(n##8) F100(n##9)
F1000(1) F1000(2) F100(30)
struct c { int n; int (*fn)(int); };
int g(const struct c *cip) { return cip->n > 0 ? cip->fn(1) : 1; }
