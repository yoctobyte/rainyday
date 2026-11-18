/* Rainyday: classic BPF (bpf.c): the interpreter packet sockets' filters and
   seccomp share; each says how a load reads its data. */
#ifndef RAINYDAY_BPF_H
#define RAINYDAY_BPF_H
#include <stdint.h>

struct sock_filter_k {
    uint16_t code;
    uint8_t jt, jf;
    uint32_t k;
};

#define BPF_CLASS(c) ((c) & 0x07)
#define BPF_LD   0x00
#define BPF_LDX  0x01
#define BPF_ST   0x02
#define BPF_STX  0x03
#define BPF_ALU  0x04
#define BPF_JMP  0x05
#define BPF_RET  0x06
#define BPF_MISC 0x07
#define BPF_SIZE(c) ((c) & 0x18)
#define BPF_W 0x00
#define BPF_H 0x08
#define BPF_B 0x10
#define BPF_MODE(c) ((c) & 0xE0)
#define BPF_IMM 0x00
#define BPF_ABS 0x20
#define BPF_IND 0x40
#define BPF_MEM 0x60
#define BPF_LEN 0x80
#define BPF_MSH 0xA0
#define BPF_OP(c) ((c) & 0xF0)
#define BPF_SRC(c) ((c) & 0x08)
#define BPF_X 0x08
#define BPF_RVAL(c) ((c) & 0x18)
#define BPF_A 0x10
#define BPF_MEMWORDS 16
#define BPF_MAXINSNS 4096


/* a load of size bytes at k: 1 and the value, or 0 (out of bounds) */
typedef int (*bpf_loader)(const void *ctx, uint32_t k, int size, uint32_t *out);
uint32_t bpf_run(const struct sock_filter_k *f, int n, bpf_loader load, const void *ctx, uint32_t len);
int bpf_check(const struct sock_filter_k *f, int n);   /* 0 or -EINVAL */

#endif
