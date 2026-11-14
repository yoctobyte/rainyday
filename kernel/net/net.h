/* Gibux: networking. One Ethernet interface (virtio-net), IPv4 with ARP,
   ICMP echo, UDP and TCP, and BSD sockets on top. Packets are handled in the
   receive interrupt; the kernel runs with interrupts off, so there is no
   locking. */
#ifndef GIBUX_NET_H
#define GIBUX_NET_H

#include <stdint.h>
#include "config.h"
#include <stddef.h>

#define ETH_MTU   1500
#define ETH_HLEN  14
#define ETH_P_IP  0x0800
#define ETH_P_ARP 0x0806

#define IPPROTO_ICMP 1
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17

/* byte order */
static inline uint16_t htons(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static inline uint16_t ntohs(uint16_t v) { return htons(v); }
static inline uint32_t htonl(uint32_t v)
{
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
}
static inline uint32_t ntohl(uint32_t v) { return htonl(v); }

#define IP4(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

struct netif {
    uint8_t mac[6];
    uint32_t ip, mask, gw, dns;  /* host byte order */
    int present;                 /* a network card was found */
    int up;
    /* lo, as on Linux: down and without an address until init brings it
       up; up, it gets 127.0.0.1/8 unless it has an address */
    int lo_up, lo_addr;
    uint64_t rx_packets, tx_packets, rx_bytes, tx_bytes;
    int (*send)(const void *frame, size_t len);    /* the card's driver */
};

extern struct netif netif;

/* the drivers: each fills in netif (mac, send) for the card it found */
#ifdef CONFIG_VIRTIO
int virtio_net_init(void);
#else
static inline int virtio_net_init(void) { return -1; }   /* (no such card) */
#endif
#ifdef CONFIG_E1000
int e1000_init(void);
#else
static inline int e1000_init(void) { return -1; }   /* (no such card) */
#endif

/* the stack (net.c) */
void net_init(void);
int loopback_ok(void);                                   /* lo is up, with 127.0.0.1 */
void lo_set_up(int up);
void net_rx(const uint8_t *frame, size_t len);          /* from the driver */
void net_rx_ip_local(const uint8_t *pkt, size_t len);   /* an IPv4 packet for us */
/* addresses in host order; src 0: the interface's (or 127.0.0.1 to loopback) */
int ip_send(uint32_t src, uint32_t dst, uint8_t proto, const void *payload, size_t len);
uint16_t inet_checksum(const void *data, size_t len, uint32_t initial);
uint32_t pseudo_sum(uint32_t src, uint32_t dst, uint8_t proto, uint16_t len);
void net_timer(void);                                    /* every tick */
int eth_output(const uint8_t *frame, size_t len);        /* a whole frame, to the card */
/* a whole IPv4 packet (IP_HDRINCL): length, checksum and a 0 id or source
   are filled in; it goes to its header's destination, else dst */
int ip_send_packet(uint8_t *pkt, size_t len, uint32_t dst);

/* UDP and TCP (udp.c, tcp.c), called by the stack */
void udp_rx(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len);
void tcp_rx(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len);
void icmp_rx_reply(uint32_t src, const uint8_t *msg, size_t len);
void tcp_timer(void);

#endif
