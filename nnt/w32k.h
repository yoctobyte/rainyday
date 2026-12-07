/* NNT's win32k (ticket 0084, M4): what its files share. nt_w32k.c: the
   shared area and the calls of user32's and gdi32's start; nt_win.c:
   windows, classes, messages. */
#pragma once
#include <stdint.h>
#include "nnt.h"
#include "w32k_layout.h"

#define W32K_SIZE (16u << 20)
#define W32K_SERVER 0xFFFFF90000000000ull      /* (where win32k's pointers point: never the client's) */

/* the area's parts, by offset */
#define OFF_SI 0x0000u                          /* SERVERINFO */
#define OFF_HT 0x2000u                          /* USER_HANDLE_TABLE */
#define OFF_HE 0x3000u                          /* its entries */
#define N_HE 8192u
#define OFF_GDI 0x40000u                        /* GDI_SHARED_HANDLE_TABLE */
#define OFF_DESK 0x200000u                      /* the desktop's heap: windows, classes, ... to the end */

extern uint8_t *w32k_area;                      /* NNT's view; 0: no win32k */
#define AREA(off) (w32k_area + (off))
#define SP(off) (W32K_SERVER + (uint64_t)(off)) /* an offset as win32k's pointer */
#define OFF(sp) ((uint32_t)((sp) - W32K_SERVER))
#define A32(off) (*(uint32_t *)AREA(off))
#define A64(off) (*(uint64_t *)AREA(off))

uint64_t w32k_view(int pid);                    /* the client's view's base (0: none yet) */
void win_gone(int pid);                         /* nt_win.c: a process's windows, classes, threads */
void win_init(void);
