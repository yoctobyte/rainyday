/* Rainyday: IPv4 multicast groups told to the network (IGMP version 2, RFC
   2236): a report when the first socket joins one on an interface, a leave
   when the last goes, reports again when a router or a snooping switch asks
   (it sends the group's packets only where it heard one). Who joined what:
   sockopt.c. Version 3's queries are answered as version 2's, which a
   version 3 querier takes. Answers are not put off by a random time. */
#include "../proc.h"
#include "../lib/string.h"
#include "../ns.h"
#include "net.h"
#include "socket.h"

#define ALL_HOSTS   IP4(224, 0, 0, 1)
#define ALL_ROUTERS IP4(224, 0, 0, 2)

int net_mc_noloop;
static struct net_rate query_rate;

int mc4_joined(uint32_t g, int iif)
{
    if (g == ALL_HOSTS)
        return 1;
    for (struct socket *s = sock_first(); s; s = s->next)
        for (int i = 0; i < 8 && s->domain == AF_INET && s->net == net_now(); i++)
            if (s->mc4[i].g == g && (iif == 1 || s->mc4[i].index == iif))
                return 1;
    return 0;
}

void igmp_tell(uint32_t g, int index, int leave)
{
    struct netdev *d = netdev_by_index(index);
    if (g == ALL_HOSTS || !d || !d->up || !d->ip)
        return;
    uint32_t to = leave ? ALL_ROUTERS : g;
    uint8_t p[32];
    memset(p, 0, sizeof p);
    p[0] = 0x46, p[1] = 0xC0;           /* with the router alert option */
    p[8] = 1, p[9] = 2;                 /* TTL, IGMP */
    for (int i = 0; i < 4; i++) {
        p[12 + i] = (uint8_t)(d->ip >> (24 - 8 * i));
        p[16 + i] = (uint8_t)(to >> (24 - 8 * i));
        p[28 + i] = (uint8_t)(g >> (24 - 8 * i));
    }
    p[20] = 0x94, p[21] = 4;
    p[24] = leave ? 0x17 : 0x16;
    uint16_t sum = inet_checksum(p + 24, 8, 0);
    memcpy(p + 26, &sum, 2);
    struct net_tx_opt was = net_tx_opt;
    net_tx_opt = (struct net_tx_opt){ .oif = index };
    ip_send_packet(p, sizeof p, to);
    net_tx_opt = was;
}

void igmp_rx(uint32_t dst, const uint8_t *m, size_t len, int iif)
{
    if (len < 8 || m[0] != 0x11 || iif == 1 || inet_checksum(m, len, 0) != 0 || !net_rate_ok(&query_rate, 20, 20))
        return;                         /* (others' reports, leaves: nothing to do) */
    uint32_t g = (uint32_t)m[4] << 24 | (uint32_t)m[5] << 16 | (uint32_t)m[6] << 8 | m[7];
    if (g ? g != dst && dst != ALL_HOSTS : dst != ALL_HOSTS)
        return;
    uint32_t told[16];
    int n = 0;
    for (struct socket *s = sock_first(); s; s = s->next)
        for (int i = 0; i < 8 && s->domain == AF_INET && s->net == net_now(); i++) {
            uint32_t j = s->mc4[i].g;
            int seen = !j || s->mc4[i].index != iif || (g && g != j);
            for (int k = 0; k < n && !seen; k++)
                seen = told[k] == j;
            if (seen || n == 16)
                continue;
            told[n++] = j;
        }
    for (int k = 0; k < n; k++)
        igmp_tell(told[k], iif, 0);
}
