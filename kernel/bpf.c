/* Rainyday: the classic BPF interpreter, and the check a program passes once
   when attached, as Linux's sk_chk_filter. */
#include <stdint.h>
#include "bpf.h"
#include "errno.h"
#include "lib/string.h"

/* run a program: what it returns, or 0 if a load fails or it goes wrong */
uint32_t bpf_run(const struct sock_filter_k *f, int n, bpf_loader load, const void *ctx, uint32_t len)
{
    uint32_t A = 0, X = 0, M[BPF_MEMWORDS];
    memset(M, 0, sizeof M);
    for (int pc = 0; pc < n; pc++) {
        const struct sock_filter_k *i = &f[pc];
        uint16_t code = i->code;
        uint32_t k = i->k, v;
        int size = BPF_SIZE(code) == BPF_W ? 4 : BPF_SIZE(code) == BPF_H ? 2 : 1;
        switch (BPF_CLASS(code)) {
        case BPF_LD:
            switch (BPF_MODE(code)) {
            case BPF_IMM: A = k; break;
            case BPF_LEN: A = len; break;
            case BPF_MEM: A = M[k]; break;
            case BPF_ABS:
                if (!load(ctx, k, size, &A))
                    return 0;
                break;
            case BPF_IND:
                if (!load(ctx, X + k, size, &A))
                    return 0;
                break;
            default: return 0;
            }
            break;
        case BPF_LDX:
            switch (BPF_MODE(code)) {
            case BPF_IMM: X = k; break;
            case BPF_LEN: X = len; break;
            case BPF_MEM: X = M[k]; break;
            case BPF_MSH:               /* 4 * (p[k] & 0xF): an IP header's length */
                if (!load(ctx, k, 1, &v))
                    return 0;
                X = (v & 0xF) * 4;
                break;
            default: return 0;
            }
            break;
        case BPF_ST:  M[k] = A; break;
        case BPF_STX: M[k] = X; break;
        case BPF_ALU:
            v = BPF_SRC(code) == BPF_X ? X : k;
            switch (BPF_OP(code)) {
            case 0x00: A += v; break;
            case 0x10: A -= v; break;
            case 0x20: A *= v; break;
            case 0x30: if (!v) return 0; A /= v; break;
            case 0x40: A |= v; break;
            case 0x50: A &= v; break;
            case 0x60: A = v < 32 ? A << v : 0; break;
            case 0x70: A = v < 32 ? A >> v : 0; break;
            case 0x80: A = -A; break;
            case 0x90: if (!v) return 0; A %= v; break;
            case 0xA0: A ^= v; break;
            default: return 0;
            }
            break;
        case BPF_JMP: {
            if (BPF_OP(code) == 0x00) { /* JA */
                pc += (int)k;
                break;
            }
            v = BPF_SRC(code) == BPF_X ? X : k;
            int t;
            switch (BPF_OP(code)) {
            case 0x10: t = A == v; break;
            case 0x20: t = A > v; break;
            case 0x30: t = A >= v; break;
            case 0x40: t = (A & v) != 0; break;
            default: return 0;
            }
            pc += t ? i->jt : i->jf;
            break;
        }
        case BPF_RET:
            return BPF_RVAL(code) == BPF_A ? A : BPF_RVAL(code) == BPF_X ? X : k;
        case BPF_MISC:
            if (BPF_OP(code) == 0x00)   /* TAX */
                X = A;
            else                        /* TXA */
                A = X;
            break;
        }
    }
    return 0;
}

/* a program is checked once, when attached, as Linux's sk_chk_filter does */
int bpf_check(const struct sock_filter_k *f, int n)
{
    if (n < 1 || n > BPF_MAXINSNS)
        return -EINVAL;
    for (int pc = 0; pc < n; pc++) {
        const struct sock_filter_k *i = &f[pc];
        uint16_t code = i->code;
        switch (BPF_CLASS(code)) {
        case BPF_LD:
        case BPF_LDX:
            if (BPF_MODE(code) == BPF_MEM && i->k >= BPF_MEMWORDS)
                return -EINVAL;
            break;
        case BPF_ST:
        case BPF_STX:
            if (i->k >= BPF_MEMWORDS)
                return -EINVAL;
            break;
        case BPF_ALU:
            if ((BPF_OP(code) == 0x30 || BPF_OP(code) == 0x90) && BPF_SRC(code) != BPF_X && !i->k)
                return -EINVAL;
            break;
        case BPF_JMP:
            if (BPF_OP(code) == 0x00) {
                if (i->k >= (uint32_t)(n - pc - 1))
                    return -EINVAL;
            } else if (pc + 1 + i->jt >= n || pc + 1 + i->jf >= n) {
                return -EINVAL;
            }
            break;
        }
    }
    return BPF_CLASS(f[n - 1].code) == BPF_RET ? 0 : -EINVAL;
}

