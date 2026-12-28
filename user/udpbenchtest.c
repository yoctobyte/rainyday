/* udpbenchtest: loopback UDP, 4 senders to 4 receivers, 20 s, under
   kprof (kernel/kprof.c): how many arrive, and where the time goes (its
   report printed, each line "udpbenchtest: K ..."; tools/kprof.sh reads
   them once the prefix is cut). A measurement, never fails but on
   setup: not in the default list. "udpbenchtest: ok". */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define PAIRS 4
static time_t end;
static int rs[PAIRS];
static uint64_t sent[PAIRS], got[PAIRS];

static void *rx(void *arg)
{
    int i = (int)(intptr_t)arg;
    char b[9000];
    while (time(0) <= end) {
        struct pollfd p = { rs[i], POLLIN, 0 };
        if (poll(&p, 1, 500) > 0 && recv(rs[i], b, sizeof b, 0) > 0)
            got[i]++;
    }
    return 0;
}

static void *tx(void *arg)
{
    int i = (int)(intptr_t)arg, s = socket(AF_INET, SOCK_DGRAM, 0);
    char b[9000] = { 0 };
    uint64_t r = 99 + (uint64_t)i;
    while (time(0) < end) {
        r ^= r << 13, r ^= r >> 7, r ^= r << 17;
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)(47100 + r % PAIRS)),
                                 .sin_addr.s_addr = htonl(0x7f000001) };
        if (sendto(s, b, 8 + r % 8000, 0, (struct sockaddr *)&a, sizeof a) > 0)
            sent[i]++;
    }
    close(s);
    return 0;
}

static void kprof(const char *v)
{
    int f = open("/proc/kprof", O_WRONLY);
    if (f >= 0) {
        if (write(f, v, 1) != 1)
            printf("udpbenchtest: (no kprof)\n");
        close(f);
    }
}

/* 8 threads asleep in recv with 64 KiB buffers (a server's usual), one
   sender going round them: each recv's kernel bounce buffer is alive while
   it sleeps, so more of them than the kernel keeps cached meant a TLB
   shootdown of every CPU at each free (0164) */
#define WAITERS 8
static int ws[WAITERS];
static volatile int w_stop;
static void *waiter(void *arg)
{
    int i = (int)(intptr_t)arg;
    static char bufs[WAITERS][65536];
    while (!w_stop)
        recv(ws[i], bufs[i], sizeof bufs[i], 0);
    return 0;
}

static void many_waiting(void)
{
    struct sockaddr_in a[WAITERS];
    for (int i = 0; i < WAITERS; i++) {
        ws[i] = socket(AF_INET, SOCK_DGRAM, 0);
        a[i] = (struct sockaddr_in){ .sin_family = AF_INET, .sin_port = htons((uint16_t)(47200 + i)),
                                     .sin_addr.s_addr = htonl(0x7f000001) };
        if (bind(ws[i], (struct sockaddr *)&a[i], sizeof a[i]) < 0) {
            printf("udpbenchtest: FAIL bind (waiters)\n");
            return;
        }
    }
    pthread_t t[WAITERS];
    for (int i = 0; i < WAITERS; i++)
        pthread_create(&t[i], 0, waiter, (void *)(intptr_t)i);
    usleep(200000);
    int s1 = socket(AF_INET, SOCK_DGRAM, 0);
    char b[64] = { 0 };
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < 20000; k++) {
        sendto(s1, b, sizeof b, 0, (struct sockaddr *)&a[k % WAITERS], sizeof a[0]);
        if (k % WAITERS == WAITERS - 1)
            sched_yield();              /* (the waiters run and sleep again) */
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("udpbenchtest: (64 bytes to %d threads asleep in 64 KiB recvs: %.2f us a datagram)\n", WAITERS,
           ((double)(t1.tv_sec - t0.tv_sec) * 1e9 + (double)(t1.tv_nsec - t0.tv_nsec)) / 20000 / 1000);
    w_stop = 1;
    for (int i = 0; i < WAITERS; i++)
        sendto(s1, b, sizeof b, 0, (struct sockaddr *)&a[i], sizeof a[0]);
    for (int i = 0; i < WAITERS; i++)
        pthread_join(t[i], 0);
    close(s1);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    int ls = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq q;
    memset(&q, 0, sizeof q);
    strcpy(q.ifr_name, "lo");
    struct sockaddr_in *la = (struct sockaddr_in *)&q.ifr_addr;
    la->sin_family = AF_INET;
    la->sin_addr.s_addr = htonl(0x7f000001);
    ioctl(ls, SIOCSIFADDR, &q);
    if (ioctl(ls, SIOCGIFFLAGS, &q) == 0) {
        q.ifr_flags |= IFF_UP;
        ioctl(ls, SIOCSIFFLAGS, &q);
    }
    close(ls);
    for (int i = 0; i < PAIRS; i++) {
        rs[i] = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)(47100 + i)),
                                 .sin_addr.s_addr = htonl(0x7f000001) };
        if (bind(rs[i], (struct sockaddr *)&a, sizeof a) < 0) {
            printf("udpbenchtest: FAIL bind\n");
            return 1;
        }
    }
    /* one thread first: a sendto's cost by size (the queue full: what
       comes is dropped at the socket, after the whole path) */
    {
        static const int sz[] = { 16, 1024, 1472, 1473, 4000, 8000, 16000 };
        int s1 = socket(AF_INET, SOCK_DGRAM, 0);
        static char b[16000];
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(47100), .sin_addr.s_addr = htonl(0x7f000001) };
        for (unsigned k = 0; k < sizeof sz / sizeof sz[0]; k++) {
            struct timespec t0, t1;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            for (int i = 0; i < 5000; i++)
                sendto(s1, b, (size_t)sz[k], 0, (struct sockaddr *)&a, sizeof a);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            double us = ((double)(t1.tv_sec - t0.tv_sec) * 1e9 + (double)(t1.tv_nsec - t0.tv_nsec)) / 5000 / 1000;
            printf("udpbenchtest: (sendto of %d bytes: %.2f us)\n", sz[k], us);
        }
        char d[16000];
        while (recv(rs[0], d, sizeof d, MSG_DONTWAIT) > 0)
            ;
        struct timespec t0, t1;         /* and a recv of 4000 bytes, with one waiting each time */
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int i = 0; i < 5000; i++) {
            sendto(s1, b, 4000, 0, (struct sockaddr *)&a, sizeof a);
            recv(rs[0], d, sizeof d, 0);
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        printf("udpbenchtest: (sendto + recv of 4000 bytes: %.2f us)\n",
               ((double)(t1.tv_sec - t0.tv_sec) * 1e9 + (double)(t1.tv_nsec - t0.tv_nsec)) / 5000 / 1000);
        close(s1);
    }
    kprof("1");
    end = time(0) + 20;
    pthread_t r[PAIRS], t[PAIRS];
    for (int i = 0; i < PAIRS; i++)
        pthread_create(&r[i], 0, rx, (void *)(intptr_t)i);
    for (int i = 0; i < PAIRS; i++)
        pthread_create(&t[i], 0, tx, (void *)(intptr_t)i);
    for (int i = 0; i < PAIRS; i++)
        pthread_join(t[i], 0), pthread_join(r[i], 0);
    kprof("0");
    uint64_t S = 0, G = 0;
    for (int i = 0; i < PAIRS; i++)
        S += sent[i], G += got[i];
    printf("udpbenchtest: (%llu sent, %llu arrived, %.1f%% lost, %llu a second arrived)\n", (unsigned long long)S,
           (unsigned long long)G, S ? 100.0 * (double)(S - G) / (double)S : 0.0, (unsigned long long)(G / 20));
    FILE *f = fopen("/proc/kprof", "r");
    char l[256];
    while (f && fgets(l, sizeof l, f))
        printf("udpbenchtest: K %s", l);
    if (f)
        fclose(f);
    many_waiting();
    printf("udpbenchtest: ok\n");
    return 0;
}
