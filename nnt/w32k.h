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
uint32_t win_desktop(void);                     /* the desktop window (offset) */

/* nt_gdi.c: GDI objects, DCs, pixels */
void gdi_init(void);
const char *gdi_file_open(int pid);             /* the process's attribute file (made): its path; 0 none */
void gdi_file_mapped(int pid, uint64_t base);   /* the client's view of it */
void gdi_gone(int pid);
void gdi_batch_flush(struct call *c);           /* the thread's batched GDI commands run (each win32k call) */
uint64_t gdi_dc_make(struct call *c, uint32_t w, int client);
int gdi_dc_free(struct call *c, uint64_t hdc);
uint32_t gdi_dc_window(uint64_t hdc);
void gdi_window_gone(uint32_t w);
struct font;
struct font *gdi_font(uint64_t hfont);             /* a font object realised (0: none) */
struct logfont;
void gdi_frame_fill(uint32_t w, const int32_t r[4], uint32_t colorref);     /* (window coordinates) */
int32_t gdi_frame_text(uint32_t w, const int32_t clip[4], int32_t x, int32_t y, const uint16_t *s, int n,
                       const struct logfont *lf, uint32_t colorref);
int32_t gdi_frame_text_width(const struct logfont *lf, const uint16_t *s, int n, int32_t *height);
uint64_t gdi_stock(int i);                          /* a stock object */
void gdi_system_font_info(uint8_t *tm60, int32_t *cx, int32_t *cy);    /* gpsi's: TEXTMETRICW, cxSysFontChar, cySysFontChar */
int win_call_one_param(struct call *c, uint64_t param, uint32_t routine);    /* nt_win.c's routines (1: answered) */
