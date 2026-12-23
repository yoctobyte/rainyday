/* Rainyday: nftables, the IPv4 packet filter (the unit CONFIG_NFTABLES,
   net/nft.c; ticket 0076). Off: netlink.c's NETLINK_NETFILTER answers an
   empty ruleset and refuses every change, and nothing is filtered. */
#ifndef RAINYDAY_NFT_H
#define RAINYDAY_NFT_H

#include <stdint.h>
#include <stddef.h>
#include "config.h"

struct socket;
struct netif;
struct ns;

/* the hooks, as Linux's NF_INET_* */
#define NFT_PREROUTING  0
#define NFT_INPUT       1
#define NFT_FORWARD     2
#define NFT_OUTPUT      3
#define NFT_POSTROUTING 4

#ifdef CONFIG_NFTABLES
/* an IPv4 packet at a hook: 1 to let it go on, 0 dropped. iif, oif:
   interface indexes (lo: 1), 0 for none */
int nft_hook(int hook, uint8_t *ip, size_t len, int iif, int oif);     /* (NAT may rewrite it) */
/* NAT at work (a nat rule, or a binding left): received packets are worked on in a copy */
int nft_nat_on(void);
uint32_t nft_mark(void);
long nft_send(struct socket *s, const char *buf, uint64_t n);  /* the netlink side */
static inline int nft_on(void) { return 1; }
void nft_ns_gone(struct netif *f, struct ns *n);      /* a network namespace ended (net.c) */
/* an IPv6 packet at a hook: the same (ip6 and inet tables) */
int nft_hook6(int hook, const uint8_t *ip, size_t len, int iif, int oif);
#else
static inline int nft_hook(int hook, uint8_t *ip, size_t len, int iif, int oif)
{
    (void)hook; (void)ip; (void)len; (void)iif; (void)oif;
    return 1;
}
static inline int nft_nat_on(void) { return 0; }
static inline uint32_t nft_mark(void) { return 0; }
static inline long nft_send(struct socket *s, const char *buf, uint64_t n)
{
    (void)s; (void)buf;
    return (long)n;
}
static inline int nft_on(void) { return 0; }
static inline void nft_ns_gone(struct netif *f, struct ns *n) { (void)f; (void)n; }
static inline int nft_hook6(int hook, const uint8_t *ip, size_t len, int iif, int oif)
{
    (void)hook; (void)ip; (void)len; (void)iif; (void)oif;
    return 1;
}
#endif

#endif
