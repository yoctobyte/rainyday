/* Rainyday: /dev/kvm, Linux's KVM interface (the unit CONFIG_KVM: on
   x86-64 with VT-x, arch/x86_64/kvm.c, on aarch64 entered at EL2,
   arch/aarch64/kvm.c; tickets 0166, 0167). Off, or without either: /dev/kvm is not made and its files never exist. */
#ifndef RAINYDAY_KVM_H
#define RAINYDAY_KVM_H
#include <stdint.h>
#include "config.h"

struct file;
struct inode;

#ifdef CONFIG_KVM
int kvm_open(struct file **out, int flags);
long kvm_ioctl(struct file *f, uint64_t req, unsigned long arg);
void kvm_close(struct file *f);
void kvm_make_node(void);
/* a vCPU descriptor's pages for mmap at off, len bytes (kvm_run, then port I/O's data); 0: not those */
struct inode *kvm_vcpu_pages(struct file *f, uint64_t off, uint64_t len);
void kvm_cpu_lost(void);                /* after a system sleep: VMX root operation to enter again */
#else
static inline int kvm_open(struct file **out, int flags) { (void)out; (void)flags; return -6; }
static inline long kvm_ioctl(struct file *f, uint64_t req, unsigned long arg) { (void)f; (void)req; (void)arg; return -25; }
static inline void kvm_close(struct file *f) { (void)f; }
static inline void kvm_make_node(void) {}
static inline struct inode *kvm_vcpu_pages(struct file *f, uint64_t off, uint64_t len) { (void)f; (void)off; (void)len; return 0; }
static inline void kvm_cpu_lost(void) {}
#endif

#endif
