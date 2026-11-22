/* drivers/gpu/fbsd: LinuxKPI's, and the VGA registers it lacks (Linux's
   values; bochs blanks through them) */
#include_next <video/vga.h>
#ifndef VGA_MIS_COLOR
#define VGA_MIS_COLOR	0x01
#endif
#ifndef VGA_IS1_RC
#define VGA_IS1_RC	0x3DA
#endif
#ifndef VGA_ATT_W
#define VGA_ATT_W	0x3C0
#endif
