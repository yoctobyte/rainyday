/* NOT's win32k (ticket 0084, M4): what its files share. nt_w32k.c: the
   shared area and the calls of user32's and gdi32's start; nt_win.c:
   windows, classes, messages. */
#pragma once
#include <stdint.h>
#include "not.h"
#include "w32k_layout.h"
#include "w32k_layout32.h"

#define W32K_SIZE (16u << 20)
#define W32K_SERVER 0xFFFFF90000000000ull      /* (where win32k's pointers point: never the client's) */

/* the area's parts, by offset */
#define OFF_SI 0x0000u                          /* SERVERINFO */
#define OFF_HT 0x2000u                          /* USER_HANDLE_TABLE */
#define OFF_HE 0x3000u                          /* its entries */
#define N_HE 8192u
extern uint32_t w32k_gdi_hw, w32k_user_hw;  /* (nt_w32k32.c: the GDI and USER handle tables' entries ever used, from 0) */
#define OFF_GDI 0x40000u                        /* GDI_SHARED_HANDLE_TABLE */
#define OFF_DESK 0x200000u                      /* the desktop's heap: windows, classes, ... to the end */

extern uint8_t *w32k_area;                      /* NOT's view; 0: no win32k */
#define AREA(off) (w32k_area + (off))
#define SP(off) (W32K_SERVER + (uint64_t)(off)) /* an offset as win32k's pointer */
#define OFF(sp) ((uint32_t)((sp) - W32K_SERVER))
#define A32(off) (*(uint32_t *)AREA(off))
#define A64(off) (*(uint64_t *)AREA(off))

uint64_t w32k_view(int pid);                    /* the client's view's base (0: none yet; a WoW64 process's: of the i386 area) */
int w32k_wow(int pid);                          /* 1: the process maps the i386 area (0203) */
uint32_t w32k32_pfn(int ansi, int i);            /* the 32-bit user32's apfnClientA/W entry (0: none yet) */
uint32_t w32k32_lparam_in(int pid, uint32_t msg, uint64_t lp, uint8_t *out);  /* (a 32-bit sender's lParam struct as x64's) */
int w32k32_lparam_out(int pid, uint32_t msg, uint64_t lp, const uint8_t *in);    /* (and back) */
uint64_t w32k_server(int pid);                  /* the server base its pointers are against */

/* nt_w32k32.c: the i386 mirror (0203) */
#define W32K_SERVER32 0xF0000000u               /* (the i386 area's server pointers: never a 32-bit program's address) */
#define W32K_TEB32_OFFSET 0x4000u               /* (a WoW64 thread's TEB32, from its TEB: peload's) */
extern uint8_t *w32k_area32;
extern char w32k_area32_path[300];
struct mfield;
int w32k32_init(const char *path64);
void w32k32_mirror(void);
void w32k32_conv(const struct mfield *mf, const uint8_t *s, uint8_t *d);
void w32k32_conv_back(const struct mfield *mf, const uint8_t *s, uint8_t *d);
int w32k32_batch(int pid, uint64_t teb, uint64_t *hdc, uint8_t *out, uint32_t cap);   /* (a TEB32's GDI batch as x64's: its size, taken) */
void gdi_wow_in(int pid);                       /* nt_gdi.c: a WoW64 process's GDI attributes, i386 -> NOT's x64 copy */
void gdi_wow_out(int pid);                      /* (and back) */
void w32k32_client_pfns(const uint8_t *a, const uint8_t *w, const uint8_t *k);
int w32k32_ci_poke(int pid, uint64_t teb, uint32_t o64, const void *v, uint32_t n);
int w32k32_ci_peek(int pid, uint64_t teb, uint32_t o64, void *v, uint32_t n);
uint32_t win_cti(int i);                        /* nt_win.c: GUI thread i's CLIENTTHREADINFO (offset; 0 none, -1 past the end) */
uint32_t w32k_desk_info(void);                  /* nt_win.c: the DESKTOPINFO (offset) */
/* a thread's CLIENTINFO field (TEB's Win32ClientInfo + off, x64's offset): a WoW64 thread's TEB32's too */
static inline int ci_poke(int pid, uint64_t teb, uint32_t off, const void *v, uint32_t n)
{
    int r = poke(pid, teb + W32K_TEB_Win32ClientInfo + off, v, n);
    if (w32k_wow(pid))
        w32k32_ci_poke(pid, teb, off, v, n);
    return r;
}
static inline int ci_peek(int pid, uint64_t teb, uint32_t off, void *v, uint32_t n)
{
    return w32k_wow(pid) ? w32k32_ci_peek(pid, teb, off, v, n) : peek(pid, teb + W32K_TEB_Win32ClientInfo + off, v, n);
}
void win_gone(int pid);                         /* nt_win.c: a process's windows, classes, threads */
void win_init(void);
uint32_t win_desktop(void);                     /* the desktop window (offset) */

/* nt_gdi.c: GDI objects, DCs, pixels */
void gdi_init(void);
const char *gdi_file_open(int pid);             /* the process's attribute file (made): its path; 0 none */
void gdi_file_mapped(int pid, uint64_t base);   /* the client's view of it */
void gdi_gone(int pid);
void gdi_batch_flush(struct call *c);           /* the thread's batched GDI commands run (each win32k call) */
void gdi_invert(uint32_t w, const int32_t *r);
void gdi_xor(uint32_t w, const int32_t *r, const uint32_t *mask);   /* (a caret: its bitmap's pixels XORed; 0: inverted) */
int gdi_region_rect(uint64_t hrgn, int32_t r[4]);  /* (its bounding box; 1 null 2 simple 3 complex, 0 none) */
int gdi_region_set_rect(uint64_t hrgn, const int32_t r[4]);
struct rset;
struct rset *gdi_region_rects(uint64_t hrgn);
uint64_t gdi_region_new(int pid, struct rset *rs);
int gdi_region_replace(uint64_t hrgn, struct rset *rs);
void gdi_region_drop(uint64_t hrgn);
void gdi_scroll(uint32_t w, const int32_t a[4], int32_t dx, int32_t dy);   /* (client coordinates) */
uint64_t gdi_ctlcolor_default(uint64_t hdc, uint32_t msg);   /* (DefWindowProc's WM_CTLCOLOR*: the brush) */    /* (client coordinates: the caret) */
uint64_t gdi_dc_make(struct call *c, uint32_t w, int client);
int gdi_dc_free(struct call *c, uint64_t hdc);
void gdi_dc_flags(uint64_t hdc, uint32_t flags, uint64_t hrgn, const int32_t *upd);   /* (GetDCEx's) */
int gdi_paint_desktop(uint64_t hdc);   /* (PaintDesktop: COLOR_BACKGROUND over what the DC shows) */
uint32_t gdi_dc_window(uint64_t hdc);
void gdi_window_gone(uint32_t w);
struct font;
struct font *gdi_font(uint64_t hfont);             /* a font object realised (0: none) */
struct logfont;
extern uint64_t user32_hmod;              /* (user32's module: win32k's system classes are its) */
uint32_t gdi_realize_palette(uint64_t hdc);
int gdi_count(int pid);
int gdi_has_family(const char *name);                  /* (nt_font.c's faces: that family there) */
void gdi_frame_fill(uint32_t w, const int32_t r[4], uint32_t colorref);     /* (window coordinates) */
int gdi_bitmap_size(uint64_t hbm, int32_t *cx, int32_t *cy);
void gdi_frame_bitmap(uint32_t w, const int32_t clip[4], int32_t x, int32_t y, uint64_t hbm, uint32_t fg);   /* (window coordinates) */
void gdi_frame_dither(uint32_t w, const int32_t r[4], uint32_t c0, uint32_t c1);
int32_t gdi_frame_text(uint32_t w, const int32_t clip[4], int32_t x, int32_t y, const uint16_t *s, int n,
                       const struct logfont *lf, uint32_t colorref);
int32_t gdi_frame_text_width(const struct logfont *lf, const uint16_t *s, int n, int32_t *height);
int w32k_call_gone(uint64_t tag);                   /* a call gone (RULSW_GONE): its references dropped */
uint64_t gdi_stock(int i);                          /* a stock object */
int gdi_draw_icon(uint64_t hdc, int32_t x, int32_t y, int32_t cx, int32_t cy, uint64_t color, uint64_t mask,
                  uint64_t alpha, uint32_t flags, uint64_t hbr);   /* (NtUserDrawIconEx's drawing) */
uint64_t gdi_bitmap_copy(int pid, uint64_t h);      /* a new bitmap, pid's, with h's pixels (0: none) */
uint8_t *gdi_bitmap_dib(uint64_t h, uint32_t *n);   /* the clipboard's: a bitmap as a packed 32-bit DIB (malloc'd) */
uint64_t gdi_dib_bitmap(const uint8_t *p, size_t n);    /* a packed DIB as a bitmap of the system's (0: not read) */
uint8_t *gdi_pixels_dib(const uint32_t *px, int32_t w, int32_t h, uint32_t *n);    /* 0x00RRGGBB as a packed DIB */
uint32_t *gdi_dib_pixels(const uint8_t *p, size_t n, int32_t *w, int32_t *h);      /* and back (0: not read) */
void gdi_bitmap_drop(uint64_t h);                   /* (one of those let go) */
void gdi_system_font_info(uint8_t *tm60, int32_t *cx, int32_t *cy);    /* gpsi's: TEXTMETRICW, cxSysFontChar, cySysFontChar */
int win_call_one_param(struct call *c, uint64_t param, uint32_t routine);    /* nt_win.c's routines (1: answered) */

/* nt_win.c, for nt_menu.c: the desktop's heap, the handle table */
uint32_t w32k_alloc(uint32_t n);                /* zeroed; 0: none */
void w32k_free(uint32_t off);
uint64_t w32k_handle_new(int type, uint32_t obj);
void w32k_handle_free(uint64_t h);
uint32_t w32k_handle_obj(uint64_t h, int type); /* the object (offset); 0: no such handle */
uint64_t w32k_handle_of(uint32_t obj);
uint32_t w32k_desk_info(void);

/* nt_menu.c: menus, the model (MENU and ITEMs in the desktop's heap, as user32 reads them).
   What shows them and runs them (the menu bar, popups, the menu loop) is nt_win.c's: a presentation of
   this model, which another (a host's global menu bar) can replace. */
#define TYPE_MENU 2

/* cursors and icons (nt_cursor.c) */
uint64_t cursor_create_empty(struct call *c);
uint64_t cursor_system(uint32_t id);     /* OCR_*: the shared one */
uint64_t cursor_set(uint64_t h);         /* SetCursor's: the old one */
uint64_t cursor_current(void);
uint64_t cursor_obj(uint64_t h);         /* its object (a class's spcur), 0: none */
uint64_t cursor_handle(uint64_t sp);
void cursor_process_gone(int pid);
#define MFT_BITMAP 0x4u
#define MFT_SEPARATOR 0x800u
#define MFT_RADIOCHECK 0x200u
#define MFT_RIGHTJUSTIFY 0x4000u
#define MFS_GRAYED 0x3u
#define MFS_CHECKED 0x8u
#define MFS_HILITE 0x80u
#define MFS_DEFAULT 0x1000u
#define MNF_POPUP 0x1u
uint32_t menu_of(uint64_t hmenu);               /* MENU (offset); 0: none */
uint64_t menu_handle(uint32_t m);
int menu_count(uint32_t m);
uint32_t menu_item(uint32_t m, int i);          /* ITEM (offset); 0: none */
uint32_t menu_sub(uint32_t item);               /* its popup (MENU offset), 0: none */
int menu_text(uint32_t item, const uint16_t **s); /* its text (UTF-16): length */
int menu_find(uint32_t *m, uint32_t id, int bypos); /* the item's index; *m: the menu it is in (by command: also in popups) */
void menu_gone(int pid);                        /* a process's menus */
uint32_t menu_system_new(int pid);               /* a window's system menu (Restore ... Close) */
void menu_system_enable(uint32_t m, uint32_t id, int on);
void menu_system_free(uint32_t m);
void menu_changed(uint32_t m);                  /* nt_win.c: the presentation told (an open menu redrawn) */
void menu_closing(uint32_t m);                  /* (one being destroyed: the menu loop ends if it shows it) */
void gdi_dibs_push(void);                       /* DIB sections NOT drew into: their bits back in the client (nt_gdi.c) */
