/* drivers/gpu: amd64's cpufunc.h, but port I/O through the host. A driver
   process never runs in/out itself (the CPU would fault it): inb/outb and
   the rest ask host/pci.c's hc_ioport, which reaches the legacy VGA ports
   through the gate's VGA region (i915 blanks the VGA plane through the
   sequencer) and a port of one of the device's I/O BARs through that BAR;
   any other port reads all ones and takes no writes (said once). */
#ifndef RAINYDAY_GPU_CPUFUNC_H
#define RAINYDAY_GPU_CPUFUNC_H
#define inb fbsd_inb_unused
#define inw fbsd_inw_unused
#define inl fbsd_inl_unused
#define outb fbsd_outb_unused
#define outw fbsd_outw_unused
#define outl fbsd_outl_unused
#define insb fbsd_insb_unused
#define insw fbsd_insw_unused
#define insl fbsd_insl_unused
#define outsb fbsd_outsb_unused
#define outsw fbsd_outsw_unused
#define outsl fbsd_outsl_unused
#include_next <machine/cpufunc.h>
#undef inb
#undef inw
#undef inl
#undef outb
#undef outw
#undef outl
#undef insb
#undef insw
#undef insl
#undef outsb
#undef outsw
#undef outsl

unsigned int hc_ioport(unsigned int port, int width, int write, unsigned int v);

static __inline u_char inb(u_int port) { return (u_char)hc_ioport(port, 1, 0, 0); }
static __inline u_short inw(u_int port) { return (u_short)hc_ioport(port, 2, 0, 0); }
static __inline u_int inl(u_int port) { return hc_ioport(port, 4, 0, 0); }
static __inline void outb(u_int port, u_char data) { hc_ioport(port, 1, 1, data); }
static __inline void outw(u_int port, u_short data) { hc_ioport(port, 2, 1, data); }
static __inline void outl(u_int port, u_int data) { hc_ioport(port, 4, 1, data); }
static __inline void insb(u_int port, void *addr, size_t count)
{
    for (size_t i = 0; i < count; i++)
        ((u_char *)addr)[i] = inb(port);
}
static __inline void insw(u_int port, void *addr, size_t count)
{
    for (size_t i = 0; i < count; i++)
        ((u_short *)addr)[i] = inw(port);
}
static __inline void insl(u_int port, void *addr, size_t count)
{
    for (size_t i = 0; i < count; i++)
        ((u_int *)addr)[i] = inl(port);
}
static __inline void outsb(u_int port, const void *addr, size_t count)
{
    for (size_t i = 0; i < count; i++)
        outb(port, ((const u_char *)addr)[i]);
}
static __inline void outsw(u_int port, const void *addr, size_t count)
{
    for (size_t i = 0; i < count; i++)
        outw(port, ((const u_short *)addr)[i]);
}
static __inline void outsl(u_int port, const void *addr, size_t count)
{
    for (size_t i = 0; i < count; i++)
        outl(port, ((const u_int *)addr)[i]);
}
#endif
