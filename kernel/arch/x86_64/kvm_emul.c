/* Rainyday x86-64: /dev/kvm's little emulator (ticket 0166): the guest's
   page tables walked for a linear address, and the instructions that
   reach MMIO decoded: MOV in its forms (88, 89, 8A, 8B, C6, C7, A0-A3)
   and MOVZX, MOVSX (0F B6, B7, BE, BF), STOS and MOVS with or without
   REP (AA, AB, A4, A5; MOVS only from memory to MMIO), with their
   prefixes. A string goes one element per exit: its registers move and,
   while rCX is not 0, the same instruction runs again (the next element's
   access exits again). A VGA BIOS clears its text screen so. Anything
   else is refused (the VMM sees an emulation failure): never guessed.

   Both work on a vCPU that is not loaded: its state all in struct
   kvm_vcpu. Guest memory is read through its VMM's (kvm_read_gpa). */
#include <stdint.h>
#include "kvm_x86.h"
#include "../../lib/string.h"

#define CR0_PG (1ull << 31)
#define CR0_WP (1ull << 16)
#define CR4_PSE (1ull << 4)
#define CR4_PAE (1ull << 5)
#define EFER_LMA (1ull << 10)
#define PTE_P  1ull
#define PTE_W  2ull
#define PTE_U  4ull
#define PTE_PS 0x80ull
#define ADDR64 0x000FFFFFFFFFF000ull

int kvm_gva_to_gpa(struct kvm_vcpu *v, uint64_t la, int write, uint64_t *gpa)
{
    const struct kvm_sregs *s = &v->sregs;
    if (!(s->cr0 & CR0_PG)) {
        *gpa = la & 0xFFFFFFFFull;
        return 0;
    }
    int user = s->ss.dpl == 3, wp = (s->cr0 & CR0_WP) != 0;
    uint64_t rw = PTE_W, us = PTE_U;
    if (s->efer & EFER_LMA) {
        uint64_t t = s->cr3 & ADDR64;
        for (int sh = 39; sh >= 12; sh -= 9) {
            uint64_t e;
            if (kvm_read_gpa(v, t + ((la >> sh) & 511) * 8, &e, 8) < 0 || !(e & PTE_P))
                return -1;
            rw &= e;
            us &= e;
            if (sh == 12 || ((sh == 30 || sh == 21) && (e & PTE_PS))) {
                uint64_t m = (1ull << sh) - 1;
                if ((write && !rw && (user || wp)) || (user && !us))
                    return -1;
                *gpa = ((e & ADDR64) & ~m) | (la & m);
                return 0;
            }
            t = e & ADDR64;
        }
        return -1;
    }
    if (s->cr4 & CR4_PAE) {
        uint64_t e = v->pdpte[(la >> 30) & 3];
        if (!(e & PTE_P))
            return -1;
        uint64_t t = e & ADDR64;
        for (int sh = 21; sh >= 12; sh -= 9) {
            la &= 0xFFFFFFFFull;
            if (kvm_read_gpa(v, t + ((la >> sh) & 511) * 8, &e, 8) < 0 || !(e & PTE_P))
                return -1;
            rw &= e;
            us &= e;
            if (sh == 12 || (e & PTE_PS)) {
                uint64_t m = (1ull << sh) - 1;
                if ((write && !rw && (user || wp)) || (user && !us))
                    return -1;
                *gpa = ((e & ADDR64) & ~m) | (la & m);
                return 0;
            }
            t = e & ADDR64;
        }
        return -1;
    }
    uint64_t t = s->cr3 & 0xFFFFF000ull;
    la &= 0xFFFFFFFFull;
    for (int sh = 22; sh >= 12; sh -= 10) {
        uint32_t e;
        if (kvm_read_gpa(v, t + ((la >> sh) & 1023) * 4, &e, 4) < 0 || !(e & PTE_P))
            return -1;
        rw &= e;
        us &= e;
        if (sh == 12 || ((s->cr4 & CR4_PSE) && (e & PTE_PS))) {
            uint64_t m = (1ull << sh) - 1;
            if ((write && !rw && (user || wp)) || (user && !us))
                return -1;
            *gpa = ((uint64_t)e & 0xFFFFF000ull & ~m) | (la & m);
            return 0;
        }
        t = e & 0xFFFFF000ull;
    }
    return -1;
}

/* the instruction's bytes at CS:rip (up to 15, fewer at the end of what is mapped) */
static int fetch(struct kvm_vcpu *v, uint8_t *b)
{
    int lm = (v->sregs.efer & EFER_LMA) && v->sregs.cs.l;
    uint64_t la = (lm ? 0 : v->sregs.cs.base) + v->rip;
    if (!lm)
        la &= 0xFFFFFFFFull;
    int n = 0;
    while (n < 15) {
        uint64_t gpa, a = la + (uint64_t)n;
        int take = (int)(4096 - (a & 4095));
        if (take > 15 - n)
            take = 15 - n;
        if (kvm_gva_to_gpa(v, a, 0, &gpa) < 0 || kvm_read_gpa(v, gpa, b + n, (uint64_t)take) < 0)
            break;
        n += take;
    }
    return n;
}

int kvm_decode_mmio(struct kvm_vcpu *v, struct kvm_mmio_op *op)
{
    uint8_t b[16];
    int have = fetch(v, b);
    if (have <= 0)
        return 0;
    int lm = (v->sregs.efer & EFER_LMA) && v->sregs.cs.l;
    int def32 = lm || v->sregs.cs.db;
    int osz = def32 ? 4 : 2, asz = lm ? 8 : def32 ? 4 : 2;
    int rex = 0, i = 0, rep = 0, seg = 3;       /* (seg: es cs ss ds fs gs; DS unless overridden) */
    for (;; i++) {
        if (i >= have)
            return 0;
        uint8_t c = b[i];
        if (c == 0xF3 || c == 0xF2)
            rep = 1;                    /* (REPNE on STOS and MOVS: as REP) */
        else if (c == 0x26) seg = 0;
        else if (c == 0x2E) seg = 1;
        else if (c == 0x36) seg = 2;
        else if (c == 0x3E) seg = 3;
        else if (c == 0x64) seg = 4;
        else if (c == 0x65) seg = 5;
        else if (c == 0x66)
            osz = def32 ? 2 : 4;
        else if (c == 0x67)
            asz = lm ? 4 : def32 ? 2 : 4;
        else if (c == 0x26 || c == 0x2E || c == 0x36 || c == 0x3E || c == 0x64 || c == 0x65 || c == 0xF0)
            ;                           /* (the segment: the address is the exit's) */
        else
            break;
    }
    if (lm && i < have && (b[i] & 0xF0) == 0x40)
        rex = b[i++];
    if (rex & 8)
        osz = 8;
    if (i >= have)
        return 0;
    int opc = b[i++], two = 0;
    if (opc == 0x0F) {
        if (i >= have)
            return 0;
        two = 1;
        opc = b[i++];
    }
    memset(op, 0, sizeof *op);
    /* STOS: [ES:rDI] = AL/AX/EAX/RAX; MOVS: [ES:rDI] = [seg:rSI] */
    if (!two && (opc == 0xAA || opc == 0xAB || opc == 0xA4 || opc == 0xA5)) {
        int len = (opc & 1) ? osz : 1;
        uint64_t m = len == 8 ? ~0ull : (1ull << (8 * len)) - 1;
        op->is_write = 1;
        op->len = len;
        op->str = opc >= 0xAA ? 1 : 2;
        op->rep = rep;
        op->asz = asz;
        if (op->str == 1) {
            op->data = kvm_reg(v, 0) & m;
            return i;
        }
        const struct kvm_segment *sg[6] = { &v->sregs.es, &v->sregs.cs, &v->sregs.ss, &v->sregs.ds,
                                            &v->sregs.fs, &v->sregs.gs };
        uint64_t am = asz == 8 ? ~0ull : (1ull << (8 * asz)) - 1;
        uint64_t la = (kvm_reg(v, 6) & am) + ((lm && seg < 4) ? 0 : sg[seg]->base);
        if (!lm)
            la &= 0xFFFFFFFFull;
        uint64_t gpa, d = 0;
        if ((la & 4095) + (uint64_t)len > 4096 || kvm_gva_to_gpa(v, la, 0, &gpa) < 0 ||
            kvm_read_gpa(v, gpa, &d, (uint64_t)len) < 0)
            return 0;                   /* (from MMIO too, or across a page: not here) */
        op->data = d & m;
        return i;
    }
    /* the moffs forms: no ModRM */
    if (!two && opc >= 0xA0 && opc <= 0xA3) {
        int len = (opc & 1) ? osz : 1;
        i += asz;
        if (i > have)
            return 0;
        op->is_write = opc >= 0xA2;
        op->len = len;
        op->reg = 0;
        op->dlen = len;
        if (op->is_write)
            op->data = kvm_reg(v, 0) & (len == 8 ? ~0ull : (1ull << (8 * len)) - 1);
        return i;
    }
    int kind;                           /* 1 store reg, 2 load reg, 3 store imm, 4 movzx, 5 movsx */
    int len;
    if (!two && opc == 0x88) { kind = 1; len = 1; }
    else if (!two && opc == 0x89) { kind = 1; len = osz; }
    else if (!two && opc == 0x8A) { kind = 2; len = 1; }
    else if (!two && opc == 0x8B) { kind = 2; len = osz; }
    else if (!two && opc == 0xC6) { kind = 3; len = 1; }
    else if (!two && opc == 0xC7) { kind = 3; len = osz; }
    else if (two && (opc == 0xB6 || opc == 0xB7)) { kind = 4; len = opc == 0xB6 ? 1 : 2; }
    else if (two && (opc == 0xBE || opc == 0xBF)) { kind = 5; len = opc == 0xBE ? 1 : 2; }
    else return 0;
    if (i >= have)
        return 0;
    int modrm = b[i++];
    int mod = modrm >> 6, rm = modrm & 7, reg = ((modrm >> 3) & 7) | ((rex & 4) ? 8 : 0);
    if (mod == 3)
        return 0;                       /* (a register: no memory) */
    if (asz == 2) {
        if (mod == 0 && rm == 6)
            i += 2;
        else if (mod == 1)
            i += 1;
        else if (mod == 2)
            i += 2;
    } else {
        if (rm == 4) {
            if (i >= have)
                return 0;
            int sib = b[i++];
            if ((sib & 7) == 5 && mod == 0)
                i += 4;
        } else if (rm == 5 && mod == 0) {
            i += 4;
        }
        if (mod == 1)
            i += 1;
        else if (mod == 2)
            i += 4;
    }
    if (kind == 3) {
        if (reg & 7)
            return 0;                   /* (C6 /0, C7 /0 only) */
        int ib = len == 1 ? 1 : len == 2 ? 2 : 4;
        if (i + ib > have)
            return 0;
        uint64_t imm = 0;
        memcpy(&imm, b + i, (uint64_t)ib);
        if (len == 8)
            imm = (uint64_t)(int64_t)(int32_t)imm;
        i += ib;
        op->is_write = 1;
        op->len = len;
        op->data = imm;
        return i;
    }
    if (i > have)
        return 0;
    /* the register: an 8-bit one without REX, 4..7, is AH..BH */
    int byte_reg = (kind == 1 || kind == 2) && len == 1;
    int r = reg;
    if (byte_reg && !rex && reg >= 4 && reg < 8)
        r = 16 + (reg - 4);
    op->len = len;
    if (kind == 1) {
        uint64_t x = r >= 16 ? kvm_reg(v, r - 16) >> 8 : kvm_reg(v, r);
        op->is_write = 1;
        op->data = x & (len == 8 ? ~0ull : (1ull << (8 * len)) - 1);
        return i;
    }
    op->reg = r;
    op->dlen = kind == 2 ? len : osz;
    op->sext = kind == 5;
    return i;
}

/* after a write's exit: a plain one's next rip; a string's registers
   moved one element (DF says which way, the address size how much of
   them), and while a REP's count is not 0 the same rip again */
uint64_t kvm_mmio_after(struct kvm_vcpu *v, const struct kvm_mmio_op *op, int n)
{
    if (!op->str)
        return v->rip + (uint64_t)n;
    uint64_t m = op->asz == 8 ? ~0ull : (1ull << (8 * op->asz)) - 1;
    uint64_t d = (v->rflags & 0x400) ? (uint64_t)-(int64_t)op->len : (uint64_t)op->len;
    /* (a 32-bit address size in 64-bit mode writes the register whole, zero-extended) */
    uint64_t keep = op->asz == 2 ? ~m : 0;
    int regs[2] = { 7, 6 };
    for (int k = 0; k < op->str; k++) {
        uint64_t x = kvm_reg(v, regs[k]);
        kvm_set_reg(v, regs[k], (x & keep) | ((x + d) & m));
    }
    if (op->rep) {
        uint64_t c = kvm_reg(v, 1);
        uint64_t c1 = (c - 1) & m;
        kvm_set_reg(v, 1, (c & keep) | c1);
        if (c1)
            return v->rip;
    }
    return v->rip + (uint64_t)n;
}
