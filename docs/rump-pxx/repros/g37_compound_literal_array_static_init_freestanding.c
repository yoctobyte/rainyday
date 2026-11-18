/* --freestanding: a member initialised with a cast of an array compound
   literal, (const void *)(const unsigned char[]){ ... }: "initialiser is
   not a constant (AST node kind 39)". nist_hash_drbg.c (1 file). */
struct hvec { unsigned hv_len; const void *hv_base; };
static const struct hvec kat_personalization = {
	.hv_len = 4,
	.hv_base = (const void *)(const unsigned char[]) { 0x40, 0x41, 0x42, 0x43 },
};
const struct hvec *kat(void) { return &kat_personalization; }
