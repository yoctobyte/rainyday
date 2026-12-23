/* Rainyday: the kernel's random numbers (random.c). */
#ifndef RAINYDAY_RANDOM_H
#define RAINYDAY_RANDOM_H
#include <stdint.h>
#include <stddef.h>

struct blake2s {
    uint32_t h[8];
    uint64_t t;
    uint8_t buf[64];
    size_t n;
};
void blake2s_init(struct blake2s *s);
void blake2s_update(struct blake2s *s, const void *data, size_t n);
void blake2s_final(struct blake2s *s, uint8_t out[32]);
void chacha20_block(const uint32_t key[8], uint64_t counter, const uint32_t nonce[2], uint8_t out[64]);

void random_init(void);                 /* at boot, once the clocks run */
void random_add(const void *data, size_t n);   /* entropy (or anything) into the pool */
void random_add_interrupt(int irq);
void random_bytes(void *buf, size_t n);
uint64_t random_u64(void);
long random_ioctl(uint64_t req, unsigned long arg);     /* /dev/random's: a saved seed credited */
#endif
