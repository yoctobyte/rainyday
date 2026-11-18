/* --freestanding: &arr[sizeof arr / sizeof arr[0]] (one past the end, the
   NetBSD __arraycount idiom in struct domain) in a static initialiser:
   "initialiser is not a constant ... (AST node kind 35)". 7 files of F2:
   in_proto.c, in6_proto.c, if_arp.c, link_proto.c, mpls_proto.c,
   rtsock.c, rtsock_50.c. */
struct protosw { int pr_type; };
static const struct protosw inetsw[] = { { 1 }, { 2 }, { 3 } };
struct domain { const struct protosw *dom_protosw, *dom_protoswNPROTOSW; };
struct domain inetdomain = {
	.dom_protosw = inetsw,
	.dom_protoswNPROTOSW = &inetsw[sizeof(inetsw) / sizeof(inetsw[0])],
};
