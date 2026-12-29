/* NOT's win32k (ticket 0084, M4): windows, classes, messages, as
   ReactOS's user32 expects them. Its objects live where user32 reads them
   directly: the desktop's heap in the shared area (OFF_DESK on), in
   ReactOS's own layouts (w32k_layout.h), named by win32k's pointers
   (SP(offset)); the handle table's entries point at them. NOT keeps the
   rest (who owns what, the message queues) in its own memory.

   Each GUI thread, at its first call that needs it, gets its THREADINFO
   (only a name: user32 compares it, never reads it), its CLIENTTHREADINFO
   (the queue's bits user32 does read) and its TEB's CLIENTINFO filled in
   (the desktop, the deltas). A window procedure runs through win32k's
   callback (USER32_CALLBACK_WINDOWPROC, nt_thread.c's user_callback),
   CREATESTRUCT and the like packed after the arguments as ReactOS's
   win32k packs them (PackParam).

   So far: one desktop; top-level windows (children: linked, not yet
   clipped or drawn); a thread's own posted messages; SendMessage within
   the thread (user32 calls the procedure itself); no painting yet. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "w32k.h"
#include "w32k_backend.h"
#include "nt_font.h"
#include "nt_rgn.h"
#include "backend_proto.h"

#define FIRST_USER_HANDLE 0x0020
#define TYPE_FREE 0
#define TYPE_WINDOW 1
#define FNID_DESKTOP 0x029D
#define FNID_SENDMESSAGE 0x02B1
#define FNID_CALLWNDPROC 0x02AB
#define FNID_CALLWNDPROCRET 0x02AC
#define FNID_SENDMESSAGEWTOOPTION 0x02B3    /* (SendMessageTimeout: ResultInfo a DOSENDMESSAGE, its Result at 8) */
#define FNID_SENDNOTIFYMESSAGE 0x02B7
#define FNID_SENDMESSAGECALLBACK 0x02B8
#define FNID_DEFWINDOWPROC 0x029E
#define FNID_DESTROY 0x4000
#define WNDS_ANSIWINDOWPROC 0x00080000u
#define WNDS_ANSICREATOR 0x20000000u
#define WS_EX_SETANSICREATOR 0x80000000u
#define WNDS_DESTROYED 0x80000000u
#define WNDS2_WIN31COMPAT 0x00000100u
#define WNDS2_WIN40COMPAT 0x00000200u
#define CSF_ANSIPROC 0x0002u

#define WS_OVERLAPPED 0x00000000u
#define WS_POPUP 0x80000000u
#define WS_CHILD 0x40000000u
#define WS_VISIBLE 0x10000000u
#define WS_CLIPSIBLINGS 0x04000000u
#define WS_CAPTION 0x00C00000u
#define WS_DLGFRAME 0x00400000u
#define WS_THICKFRAME 0x00040000u
#define WS_EX_WINDOWEDGE 0x00000100u
#define WS_EX_DLGMODALFRAME 0x00000001u
#define CS_GLOBALCLASS 0x4000u
#define CW_USEDEFAULT ((int32_t)0x80000000)

#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_QUIT 0x0012
#define WM_NCCREATE 0x0081
#define WM_NCDESTROY 0x0082
#define WM_NCCALCSIZE 0x0083
#define WM_NCPAINT 0x0085
#define WM_NCACTIVATE 0x0086
#define WS_SYSMENU 0x00080000u
#define WS_MINIMIZEBOX 0x00020000u
#define WS_MAXIMIZEBOX 0x00010000u
#define WS_MAXIMIZE 0x01000000u
#define WS_BORDER 0x00800000u
#define WS_EX_TOOLWINDOW 0x00000080u
#define WS_EX_CLIENTEDGE 0x00000200u
#define WNDS_ACTIVEFRAME 0x00000040u    /* (WND.state: the frame drawn active) */
#define WNDS_SENDSIZEMOVEMSGS 0x10u     /* (WND.state: WM_SIZE, WM_MOVE owed: an overlapped window's, at its first showing) */
#define WM_PAINT 0x000F
#define WM_ERASEBKGND 0x0014
#define WM_SHOWWINDOW 0x0018
#define QS_PAINT 0x0020u
#define HRGN_WINDOW 1u                  /* (WND.hrgnUpdate: "all of it", as ReactOS's win32k) */

#define QS_POSTMESSAGE 0x0008u
#define QS_ALLPOSTMESSAGE 0x0100u

#define ERROR_INVALID_WINDOW_HANDLE 1400
#define ERROR_CLASS_ALREADY_EXISTS 1410
#define ERROR_CLASS_DOES_NOT_EXIST 1411
#define ERROR_CANNOT_FIND_WND_CLASS 1407

/* CREATESTRUCTW, x64 */
#define CS_SIZE 80
#define WNAME_MAX 32768                 /* (a window's name as created: at most this many characters, its NUL included) */
#define NHOOK 64
#define TYPE_HOOK 5
#define WH_MSGFILTER (-1)
#define WH_GETMESSAGE 3
#define WH_CALLWNDPROC 4
#define WH_CBT 5
#define WH_SYSMSGFILTER 6
#define WH_MOUSE 7
#define WH_CALLWNDPROCRET 12
#define WH_KEYBOARD_LL 13
#define WH_MOUSE_LL 14
#define HCBT_MOVESIZE 0
#define HCBT_MINMAX 1
#define HCBT_SETFOCUS 9
#define HCBT_CREATEWND 3
#define HCBT_DESTROYWND 4
#define HCBT_ACTIVATE 5
#define HCBT_CLICKSKIPPED 6
#define HA W32K_HOOKPROC_CALLBACK_ARGUMENTS_SIZE   /* (what follows the arguments: lParam's contents) */

/* ---- the desktop's heap: first fit, in NOT's own list ---- */

static struct blk { struct blk *next; uint32_t off, size; } *free_list;

static void heap_init(void)
{
    free_list = calloc(1, sizeof *free_list);
    free_list->off = OFF_DESK;
    free_list->size = W32K_SIZE - OFF_DESK;
}

/* a block of n bytes, zeroed (0: none); its size kept in the 16 bytes before it (NOT's, not user32's) */
static uint32_t heap_alloc(uint32_t n)
{
    n = (n + 16 + 15) & ~15u;
    for (struct blk **e = &free_list; *e; e = &(*e)->next) {
        struct blk *b = *e;
        if (b->size < n)
            continue;
        uint32_t off = b->off;
        b->off += n;
        b->size -= n;
        if (!b->size) {
            *e = b->next;
            free(b);
        }
        memset(AREA(off), 0, n);
        A32(off) = n;
        return off + 16;
    }
    return 0;
}

static void heap_free(uint32_t at)
{
    if (!at)
        return;
    uint32_t off = at - 16, n = A32(off);
    memset(AREA(off), 0, n);
    struct blk **e = &free_list;
    while (*e && (*e)->off < off)
        e = &(*e)->next;
    struct blk *b = malloc(sizeof *b);
    if (!b)
        return;                         /* (lost: rare) */
    b->off = off;
    b->size = n;
    b->next = *e;
    *e = b;
    /* (merged with its neighbours) */
    for (struct blk *p = free_list; p && p->next;)
        if (p->off + p->size == p->next->off) {
            struct blk *q = p->next;
            p->size += q->size;
            p->next = q->next;
            free(q);
        } else
            p = p->next;
}

/* ---- USER's handle table ---- */

#define HE(i) (OFF_HE + (uint32_t)(i) * W32K_USER_HANDLE_ENTRY_SIZE)

static uint64_t handle_make(int type, uint32_t obj, uint64_t owner)
{
    for (uint32_t i = 0; i < N_HE; i++) {
        uint32_t e = HE(i);
        if (*AREA(e + W32K_USER_HANDLE_ENTRY_type) != TYPE_FREE || A64(e + W32K_USER_HANDLE_ENTRY_ptr))
            continue;
        uint16_t *gen = (uint16_t *)AREA(e + W32K_USER_HANDLE_ENTRY_generation);
        if (!*gen || *gen == 0xFFFF)
            *gen = 1;
        A64(e + W32K_USER_HANDLE_ENTRY_ptr) = SP(obj);
        A64(e + W32K_USER_HANDLE_ENTRY_pi) = owner;
        if (i >= w32k_user_hw)
            w32k_user_hw = i + 1;           /* (the i386 mirror's: entries above never used) */
        *AREA(e + W32K_USER_HANDLE_ENTRY_flags) = 0;
        *AREA(e + W32K_USER_HANDLE_ENTRY_type) = (uint8_t)type;
        uint32_t nb = A32(OFF_HT + W32K_USER_HANDLE_TABLE_nb_handles);
        if (i + 1 > nb)
            A32(OFF_HT + W32K_USER_HANDLE_TABLE_nb_handles) = i + 1;
        return (uint64_t)*gen << 16 | (FIRST_USER_HANDLE + 2 * i);
    }
    return 0;
}

/* the entry of a handle of that type (generation 0 or 0xFFFF: any), else -1 */
static int64_t handle_entry(uint64_t h, int type)
{
    int64_t i = (int64_t)(((h & 0xFFFF) - FIRST_USER_HANDLE) >> 1);
    if ((h & 0xFFFF) < FIRST_USER_HANDLE || i >= N_HE)
        return -1;
    uint32_t e = HE(i);
    uint16_t g = (uint16_t)(h >> 16), gen = *(uint16_t *)AREA(e + W32K_USER_HANDLE_ENTRY_generation);
    if (*AREA(e + W32K_USER_HANDLE_ENTRY_type) != type || !A64(e + W32K_USER_HANDLE_ENTRY_ptr) ||
        (g && g != 0xFFFF && g != gen))
        return -1;
    return i;
}

static void handle_drop(uint64_t h)
{
    int64_t i = (int64_t)(((h & 0xFFFF) - FIRST_USER_HANDLE) >> 1);
    if (i < 0 || i >= N_HE)
        return;
    uint32_t e = HE(i);
    uint16_t *gen = (uint16_t *)AREA(e + W32K_USER_HANDLE_ENTRY_generation);
    A64(e + W32K_USER_HANDLE_ENTRY_ptr) = 0;
    A64(e + W32K_USER_HANDLE_ENTRY_pi) = 0;
    *AREA(e + W32K_USER_HANDLE_ENTRY_type) = TYPE_FREE;
    *gen = (uint16_t)(*gen + 1);
}

/* for nt_menu.c: the desktop's heap and the handle table */
uint32_t w32k_alloc(uint32_t n) { return heap_alloc(n); }
void w32k_free(uint32_t off) { heap_free(off); }
uint64_t w32k_handle_new(int type, uint32_t obj) { return handle_make(type, obj, 0); }
void w32k_handle_free(uint64_t h) { handle_drop(h); }
uint32_t w32k_handle_obj(uint64_t h, int type)
{
    int64_t i = handle_entry(h, type);
    return i < 0 ? 0 : OFF(A64(HE(i) + W32K_USER_HANDLE_ENTRY_ptr));
}
uint64_t w32k_handle_of(uint32_t obj) { return A64(obj); }     /* (every object's head: its handle first) */

/* ---- GUI threads ---- */

struct qmsg { struct qmsg *next; uint64_t hwnd, wp, lp; uint32_t msg, time;
              int hittest, has_pt, mact, input; int32_t sx, sy, hx, hy; };   /* (input: the mouse's or keyboard's) */     /* (mact: a button down, WM_MOUSEACTIVATE first) */   /* (hx hy: the host's point then) */    /* (a mouse message NOT aimed by the point: its window's WM_NCHITTEST
                                                    decides, in its thread, when taken; sx sy the screen point) */

/* a GetMessage/PeekMessage: where its MSG goes, its window, range, PeekMessage's flags */
struct rq { uint64_t at, hwnd; uint32_t lo, hi, flags; int peek; };   /* (peek 2: WaitMessage's: no message out) */
struct sentmsg;
struct waiter;

#define NGTHR 256
static struct gthr {
    int pid, tid;
    uint64_t teb;                       /* (its CLIENTINFO's there: hKL kept the host's) */
    uint32_t ti, cti;                   /* THREADINFO (a name), CLIENTTHREADINFO: offsets */
    struct qmsg *posted, **posted_end;
    struct call *getting;               /* in NtUserGetMessage, waiting */
    struct rq getting_rq;
    struct sentmsg *sent, **sent_end;   /* messages other threads sent it, waiting for it */
    struct waiter *waiting;             /* its own sends to other threads, waiting for their answers (the last on top) */
    struct waiter *asyncs, **asyncs_end;    /* its SendMessageCallback's answers: its callbacks to call */
    int quit;
    uint32_t quit_code;
    struct obj *wake_o;                 /* MsgWaitForMultipleObjects' event (its handle wake_h in the thread's process,
                                           made once, kept: ReactOS's queue event's) and the mask it waits for */
    uint64_t wake_h;
    uint32_t wake_mask;                 /* (QS_ bits | MWMO_ flags << 16; 0: none) */
    int wake_set;                       /* (what it was last set to) */
    struct caret {                      /* its caret (hwnd 0: none): where, shown (hidden 0), drawn now (on) */
        uint64_t hwnd, next;
        int32_t r[4];
        int hidden, on;
        uint32_t *mask;                 /* (what it XORs, r's size: a bitmap's pixels, or gray; 0: all white) */
    } caret;
} gthr[NGTHR];

uint32_t win_cti(int i)                 /* (nt_w32k32.c's mirror: each GUI thread's CLIENTTHREADINFO) */
{
    return i < 0 || i >= NGTHR ? (uint32_t)-1 : gthr[i].pid ? gthr[i].cti : 0;
}

static struct gproc { int pid; uint32_t ppi; } gproc[64];
static int sent_first(struct call *c, struct gthr *t, const struct rq *r);
static void sent_deliver(struct gthr *t);

static void caret_off_in(uint32_t w);
static void caret_clear(struct caret *k);
static void show_cmd_go(struct call *c, uint32_t w, uint32_t cmd, uint64_t value);
enum { CBT_FOCUS = 1, CBT_ACTIVE, CBT_FOREGROUND, CBT_MINMAX };
struct cbtgo;
static void cbt_go(struct call *c, struct cbtgo *g);
/* a window procedure's LRESULT at a program's ResultInfo: its pointer size (4 bytes in a WoW64 process's, 0200) */
static int poke_lr(int pid, uint64_t at, const uint64_t *v)
{
    return poke(pid, at, v, w32k_wow(pid) ? 4 : 8);
}

static void cbt_begin(struct call *c, int kind, uint32_t w, uint32_t cmd, int dwp, uint64_t result_at, uint64_t value);
static int hooked(struct call *c, int id);
static int hook_first(struct call *c, int id, int code, uint64_t wp, uint64_t lp, int lp_off, const void *extra,
                      uint32_t esize, callback_k *k, void *state);
static uint64_t hook_result(const void *res, uint32_t len);
static void hooks_process_gone(int pid);
static void caret_scrolled(uint32_t w, const int32_t a[4], int32_t dx, int32_t dy);
static void accel_process_gone(int pid);
static void enable_window(struct call *c, uint32_t w, int enable);
static void caret_tick(uint64_t now);
static int caret_pos(struct call *c, int32_t x, int32_t y);
static int caret_destroy(struct call *c);

static uint64_t kl_hkl[4] = { 0x04090409 };     /* the host's keyboard layouts' HKLs (win_layout), the active */
static uint8_t kl_cs[4];                        /* (their charsets: WM_INPUTLANGCHANGE's wParam) */
static int kl_n = 1, kl_cur;
static uint32_t desk_info, desk_wnd;    /* DESKTOPINFO, the desktop window: offsets */
uint32_t w32k_desk_info(void) { return desk_info; }
static uint64_t desk_hwnd;

static uint32_t ppi_of(int pid)
{
    struct gproc *f = 0;
    for (int i = 0; i < 64; i++) {
        if (gproc[i].pid == pid)
            return gproc[i].ppi;
        if (!gproc[i].pid && !f)
            f = &gproc[i];
    }
    if (!f || !(f->ppi = heap_alloc(64)))
        return 0;
    f->pid = pid;
    return f->ppi;
}

static uint32_t now_ms(void)
{
    return (uint32_t)(not_mono() / 1000000);
}

static void set_last_error(struct call *c, uint32_t e)
{
    if (c->q.teb)
        poke(c->q.pid, c->q.teb + W32K_TEB_LastErrorValue, &e, 4);
    if (c->q.teb && w32k_wow(c->q.pid))  /* (a 32-bit program's own, its TEB32's: 0203) */
        poke(c->q.pid, c->q.teb + W32K_TEB32_OFFSET + W32K32_TEB_LastErrorValue, &e, 4);
}

/* the calling thread as a GUI thread: made at its first such call (its TEB filled in) */
static struct gthr *gui_thread(struct call *c)
{
    struct gthr *f = 0;
    for (int i = 0; i < NGTHR; i++) {
        if (gthr[i].pid == c->q.pid && gthr[i].tid == c->q.tid)
            return &gthr[i];
        if (!gthr[i].pid && !f)
            f = &gthr[i];
    }
    uint64_t base = w32k_view(c->q.pid);
    uint32_t ppi = ppi_of(c->q.pid);
    if (!f || !base || !ppi || !c->q.teb)
        return 0;
    memset(f, 0, sizeof *f);
    if (!(f->ti = heap_alloc(64)) || !(f->cti = heap_alloc(W32K_CLIENTTHREADINFO_SIZE))) {
        heap_free(f->ti);
        return 0;
    }
    f->pid = c->q.pid;
    f->tid = c->q.tid;
    f->teb = c->q.teb;
    f->posted_end = &f->posted;
    uint64_t teb = c->q.teb, srv = w32k_server(c->q.pid);   /* (a WoW64 thread's: the i386 area's, 0203) */
    uint64_t ti = srv + f->ti, deskinfo = base + desk_info, delta = srv - base, cti = base + f->cti;
    uint64_t pp = srv + ppi, hkl = kl_hkl[kl_cur];
    uint32_t ver = 0x0600;
    uint16_t cp = 1252;
    if (srv == W32K_SERVER32)
        delta = (uint32_t)delta;
    poke(c->q.pid, teb + W32K_TEB_Win32ThreadInfo, &ti, 8);
    if (srv == W32K_SERVER32) {
        uint32_t ti32 = (uint32_t)ti;
        poke(c->q.pid, teb + W32K_TEB32_OFFSET + W32K32_TEB_Win32ThreadInfo, &ti32, 4);
    }
    ci_poke(c->q.pid, teb, W32K_CLIENTINFO_pDeskInfo, &deskinfo, 8);
    ci_poke(c->q.pid, teb, W32K_CLIENTINFO_ulClientDelta, &delta, 8);
    ci_poke(c->q.pid, teb, W32K_CLIENTINFO_pClientThreadInfo, &cti, 8);
    ci_poke(c->q.pid, teb, W32K_CLIENTINFO_ppi, &pp, 8);
    ci_poke(c->q.pid, teb, W32K_CLIENTINFO_dwExpWinVer, &ver, 4);
    ci_poke(c->q.pid, teb, W32K_CLIENTINFO_hKL, &hkl, 8);
    ci_poke(c->q.pid, teb, W32K_CLIENTINFO_CodePage, &cp, 2);
    return f;
}

static struct gthr *gthr_of(uint64_t ti)
{
    for (int i = 0; i < NGTHR; i++)
        if (gthr[i].pid && SP(gthr[i].ti) == ti)
            return &gthr[i];
    return 0;
}

static int paint_pending(struct gthr *t);
static void wake_check(struct gthr *t);

/* the queue's bits user32 reads (GetQueueStatus, PeekMessage's shortcut) */
static void queue_bits(struct gthr *t)
{
    uint16_t *wk = (uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsWakeBits);
    if (paint_pending(t)) {
        *wk |= QS_PAINT;
        *(uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsChangeBits) |= QS_PAINT;
    }
    uint16_t *wake = (uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsWakeBits);
    uint16_t *change = (uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsChangeBits);
    /* (what is gone: its wake and change bits both, as win32k's ClearMsgBitsMask. A change bit left set made
       user32's MsgWaitForMultipleObjectsEx return at once, forever: Inno Setup's loader spun, its child's end
       never seen) */
    if (!paint_pending(t))
        *wake &= (uint16_t)~QS_PAINT, *change &= (uint16_t)~QS_PAINT;
    if (t->posted || t->quit) {
        *wake |= QS_POSTMESSAGE | QS_ALLPOSTMESSAGE;
        *change |= QS_POSTMESSAGE | QS_ALLPOSTMESSAGE;
    } else
        *wake &= (uint16_t)~(QS_POSTMESSAGE | QS_ALLPOSTMESSAGE), *change &= (uint16_t)~(QS_POSTMESSAGE | QS_ALLPOSTMESSAGE);
    if (t->sent || t->asyncs) {         /* QS_SENDMESSAGE: other threads' sends waiting for it */
        *wake |= 0x0040;
        *change |= 0x0040;
    } else
        *wake &= (uint16_t)~0x0040, *change &= (uint16_t)~0x0040;
    wake_check(t);
}

/* the thread's MsgWaitForMultipleObjects event: set when what it waits for came (its change bits, or with
   MWMO_INPUTAVAILABLE its wake bits; posted messages wake any input mask: a spurious wake is allowed, user32 then
   looks), else reset */
static void wake_check(struct gthr *t)
{
    if (!t->wake_o)
        return;
    uint16_t m = (uint16_t)t->wake_mask;
    uint16_t bits = *(uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsChangeBits);
    if (t->wake_mask >> 16 & 4)         /* MWMO_INPUTAVAILABLE */
        bits |= *(uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsWakeBits);
    if (t->posted || t->quit)
        bits |= 0x04FF;
    int set = m && (bits & m);
    if (set != t->wake_set) {
        t->wake_set = set;
        event_obj_set(t->wake_o, set);
    }
}

/* ---- class names: atoms (win32k's own table) ---- */

#define NATOM 1024
static char *atoms[NATOM];              /* atom 0xC000 + i */

static uint16_t atom_find(const char *name, int add)
{
    for (int i = 0; i < NATOM; i++)
        if (atoms[i] && !strcasecmp(atoms[i], name))
            return (uint16_t)(0xC000 + i);
    if (add)
        for (int i = 0; i < NATOM; i++)
            if (!atoms[i]) {
                atoms[i] = strdup(name);
                if (getenv("NOT_WATCH"))
                    fprintf(stderr, "not: atom %#x: %s\n", 0xC000 + i, name);
                return atoms[i] ? (uint16_t)(0xC000 + i) : 0;
            }
    return 0;
}

/* a class name as user32 passes it (a UNICODE_STRING, or its Buffer an atom): its atom (0: unknown) */
static uint16_t class_atom(struct call *c, uint64_t us, int add, char *name, size_t n)
{
    struct { uint16_t len, max; uint32_t pad; uint64_t buf; } u;
    if (!us || peek(c->q.pid, us, &u, sizeof u))
        return 0;
    if (!u.len && u.buf < 0x10000) {    /* (IS_ATOM) */
        if (name)
            snprintf(name, n, "#%u", (unsigned)u.buf);
        return (uint16_t)u.buf;
    }
    char tmp[512];
    if (!name) {
        name = tmp;
        n = sizeof tmp;
    }
    if (read_wstr(c, u.buf, u.len, name, n))
        return 0;
    return atom_find(name, add);
}

/* ---- classes ---- */

#define NCLASS 2048                     /* (the 2026 comctl32: some 60 classes in every GUI process, versioned ones too) */
static struct cls {
    int pid;                            /* (0: free) */
    uint16_t atom;
    uint64_t hmod;
    int global;
    uint32_t off;                       /* its CLS (and extra bytes) */
    uint32_t menu_name;                 /* its menu name's copy (0: none) */
} classes[NCLASS];

static void sys_classes(int pid);

static struct cls *class_find(int pid, uint16_t atom, uint64_t hmod)
{
    sys_classes(pid);
    struct cls *g = 0, *m = 0;          /* (win32k's: the module's local class, then a global one: of the
                                           module, or any) */
    for (int i = 0; i < NCLASS; i++) {
        struct cls *k = &classes[i];
        if (!k->pid || k->atom != atom || k->pid != pid)
            continue;
        if (k->hmod == hmod || !hmod) {
            if (!k->global)
                return k;
            m = k;
        } else if (k->global)
            g = k;
    }
    return m ? m : g;
}

/* a class of the name in the way of a new one (UserRegisterClass's): a local one of the module, for a global one
   any global one */
static struct cls *class_clash(int pid, uint16_t atom, uint64_t hmod, int global)
{
    for (int i = 0; i < NCLASS; i++) {
        struct cls *k = &classes[i];
        if (k->pid == pid && k->atom == atom && ((!k->global && k->hmod == hmod) || (global && k->global)))
            return k;
    }
    return 0;
}

/* win32k's own classes, each process's (ReactOS's DefaultServerClasses that NOT does not keep itself): their
   procedures user32's (SERVERINFO's apfnClientW: PFNCLIENT's), as user32 sees them anyway */
#define FNID_SCROLLBAR 0x029A
#define FNID_MESSAGEWND 0x029F
static void sys_classes(int pid)
{
    static const struct { const char *name; uint32_t style, extra, fnid, pfn; } sc[] = {
        { "ScrollBar", 0x0008 | 0x0001 | 0x0002 | 0x0080, 8 + 64, FNID_SCROLLBAR, 0 },   /* (DBLCLKS, V/HREDRAW,
                                                       PARENTDC; SBWND's fVert, wDisableFlags, SBCALC) */
        { "Message", CS_GLOBALCLASS, 0, FNID_MESSAGEWND, 5 },
    };
    uint64_t pfn0 = A64(OFF_SI + W32K_SERVERINFO_apfnClientW);
    int wow = w32k_wow(pid);
    if (!pfn0 || (wow && !w32k32_pfn(0, 0)))     /* (user32 not started yet; a 32-bit process's: its own's procedures
                                           not told yet) */
        return;
    for (int i = 0; i < NCLASS; i++)
        if (classes[i].pid == pid && A32(classes[i].off + W32K_CLS_fnid) == FNID_SCROLLBAR)
            return;
    for (size_t j = 0; j < sizeof sc / sizeof sc[0]; j++) {
        struct cls *k = 0;
        for (int i = 0; i < NCLASS && !k; i++)
            if (!classes[i].pid)
                k = &classes[i];
        uint16_t atom = atom_find(sc[j].name, 1);
        uint32_t o = k && atom ? heap_alloc(W32K_CLS_SIZE) : 0;
        if (!o)
            return;
        k->pid = pid;
        k->atom = atom;
        k->hmod = user32_hmod;
        k->global = 1;                  /* (found whatever module is asked: system classes) */
        k->off = o;
        k->menu_name = 0;
        *(uint16_t *)AREA(o + W32K_CLS_atomClassName) = atom;
        *(uint16_t *)AREA(o + W32K_CLS_atomNVClassName) = atom;
        A32(o + W32K_CLS_fnid) = sc[j].fnid;
        A64(o + W32K_CLS_rpdeskParent) = SP(desk_info);
        A64(o + W32K_CLS_pclsBase) = SP(o);
        A32(o + W32K_CLS_style) = sc[j].style;
        A64(o + W32K_CLS_lpfnWndProc) = wow ? w32k32_pfn(0, (int)sc[j].pfn)     /* (a 32-bit process's: its i386
                                           user32's, not x64's cut to 32 bits: comctl32's theming called ScrollBar's
                                           procedure so and jumped nowhere, Audacity's 32-bit build) */
                                            : A64(OFF_SI + W32K_SERVERINFO_apfnClientW + 8 * sc[j].pfn);
        A32(o + W32K_CLS_cbwndExtra) = sc[j].extra;
        A64(o + W32K_CLS_hModule) = user32_hmod;
        A64(o + W32K_CLS_spcur) = cursor_obj(cursor_system(32512));
        AREA(o + W32K_CLS_Unicode_BIT / 8)[0] |= (uint8_t)(1 << (W32K_CLS_Unicode_BIT % 8));
        AREA(o + W32K_CLS_Global_BIT / 8)[0] |= (uint8_t)(1 << (W32K_CLS_Global_BIT % 8));
    }
}

/* NtUserRegisterClassExWOW(WNDCLASSEXW *, ClassName, ClsVersion, CLSMENUNAME *, fnid, flags, wow *) */
void nt_user_register_class_ex_wow(struct call *c)
{
    uint8_t wc[80];
    char name[256];
    if (!gui_thread(c) || peek(c->q.pid, arg(c, 0), wc, sizeof wc)) {
        done_value(c, 0);
        return;
    }
    uint16_t atom = class_atom(c, arg(c, 1), 1, name, sizeof name);
    uint16_t vatom = arg(c, 2) ? class_atom(c, arg(c, 2), 1, 0, 0) : atom;  /* ("6.0.2600.2982!Edit": comctl32's
                                           classes as an activation context names them; found by that) */
    if (!vatom)
        vatom = atom;
    uint64_t hmod = *(uint64_t *)(wc + 24);
    uint32_t style = *(uint32_t *)(wc + 4), fnid = (uint32_t)arg(c, 4), flags = (uint32_t)arg(c, 5);
    int32_t cls_extra = *(int32_t *)(wc + 16), wnd_extra = *(int32_t *)(wc + 20);
    if (!atom || cls_extra < 0 || wnd_extra < 0 || cls_extra > 4096 || wnd_extra > 4096) {
        done_value(c, 0);
        return;
    }
    struct cls *k = class_clash(c->q.pid, vatom, hmod, (style & CS_GLOBALCLASS) != 0);
    if (k) {
        if (verbose || traced("NtUserRegisterClass"))
            fprintf(stderr, "not:   class %s (%#x) exists (module %#lx, its %#lx)\n", name, vatom, (unsigned long)hmod, (unsigned long)k->hmod);
        set_last_error(c, ERROR_CLASS_ALREADY_EXISTS);
        done_value(c, 0);
        return;
    }
    k = 0;
    for (int i = 0; i < NCLASS && !k; i++)
        if (!classes[i].pid)
            k = &classes[i];
    uint32_t o = k ? heap_alloc(W32K_CLS_SIZE + (uint32_t)cls_extra) : 0;
    if (!o) {
        fprintf(stderr, "not: class %s: %s\n", name, k ? "no shared heap left" : "class table full");
        static int told;
        if (!k && !told++) {            /* (once: who holds them, a process's classes kept past its end?) */
            for (int i = 0; i < NCLASS; i++) {
                int pid = classes[i].pid, n = 0, seen = 0;
                for (int j = 0; j < i && !seen; j++)
                    seen = classes[j].pid == pid;
                if (seen)
                    continue;
                for (int j = i; j < NCLASS; j++)
                    n += classes[j].pid == pid;
                fprintf(stderr, "not: classes: process %d holds %d%s\n", pid, n, process_alive(pid) ? "" : " (gone)");
            }
        }
        done_value(c, 0);
        return;
    }
    k->pid = c->q.pid;
    k->atom = vatom;
    k->hmod = hmod;
    k->global = (style & CS_GLOBALCLASS) != 0;
    k->off = o;
    k->menu_name = 0;
    *(uint16_t *)AREA(o + W32K_CLS_atomClassName) = vatom;
    *(uint16_t *)AREA(o + W32K_CLS_atomNVClassName) = atom;
    A32(o + W32K_CLS_fnid) = fnid;
    A64(o + W32K_CLS_rpdeskParent) = SP(desk_info);
    A32(o + W32K_CLS_CSF_flags) = flags;
    A64(o + W32K_CLS_pclsBase) = SP(o);
    A32(o + W32K_CLS_style) = style;
    A64(o + W32K_CLS_lpfnWndProc) = *(uint64_t *)(wc + 8);
    A32(o + W32K_CLS_cbclsExtra) = (uint32_t)cls_extra;
    A32(o + W32K_CLS_cbwndExtra) = (uint32_t)wnd_extra;
    A64(o + W32K_CLS_hModule) = hmod;
    A64(o + W32K_CLS_hbrBackground) = *(uint64_t *)(wc + 48);
    A64(o + W32K_CLS_spicn) = cursor_obj(*(uint64_t *)(wc + 32));       /* (icons and cursors: nt_cursor.c's) */
    A64(o + W32K_CLS_spcur) = cursor_obj(*(uint64_t *)(wc + 40));
    A64(o + W32K_CLS_spicnSm) = cursor_obj(*(uint64_t *)(wc + 72));
    uint64_t mn = arg(c, 3);
    uint64_t names[2] = { 0, 0 };
    if (mn && !peek(c->q.pid, mn, names, sizeof names)) {
        A64(o + W32K_CLS_lpszClientAnsiMenuName) = names[0];
        A64(o + W32K_CLS_lpszClientUnicodeMenuName) = names[1];
    }
    int unicode = !(flags & CSF_ANSIPROC);
    AREA(o + W32K_CLS_Unicode_BIT / 8)[0] |= (uint8_t)((unicode ? 1 : 0) << (W32K_CLS_Unicode_BIT % 8));
    if (k->global)
        AREA(o + W32K_CLS_Global_BIT / 8)[0] |= (uint8_t)(1 << (W32K_CLS_Global_BIT % 8));
    if (verbose || traced("NtUserRegisterClass"))
        fprintf(stderr, "not:   class %s (%#x, version's %#x), fnid %#x, module %#lx\n", name, atom, vatom, fnid, (unsigned long)hmod);
    done_value(c, atom);
}

/* NtUserUnregisterClass(name or atom (UNICODE_STRING), hInstance, CLSMENUNAME * (user32: 0)): the process's class
   of the module (a local one first, as found); its windows still there: ERROR_CLASS_HAS_WINDOWS */
void nt_user_unregister_class(struct call *c)
{
    uint16_t atom = class_atom(c, arg(c, 0), 0, 0, 0);
    struct cls *k = atom ? class_find(c->q.pid, atom, arg(c, 1)) : 0;
    if (!k || k->pid != c->q.pid || (arg(c, 1) && k->hmod != arg(c, 1)) || k->hmod == user32_hmod) {
        set_last_error(c, ERROR_CLASS_DOES_NOT_EXIST);
        done_value(c, 0);
        return;
    }
    for (uint32_t e = 0; e < N_HE; e++)
        if (*AREA(HE(e) + W32K_USER_HANDLE_ENTRY_type) == TYPE_WINDOW &&
            A64(OFF(A64(HE(e) + W32K_USER_HANDLE_ENTRY_ptr)) + W32K_WND_pcls) == SP(k->off)) {
            set_last_error(c, 1412);    /* ERROR_CLASS_HAS_WINDOWS */
            done_value(c, 0);
            return;
        }
    heap_free(k->off);
    if (k->menu_name)
        heap_free(k->menu_name);
    memset(k, 0, sizeof *k);
    done_value(c, 1);
}

/* NtUserGetClassInfo(hInstance, ClassName, WNDCLASSEXW *, LPWSTR *menu name, ansi) */
void nt_user_get_class_info(struct call *c)
{
    uint16_t atom = class_atom(c, arg(c, 1), 0, 0, 0);
    struct cls *k = atom ? class_find(c->q.pid, atom, arg(c, 0)) : 0;
    if (!k) {
        set_last_error(c, ERROR_CLASS_DOES_NOT_EXIST);
        done_value(c, 0);
        return;
    }
    uint32_t o = k->off;
    uint8_t wc[80] = { 0 };
    *(uint32_t *)wc = 80;
    *(uint32_t *)(wc + 4) = A32(o + W32K_CLS_style);
    *(uint64_t *)(wc + 8) = A64(o + W32K_CLS_lpfnWndProc);
    *(uint32_t *)(wc + 16) = A32(o + W32K_CLS_cbclsExtra);
    *(uint32_t *)(wc + 20) = A32(o + W32K_CLS_cbwndExtra);
    *(uint64_t *)(wc + 24) = k->hmod;
    *(uint64_t *)(wc + 32) = cursor_handle(A64(o + W32K_CLS_spicn));
    *(uint64_t *)(wc + 40) = cursor_handle(A64(o + W32K_CLS_spcur));
    *(uint64_t *)(wc + 48) = A64(o + W32K_CLS_hbrBackground);
    *(uint64_t *)(wc + 64) = atom;
    *(uint64_t *)(wc + 72) = cursor_handle(A64(o + W32K_CLS_spicnSm));      /* lpszClassName: (user32 puts the caller's back) */
    uint64_t menu = A64(o + ((uint32_t)arg(c, 4) ? W32K_CLS_lpszClientAnsiMenuName : W32K_CLS_lpszClientUnicodeMenuName));
    if (poke(c->q.pid, arg(c, 2), wc, sizeof wc) || (arg(c, 3) && poke(c->q.pid, arg(c, 3), &menu, 8))) {
        done_value(c, 0);
        return;
    }
    done_value(c, atom);
}


/* ---- windows ---- */

#define WND(o, f) ((o) + W32K_WND_##f)

static uint32_t wnd_of(uint64_t hwnd)
{
    int64_t i = handle_entry(hwnd, TYPE_WINDOW);
    return i < 0 ? 0 : OFF(A64(HE(i) + W32K_USER_HANDLE_ENTRY_ptr));
}

static uint64_t hwnd_of(uint32_t w)
{
    return w ? A64(WND(w, head) + W32K_THRDESKHEAD_h) : 0;
}

static uint32_t live_wnd(uint64_t hwnd);

/* ---- window properties (SetProp): PROPERTYs on the window's list in the desktop heap, which user32's GetProp
   reads itself ---- */

#define PROP_SIZE 32                    /* PROPERTY: LIST_ENTRY, Data, Atom, fs */

static void props_init(uint32_t w)      /* (an empty list: user32 reads its head even then) */
{
    A64(WND(w, PropListHead)) = A64(WND(w, PropListHead) + 8) = SP(WND(w, PropListHead));
    A32(WND(w, PropListItems)) = 0;
}

static uint32_t prop_find_as(uint32_t w, uint16_t atom, int sys)
{
    uint32_t head = WND(w, PropListHead);
    uint64_t e = A64(head);
    for (uint32_t i = 0; e && OFF(e) != head && i < A32(WND(w, PropListItems)); i++, e = A64(OFF(e)))
        if (*(uint16_t *)AREA(OFF(e) + 24) == atom && !(*(uint16_t *)AREA(OFF(e) + 26) & 1 /* PROPERTY_FLAG_SYSTEM */) == !sys)
            return OFF(e);
    return 0;
}

static uint32_t prop_find(uint32_t w, uint16_t atom)
{
    return prop_find_as(w, atom, 0);
}

/* a property set (sys: the system's, which GetProp does not see); 0: no room */
static int prop_set(uint32_t w, uint16_t atom, uint64_t data, int sys)
{
    uint32_t p = prop_find_as(w, atom, sys);
    if (!p) {
        uint32_t head = WND(w, PropListHead);
        if (!(p = heap_alloc(PROP_SIZE)))
            return 0;
        if (!A64(head))
            props_init(w);
        uint64_t first = A64(head);     /* (first on the list) */
        A64(p) = first;
        A64(p + 8) = SP(head);
        A64(OFF(first) + 8) = SP(p);
        A64(head) = SP(p);
        *(uint16_t *)AREA(p + 24) = atom;
        *(uint16_t *)AREA(p + 26) = sys ? 1 : 0;
        A32(WND(w, PropListItems))++;
    }
    A64(p + 16) = data;
    return 1;
}

static void prop_unlink(uint32_t w, uint32_t p)
{
    uint64_t next = A64(p), prev = A64(p + 8);
    A64(OFF(prev)) = next;
    A64(OFF(next) + 8) = prev;
    A32(WND(w, PropListItems))--;
    heap_free(p);
}

static void props_free(uint32_t w)
{
    uint32_t head = WND(w, PropListHead);
    if (!A64(head))
        return;
    while (A32(WND(w, PropListItems)) && OFF(A64(head)) != head)
        prop_unlink(w, OFF(A64(head)));
}

/* NtUserSetProp(hwnd, atom, data) */
void nt_user_set_prop(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    uint16_t atom = (uint16_t)arg(c, 1);
    if (!w || !atom) {
        set_last_error(c, w ? 87 : ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    done_value(c, (uint64_t)prop_set(w, atom, arg(c, 2), 0));
}

/* NtUserRemoveProp(hwnd, atom): its data */
void nt_user_remove_prop(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    uint32_t p = w ? prop_find(w, (uint16_t)arg(c, 1)) : 0;
    uint64_t data = p ? A64(p + 16) : 0;
    if (p)
        prop_unlink(w, p);
    done_value(c, data);
}

/* NtUserBuildPropList(hwnd, PROPLISTITEM { ATOM; HANDLE } *, size in bytes, DWORD *count), as ReactOS's win32k: no
   buffer, the bytes all its properties take (its count times the item's size: 8 bytes for a 32-bit caller, whose
   items nt_w32k32.c's overlay makes 16 here); a buffer, the items in it (system ones left out). (Was taken as a
   count, so user32's buffer of "count" bytes was overrun: doublecmd32's heap, 0226) */
void nt_user_build_prop_list(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    if (!w) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint32_t n = A32(WND(w, PropListItems)), size = (uint32_t)arg(c, 2), k = 0;
    uint64_t buf = arg(c, 1);
    if (buf) {
        if (!size || size % 16) {
            done(c, STATUS_INVALID_PARAMETER);
            return;
        }
        uint32_t head = WND(w, PropListHead);
        uint64_t e = A64(head);
        for (uint32_t i = 0; e && OFF(e) != head && i < n && size >= 16; i++, e = A64(OFF(e))) {
            if (*(uint16_t *)AREA(OFF(e) + 26) & 1)     /* (PROPERTY_FLAG_SYSTEM) */
                continue;
            uint64_t item[2] = { *(uint16_t *)AREA(OFF(e) + 24), A64(OFF(e) + 16) };
            if (poke(c->q.pid, buf + 16 * (uint64_t)k++, item, 16)) {
                done(c, STATUS_ACCESS_VIOLATION);
                return;
            }
            size -= 16;
        }
    }
    uint32_t cnt = buf ? k : n * (c->wow ? 8 : 16);
    if (arg(c, 3) && poke(c->q.pid, arg(c, 3), &cnt, 4)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, 0);
}

static void desktop_init(void)
{
    desk_info = heap_alloc(W32K_DESKTOPINFO_SIZE);
    desk_wnd = heap_alloc(W32K_WND_SIZE);
    if (!desk_info || !desk_wnd)
        return;
    A64(desk_info + W32K_DESKTOPINFO_pvDesktopBase) = SP(OFF_DESK);
    A64(desk_info + W32K_DESKTOPINFO_pvDesktopLimit) = SP(W32K_SIZE);
    A64(desk_info + W32K_DESKTOPINFO_spwnd) = SP(desk_wnd);
    desk_hwnd = handle_make(TYPE_WINDOW, desk_wnd, 0);
    props_init(desk_wnd);
    uint32_t w = desk_wnd;
    A64(WND(w, head) + W32K_THRDESKHEAD_h) = desk_hwnd;
    A64(WND(w, head) + W32K_THRDESKHEAD_rpdesk) = SP(desk_info);
    A64(WND(w, head) + W32K_THRDESKHEAD_pSelf) = SP(w);
    A32(WND(w, style)) = WS_POPUP | WS_VISIBLE | 0x02000000u /* WS_CLIPCHILDREN */;
    A32(WND(w, fnid)) = FNID_DESKTOP;
    int32_t scr[4] = { 0, 0, (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet),
                       (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet + 4) };
    memcpy(AREA(WND(w, rcWindow)), scr, 16);
    memcpy(AREA(WND(w, rcClient)), scr, 16);
}

/* (the window at w: out of its parent's list, its handle and memory gone) */
static void paint_forget(uint32_t w);

/* the active top-level window (its frame drawn so): the one shown last (activation proper,
   WM_ACTIVATE and the focus: later) */
static uint32_t active_wnd;
static uint32_t focus_wnd, capture_wnd;
static void input_forget(uint32_t w);
#define WS_MINIMIZE 0x20000000u
#define SW_STATE_MIN 1
#define SW_STATE_MAX 2
#define SW_STATE_RESTORE 3
static void wstate_run(struct call *c, uint32_t w, int what, uint64_t value, int sysc, uint64_t result_at);
static int32_t bar_height(void);
static int bar_rect(uint32_t w, int32_t r[4]);
static void bar_paint(uint32_t w);
static void ml_start_bar(struct call *c, uint32_t w, int32_t sx, int32_t sy, uint64_t result_at);
static void ml_start_key(struct call *c, uint32_t w, uint32_t ch, uint64_t result_at);
static void ml_start_sys(struct call *c, uint32_t w, int32_t sx, int32_t sy, int kbd, uint64_t result_at);
static void ml_start_sys_key(struct call *c, uint32_t w, uint64_t result_at);
#define HTMENU 5
static void frame_changed(struct call *c, uint32_t w);
static void frame_changed_v(struct call *c, uint32_t w, uint64_t value);
static void scrollbars_paint(uint32_t w);
static void sbstate_gone(uint32_t w);
static void sysmenu_gone(uint32_t w);
static void clip_window_gone(uint32_t w);
static void clip_process_gone(int pid);
static uint32_t clip_enum(struct call *c, uint32_t fmt);
static int sb_rect(uint32_t w, int bar, int32_t r[4], int32_t *arrow);
static void ml_gone(int pid);
static void dwp_paint(struct call *c, uint32_t w, uint64_t result_at);
/* NOT's own posted messages (never the program's): run in the thread when its GetMessage/PeekMessage takes them */
#define NOT_MSG_FIRST 0x80000000u
#define NOT_MSG_HOSTPOS 0x80000001u     /* the host's window manager moved or sized it: wp x y, lp cx cy */
#define NOT_MSG_ACTIVATE 0x80000002u    /* wp: the other window, bit 32 active, 33 another process, 34-35 WA_*;
                                           lp: the focus it had (deactivated) */
/* a GetMessage/PeekMessage: where its MSG goes, its window and range, PeekMessage's flags; what it took first (sent
   messages, an activation, the host's move, a mouse message's aim) done, it goes on looking: restart() */
static void retrieve(struct call *c, const struct rq *r);
static void restart(struct call *c, const struct rq *r, void *st);
static int input_hooked(struct call *c, struct qmsg *m, const struct rq *r);
static int host_pos(struct call *c, struct qmsg *m, const struct rq *r);
static int act_run(struct call *c, struct qmsg *m, const struct rq *r);
static int setcursor_first(struct call *c, struct qmsg *m, const struct rq *r);
static int timer_take(struct gthr *t, uint64_t hwnd, uint32_t lo, uint32_t hi, int remove, struct qmsg *out);
static void timers_forget(struct gthr *t, uint32_t w);
static void dwp_setcursor(struct call *c, uint32_t w, uint64_t wp, uint64_t lp, uint64_t result_at);
static void activate_how(uint32_t top, int how);
static void activate_other(uint32_t w);
static void focus_begin(struct call *c, uint32_t w, int dwp, uint64_t result_at);
static void work_area(int32_t r[4]);
static int32_t last_sx, last_sy, last_hx, last_hy;     /* (h: the host's point, the drags' unit) */
static uint32_t live_wnd(uint64_t hwnd);
static void activate(uint32_t top);

static void hotkeys_drop(struct gthr *t, uint64_t hwnd);
static void shape_gone(uint32_t w);
static int in_window(uint32_t w, int32_t sx, int32_t sy);

static void wnd_free(uint32_t w)
{
    hotkeys_drop(0, hwnd_of(w));
    shape_gone(w);
    if (A64(WND(w, pSBInfo)))           /* (its scroll bars' SBINFO) */
        heap_free(OFF(A64(WND(w, pSBInfo))));
    sbstate_gone(w);
    sysmenu_gone(w);
    clip_window_gone(w);
    props_free(w);
    timers_forget(0, w);
    paint_forget(w);
    if (active_wnd == w)
        active_wnd = 0;
    if (A64(desk_info + W32K_DESKTOPINFO_hShellWindow) == hwnd_of(w))   /* (the shell gone: GetShellWindow 0) */
        A64(desk_info + W32K_DESKTOPINFO_hShellWindow) = A64(desk_info + W32K_DESKTOPINFO_spwndShell) =
            A64(desk_info + W32K_DESKTOPINFO_hProgmanWindow) = 0;
    input_forget(w);
    gdi_window_gone(w);
    for (int i = 0; i < NGTHR; i++)     /* (a caret in it: gone with it) */
        if (gthr[i].pid && gthr[i].caret.hwnd == hwnd_of(w))
            caret_clear(&gthr[i].caret);
    for (uint64_t ch = A64(WND(w, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext)))
        A64(WND(OFF(ch), spwndParent)) = 0;     /* (children outliving it, on their way out: no parent to walk to) */
    uint32_t parent = A64(WND(w, spwndParent)) ? OFF(A64(WND(w, spwndParent))) : 0;
    uint64_t next = A64(WND(w, spwndNext)), prev = A64(WND(w, spwndPrev));
    if (prev)
        A64(WND(OFF(prev), spwndNext)) = next;
    else if (parent)
        A64(WND(parent, spwndChild)) = next;
    if (next)
        A64(WND(OFF(next), spwndPrev)) = prev;
    uint64_t name = A64(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Buffer);
    if (name)
        heap_free(OFF(name));
    handle_drop(hwnd_of(w));
    heap_free(w);
}

/* a window's text (UTF-16, n characters) as its strName (old one freed); -1: no room */
static int wnd_set_text(uint32_t w, const uint16_t *s, uint32_t n)
{
    uint32_t t = heap_alloc((n + 1) * 2);
    if (!t)
        return -1;
    memcpy(AREA(t), s, n * 2);
    uint64_t old = A64(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Buffer);
    if (old)
        heap_free(OFF(old));
    A32(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Length) = n * 2;
    A32(WND(w, strName) + W32K_LARGE_UNICODE_STRING_MaximumLength_BIT / 8) = (n + 1) * 2;  /* (bAnsi, the top bit: 0) */
    A64(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Buffer) = SP(t);
    return 0;
}

/* a window procedure called (USER32_CALLBACK_WINDOWPROC); lbuf: lParam's packed contents (-1 size: a value) */
static void wnd_call_raw(struct call *c, uint32_t w, uint32_t msg, uint64_t wp, uint64_t lp, const void *lbuf,
                         int32_t lsize, callback_k *k, void *state)
{
    size_t n = W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + (lsize > 0 ? (size_t)lsize : 0);
    uint8_t *a = calloc(1, n);
    if (!a) {
        k(c, state, 0, 0, STATUS_NO_MEMORY);
        return;
    }
    uint64_t hwnd = hwnd_of(w), base = w32k_view(c->q.pid);
    *(uint64_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Proc) = A64(WND(w, lpfnWndProc));
    if (traced("wndproc"))
        fprintf(stderr, "not: %d/%d wndproc %#llx(%#llx, %#x, %#llx, %#llx)\n", c->q.pid, c->q.tid,
                (unsigned long long)A64(WND(w, lpfnWndProc)), (unsigned long long)hwnd, msg,
                (unsigned long long)wp, (unsigned long long)lp);
    *(uint32_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_IsAnsiProc) = (A32(WND(w, state)) & WNDS_ANSIWINDOWPROC) != 0;
    *(uint64_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Wnd) = hwnd;
    *(uint32_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Msg) = msg;
    *(uint64_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_wParam) = wp;
    *(uint64_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_lParam) = lp;
    *(int32_t *)(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_lParamBufferSize) = lsize;
    if (lsize > 0)
        memcpy(a + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE, lbuf, (size_t)lsize);
    /* the CLIENTINFO's CallbackWnd: user32's shortcut to the window being called */
    uint64_t cw[2] = { hwnd, base + w };
    if (c->q.teb)
        ci_poke(c->q.pid, c->q.teb, W32K_CLIENTINFO_CallbackWnd, cw, sizeof cw);
    if (verbose)
        fprintf(stderr, "not:   message %#x to %#llx\n", msg, (unsigned long long)hwnd);
    user_callback(c, 0 /* USER32_CALLBACK_WINDOWPROC */, a, (uint32_t)n, k, state);
    free(a);
}

/* WH_CALLWNDPROC before a sent message, WH_CALLWNDPROCRET after (CWPSTRUCT, CWPRETSTRUCT; lParam's contents after) */
struct wcall {
    uint32_t w, msg;
    uint64_t wp, lp;
    int32_t lsize;
    callback_k *k;
    void *state;
    uint8_t *res;                       /* (the procedure's reply, kept through WH_CALLWNDPROCRET) */
    uint32_t len, status;
    uint8_t lbuf[];
};

static void wcall_after(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct wcall *x = state;
    callback_k *k = x->k;
    void *st = x->state;
    uint8_t *r = x->res;
    uint32_t rl = x->len, rs = x->status;
    callback_state_set(c, st);          /* (frees x) */
    k(c, st, r, rl, rs);
    free(r);
}

static uint64_t cb_result(const void *r, uint32_t len);

static void wcall_ret(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct wcall *x = state;
    x->res = len ? malloc(len) : 0;
    if (len && !x->res)
        len = 0;
    if (len)
        memcpy(x->res, res, len);
    x->len = len, x->status = status;
    size_t ls = x->lsize > 0 ? (size_t)x->lsize : 0;
    uint8_t *e = malloc(40 + ls);
    if (e) {                            /* CWPRETSTRUCT: lResult, lParam, wParam, message, hwnd */
        uint64_t v[5] = { cb_result(res, len), x->lp, x->wp, x->msg, hwnd_of(x->w) };
        memcpy(e, v, 40);
        if (ls)
            memcpy(e + 40, x->lbuf, ls);
        if (hook_first(c, WH_CALLWNDPROCRET, 0, 1, 0, 0, e, (uint32_t)(40 + ls), wcall_after, x)) {
            free(e);
            return;
        }
        free(e);
    }
    wcall_after(c, x, 0, 0, 0);
}

static void wcall_go(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct wcall *x = state;
    if (hooked(c, WH_CALLWNDPROCRET)) {
        wnd_call_raw(c, x->w, x->msg, x->wp, x->lp, x->lsize > 0 ? x->lbuf : 0, x->lsize, wcall_ret, x);
        return;
    }
    callback_k *k = x->k;
    void *st = x->state;
    uint32_t w = x->w, msg = x->msg;
    uint64_t wp = x->wp, lp = x->lp;
    int32_t ls = x->lsize;
    uint8_t *lb = ls > 0 ? malloc((size_t)ls) : 0;
    if (lb)
        memcpy(lb, x->lbuf, (size_t)ls);
    callback_state_set(c, st);          /* (frees x) */
    wnd_call_raw(c, w, msg, wp, lp, lb, lb ? ls : -1, k, st);
    free(lb);
}

static void wnd_call(struct call *c, uint32_t w, uint32_t msg, uint64_t wp, uint64_t lp, const void *lbuf,
                     int32_t lsize, callback_k *k, void *state)
{
    int pre = hooked(c, WH_CALLWNDPROC), post = hooked(c, WH_CALLWNDPROCRET);
    size_t ls = lsize > 0 ? (size_t)lsize : 0;
    struct wcall *x = pre || post ? calloc(1, sizeof *x + ls) : 0;
    if (!x) {
        wnd_call_raw(c, w, msg, wp, lp, lbuf, lsize, k, state);
        return;
    }
    x->w = w, x->msg = msg, x->wp = wp, x->lp = lp, x->lsize = lsize, x->k = k, x->state = state;
    if (ls)
        memcpy(x->lbuf, lbuf, ls);
    if (pre) {
        uint8_t *e = malloc(32 + ls);   /* CWPSTRUCT: lParam, wParam, message, hwnd */
        if (e) {
            uint64_t v[4] = { lp, wp, msg, hwnd_of(w) };
            memcpy(e, v, 32);
            if (ls)
                memcpy(e + 32, lbuf, ls);
            hook_first(c, WH_CALLWNDPROC, 0, 1, 0, 0, e, (uint32_t)(32 + ls), wcall_go, x);
            free(e);
            return;
        }
    }
    wnd_call_raw(c, w, msg, wp, lp, lbuf, lsize, wcall_ret, x);   /* (x the callback's state now; the caller's in it) */
}

/* (a window's callback over: user32's shortcut cleared, as win32k does) */
static void cbwnd_clear(struct call *c)
{
    uint64_t cw[2] = { 0, 0 };
    if (c->q.teb)
        ci_poke(c->q.pid, c->q.teb, W32K_CLIENTINFO_CallbackWnd, cw, sizeof cw);
}

static uint64_t cb_result(const void *r, uint32_t len)
{
    return len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE
               ? *(const uint64_t *)((const uint8_t *)r + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_Result)
               : 0;
}

/* NtUserCreateWindowEx's state through its callbacks */
struct create {
    uint32_t w, step;
    int32_t cs_size;
    int show;                           /* WS_VISIBLE asked for: shown at the end */
    int cbt;                            /* (WH_CBT's HCBT_CREATEWND asked) */
    uint64_t name_p, class_p;           /* (the caller's strings, for the hook's CREATESTRUCT) */
    uint8_t cs[];                       /* the packed CREATESTRUCTW, its strings after it (sized to them) */
};

static void show(uint32_t w, int shown);
static int size_move_owed(struct call *c, uint32_t w, uint64_t value);

static void create_fail(struct call *c, struct create *s)
{
    uint32_t w = s->w;
    wnd_free(w);
    callback_finish(c, 0);              /* (frees s) */
}

static void create_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status);

static void create_step(struct call *c, struct create *s);

static void create_menu_loaded(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct create *s = state;
    uint64_t m = 0;                     /* (the reply: an LRESULT alone, not a window procedure's arguments) */
    if (!status && len >= 8)
        memcpy(&m, res, 8);
    if (verbose)
        fprintf(stderr, "not:   the class's menu: %#llx\n", (unsigned long long)m);
    if (m && menu_of(m))
        A64(WND(s->w, IDMenu)) = m;
    create_step(c, s);
}

static void create_cbt(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct create *s = state;
    if (!status && hook_result(res, len)) {     /* (the hook says no) */
        create_fail(c, s);
        return;
    }
    if (!status && len >= HA + CS_SIZE) {       /* (where and how big, as the hook left them: applied) */
        const uint8_t *e = (const uint8_t *)res + HA;
        int32_t ncy = *(const int32_t *)(e + 32), ncx = *(const int32_t *)(e + 36);
        int32_t ny = *(const int32_t *)(e + 40), nx = *(const int32_t *)(e + 44);
        int32_t ocy = *(int32_t *)(s->cs + 32), ocx = *(int32_t *)(s->cs + 36);
        int32_t oy = *(int32_t *)(s->cs + 40), ox = *(int32_t *)(s->cs + 44);
        if ((nx != ox || ny != oy || ncx != ocx || ncy != ocy) && ncx >= 0 && ncy >= 0) {
            int32_t *rw = (int32_t *)AREA(WND(s->w, rcWindow)), *rcl = (int32_t *)AREA(WND(s->w, rcClient));
            int32_t dx = nx - ox, dy = ny - oy, dw = ncx - ocx, dh = ncy - ocy;
            rw[0] += dx, rw[1] += dy, rw[2] += dx + dw, rw[3] += dy + dh;
            rcl[0] += dx, rcl[1] += dy, rcl[2] += dx + dw, rcl[3] += dy + dh;
            memcpy(s->cs + 32, e + 32, 16);
        }
    }
    create_step(c, s);
}

/* WM_NCCALCSIZE's answer kept inside the window and never inverted, as win32k does (ReactOS's
   co_WinPosGetNonClientSize): a window smaller than its frame (wined3d's 10x10 one) has an empty client area,
   not a negative one */
static void client_clamp(int32_t *c, const int32_t *win)
{
    for (int i = 0; i < 2; i++) {
        if (c[i] < win[i])
            c[i] = win[i];
        else if (c[i] > win[i + 2])
            c[i] = win[i + 2];
        if (c[i + 2] < c[i])
            c[i + 2] = c[i];
        else if (c[i + 2] > win[i + 2])
            c[i + 2] = win[i + 2];
    }
}

static void create_step(struct call *c, struct create *s)
{
    uint32_t w = s->w;
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), *rc = (int32_t *)AREA(WND(w, rcClient));
    if (!s->step && !(A32(WND(w, style)) & (WS_CHILD | WS_POPUP)))
        A32(WND(w, state)) |= WNDS_SENDSIZEMOVEMSGS;
    if (!s->step && !s->cbt) {          /* WH_CBT, HCBT_CREATEWND: CBT_CREATEWND (its CREATESTRUCT, hwndInsertAfter) */
        uint8_t e[CS_SIZE + 8];
        s->cbt = 1;
        memcpy(e, s->cs, CS_SIZE);
        memcpy(e + 56, &s->name_p, 8);
        memcpy(e + 64, &s->class_p, 8);
        memset(e + CS_SIZE, 0, 8);
        if (hook_first(c, WH_CBT, HCBT_CREATEWND, hwnd_of(w), 0, 1, e, sizeof e, create_cbt, s))
            return;
    }
    switch (s->step++) {
    case 0:
        wnd_call(c, w, WM_NCCREATE, 0, 0, s->cs, s->cs_size, create_next, s);
        return;
    case 1: {                           /* (the window's rectangle in, the client's out) */
        int32_t r[4];
        memcpy(r, rw, 16);
        wnd_call(c, w, WM_NCCALCSIZE, 0, 0, r, 16, create_next, s);
        return;
    }
    case 2:
        wnd_call(c, w, WM_CREATE, 0, 0, s->cs, s->cs_size, create_next, s);
        return;
    case 3:
        if (A32(WND(w, state)) & WNDS_SENDSIZEMOVEMSGS) {      /* (owed till shown, as win32k: the children it
                                                                   lays out on WM_SIZE are visible by then) */
            s->step = 5;
            create_step(c, s);
            return;
        }
        wnd_call(c, w, WM_SIZE, 0 /* SIZE_RESTORED */,
                 (uint64_t)(uint16_t)(rc[2] - rc[0]) | (uint64_t)(uint16_t)(rc[3] - rc[1]) << 16, 0, -1, create_next, s);
        return;
    case 4:
        wnd_call(c, w, WM_MOVE, 0, (uint64_t)(uint16_t)rc[0] | (uint64_t)(uint16_t)rc[1] << 16, 0, -1, create_next, s);
        return;
    case 5:
        if (s->show) {
            wnd_call(c, w, WM_SHOWWINDOW, 1, 0, 0, -1, create_next, s);
            return;
        }
        /* fall through */
    default: {
        uint64_t h = hwnd_of(w);
        if (verbose)
            fprintf(stderr, "not:   window %#llx made\n", (unsigned long long)h);
        if (s->show) {
            show(w, 1);
            if (size_move_owed(c, w, h))
                return;
        }
        callback_finish(c, h);
        return;
    }
    }
}

static void create_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct create *s = state;
    uint64_t r = cb_result(res, len);
    cbwnd_clear(c);
    if (status) {
        create_fail(c, s);
        return;
    }
    switch (s->step) {
    case 1:                             /* WM_NCCREATE: FALSE ends it */
        if (!r) {
            create_fail(c, s);
            return;
        }
        break;
    case 2:                             /* WM_NCCALCSIZE: the client rectangle */
        if (len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + 16) {
            int32_t *rcl = (int32_t *)AREA(WND(s->w, rcClient));
            memcpy(rcl, (const uint8_t *)res + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE, 16);
            client_clamp(rcl, (const int32_t *)AREA(WND(s->w, rcWindow)));
        }
        break;
    case 3:                             /* WM_CREATE: -1 ends it */
        if ((int64_t)r == -1) {
            create_fail(c, s);
            return;
        }
        break;
    }
    create_step(c, s);
}

/* a LARGE_STRING (Length, MaximumLength:31, bAnsi:1, Buffer) as UTF-16 into w (max n chars): its length, -1 bad;
   *atom: its Buffer, if an atom */
#define LS_UTF16 0x40000000         /* (read_large_string's n: a class name) */

static int read_large_string(struct call *c, uint64_t ls, uint16_t *w, int n, uint16_t *atom)
{
    struct { uint32_t len, max; uint64_t buf; } l;
    *atom = 0;
    if (ls && ls < 0x10000) {           /* (an atom itself, as IS_ATOM: the dialogs' class #32770 so) */
        *atom = (uint16_t)ls;
        return 0;
    }
    if (!ls || peek(c->q.pid, ls, &l, sizeof l))
        return -1;
    if (!l.len && l.buf < 0x10000) {
        *atom = (uint16_t)l.buf;
        return 0;
    }
    int ansi = (l.max >> 31) & 1 && !(n & LS_UTF16);  /* (class names: UTF-16 whatever bAnsi says, as ReactOS's
                                                      win32k takes them: user32 leaves that bit unset there) */
    n &= ~LS_UTF16;
    uint32_t chars = ansi ? l.len : l.len / 2;
    if (chars > (uint32_t)n)
        chars = (uint32_t)n;
    if (!ansi)
        return chars && peek(c->q.pid, l.buf, w, chars * 2) ? -1 : (int)chars;
    uint8_t b[1024];
    for (uint32_t at = 0; at < chars; at += sizeof b) {
        uint32_t k = chars - at < sizeof b ? chars - at : (uint32_t)sizeof b;
        if (peek(c->q.pid, l.buf + at, b, k))
            return -1;
        for (uint32_t i = 0; i < k; i++)
            w[at + i] = b[i];           /* (Latin-1: the ANSI code page's lower half, later the table) */
    }
    return (int)chars;
}

/* NtUserCreateWindowEx(exstyle, ClassName, ClsVersion, WindowName, style, x, y, cx, cy, parent, menu,
                        hInstance, lpParam, flags, acbiBuffer) */
void nt_user_create_window_ex(struct call *c)
{
    struct gthr *t = gui_thread(c);
    uint32_t ex = (uint32_t)arg(c, 0), style = (uint32_t)arg(c, 4);
    int ansi_creator = (ex & WS_EX_SETANSICREATOR) != 0;      /* (CreateWindowExA's: user32 marks it so) */
    ex &= ~WS_EX_SETANSICREATOR;
    int32_t x = (int32_t)arg(c, 5), y = (int32_t)arg(c, 6), cx = (int32_t)arg(c, 7), cy = (int32_t)arg(c, 8);
    uint64_t parent_h = arg(c, 9), menu = arg(c, 10), hinst = arg(c, 11), param = arg(c, 12);
    static uint16_t wname[WNAME_MAX];   /* (a static text's can be long: msiexec's usage. Needed until packed) */
    uint16_t cname[256], catom, natom;
    int cn = read_large_string(c, arg(c, 1), cname, 255 | LS_UTF16, &catom);
    /* (the window name UTF-16 too: user32's CreateWindowExA converts it but leaves bAnsi set, and win32k's
       NtUserCreateWindowEx takes it as Unicode; NtUserDefSetText's is honoured) */
    int wn = arg(c, 3) ? read_large_string(c, arg(c, 3), wname, (WNAME_MAX - 1) | LS_UTF16, &natom) : 0;
    if (!t || cn < 0 || wn < 0) {
        done_value(c, 0);
        return;
    }
    if (!catom) {
        char u8[512];
        size_t o = 0;
        for (int i = 0; i < cn && o + 4 < sizeof u8; i++)
            o += utf8(cname[i], u8 + o);
        u8[o] = 0;
        catom = atom_find(u8, 0);
    }
    uint16_t vatom = catom;             /* (the class by its version's name, as registered; the name's in CREATESTRUCT) */
    if (arg(c, 2) && arg(c, 2) != arg(c, 1)) {
        uint16_t vname[300];
        int vn = read_large_string(c, arg(c, 2), vname, 299 | LS_UTF16, &vatom);
        if (vn > 0 && !vatom) {
            char u8[1200];
            size_t o = 0;
            for (int i = 0; i < vn && o + 4 < sizeof u8; i++)
                o += utf8(vname[i], u8 + o);
            u8[o] = 0;
            vatom = atom_find(u8, 0);
        } else if (vn < 0)
            vatom = 0;
    }
    struct cls *k = vatom ? class_find(c->q.pid, vatom, hinst) : 0;
    if (!k && (verbose || traced("NtUserCreateWindowEx"))) {
        char u8[512];
        size_t o = 0;
        for (int i = 0; i < cn && o + 4 < sizeof u8; i++)
            o += utf8(cname[i], u8 + o);
        u8[o] = 0;
        fprintf(stderr, "not:   no class \"%s\" %#x (version's %#x)\n", u8, catom, vatom);
    }
    if (!k) {
        set_last_error(c, ERROR_CANNOT_FIND_WND_CLASS);
        done_value(c, 0);
        return;
    }
    if (verbose || traced("NtUserCreateWindowEx")) {
        char cu[256], wu[256];
        size_t o = 0, p = 0;
        for (int i = 0; i < cn && o + 4 < sizeof cu; i++)
            o += utf8(cname[i], cu + o);
        cu[o] = 0;
        for (int i = 0; i < wn && p + 4 < sizeof wu; i++)
            p += utf8(wname[i], wu + p);
        wu[p] = 0;
        fprintf(stderr, "not:   create \"%s\" (atom %#x) \"%s\" style %#x ex %#x parent %#llx\n", cu, vatom, wu, style, ex,
                (unsigned long long)parent_h);
    }
    uint32_t parent = desk_wnd, owner = 0;
    if (parent_h == (uint64_t)-3)       /* HWND_MESSAGE: a message-only window (OLE's apartment's): a top-level one
                                           nobody shows */
        parent_h = 0;
    if (parent_h) {
        uint32_t p = wnd_of(parent_h);
        if (!p) {
            set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
            done_value(c, 0);
            return;
        }
        if (style & WS_CHILD)
            parent = p;
        else
            owner = p;
    }
    uint32_t extra = A32(k->off + W32K_CLS_cbwndExtra);
    uint32_t w = heap_alloc(W32K_WND_SIZE + extra);
    struct create *s = calloc(1, sizeof *s + CS_SIZE + (size_t)wn * 2 + 2 + 2 + (size_t)cn * 2 + 2 + 4);
    uint64_t h = w ? handle_make(TYPE_WINDOW, w, SP(t->ti)) : 0;
    if (!h || !s) {
        if (h)
            handle_drop(h);
        heap_free(w);
        free(s);
        done_value(c, 0);
        return;
    }
    /* the defaults Windows gives (CW_USEDEFAULT: overlapped windows only) */
    int32_t sw = (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet), sh = (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet + 4);
    if (!(style & (WS_CHILD | WS_POPUP))) {
        static int cascade;
        if (x == CW_USEDEFAULT) {
            x = y = 26 * (cascade++ % 8);   /* (y as x's) */
        }
        if (cx == CW_USEDEFAULT) {
            cx = sw * 3 / 4;
            cy = sh * 3 / 4;
        }
        style |= WS_CLIPSIBLINGS | WS_CAPTION;
    } else {
        if (x == CW_USEDEFAULT)
            x = y = 0;
        if (cx == CW_USEDEFAULT)
            cx = cy = 0;
    }
    if ((style & WS_CAPTION) == WS_CAPTION || (style & WS_THICKFRAME) || (ex & WS_EX_DLGMODALFRAME))
        ex |= WS_EX_WINDOWEDGE;
    int32_t px = parent == desk_wnd ? 0 : ((int32_t *)AREA(WND(parent, rcClient)))[0];
    int32_t py = parent == desk_wnd ? 0 : ((int32_t *)AREA(WND(parent, rcClient)))[1];
    int32_t r[4] = { px + x, py + y, px + x + cx, py + y + cy };

    A64(WND(w, head) + W32K_THRDESKHEAD_h) = h;
    A64(WND(w, head) + W32K_THRDESKHEAD_pti) = SP(t->ti);
    A64(WND(w, head) + W32K_THRDESKHEAD_rpdesk) = SP(desk_info);
    A64(WND(w, head) + W32K_THRDESKHEAD_pSelf) = SP(w);
    uint32_t csf = A32(k->off + W32K_CLS_CSF_flags);
    A32(WND(w, state)) = (csf & CSF_ANSIPROC) ? WNDS_ANSIWINDOWPROC : 0;
    A32(WND(w, state2)) = WNDS2_WIN31COMPAT | WNDS2_WIN40COMPAT;
    A32(WND(w, ExStyle)) = ex;
    A32(WND(w, style)) = style & ~WS_VISIBLE;   /* (shown at the end) */
    A64(WND(w, hModule)) = hinst;
    A32(WND(w, fnid)) = 0;              /* (as win32k's: the control's procedure claims its own, NtUserSetWindowFNID;
                                           a ComboLBox's is the listbox's, not its class's) */
    A64(WND(w, spwndParent)) = SP(parent);
    A64(WND(w, spwndOwner)) = owner ? SP(owner) : 0;
    memcpy(AREA(WND(w, rcWindow)), r, 16);
    memcpy(AREA(WND(w, rcClient)), r, 16);
    A64(WND(w, lpfnWndProc)) = A64(k->off + W32K_CLS_lpfnWndProc);
    /* an ANSI creator's window, as win32k's IntCreateWindow: user32's own classes (button to ghost) get their
       procedure of the creator's kind; the creator marked; and the dialog, edit, button and like classes' windows
       ANSI throughout (their procedure called with ANSI messages: CreateDialogA's dialog procedure so gets
       SetWindowTextW's text as ANSI, converted by user32) */
    uint32_t cfnid = A32(k->off + W32K_CLS_fnid) & 0x3FFF;
    int unicode = 1;
    if (cfnid >= 0x02A1 /* FNID_BUTTON */ && cfnid <= 0x02AA /* FNID_GHOST */) {
        uint64_t pa = A64(OFF_SI + W32K_SERVERINFO_apfnClientA + 8 * (cfnid - 0x029A));
        uint64_t pw = A64(OFF_SI + W32K_SERVERINFO_apfnClientW + 8 * (cfnid - 0x029A));
        if (w32k_wow(c->q.pid))         /* (a 32-bit process's class has its own user32's procedures: i386's) */
            pa = w32k32_pfn(1, (int)(cfnid - 0x029A)), pw = w32k32_pfn(0, (int)(cfnid - 0x029A));
        uint64_t *pr = &A64(WND(w, lpfnWndProc));
        if (!ansi_creator && *pr == pa)
            *pr = pw;
        else if (ansi_creator && *pr == pw)
            *pr = pa;
    }
    if (ansi_creator)
        A32(WND(w, state)) |= WNDS_ANSICREATOR;
    if (csf & CSF_ANSIPROC)
        unicode = 0;
    else if (ansi_creator && cfnid >= 0x02A1 && cfnid <= 0x02A9) {
        A32(WND(w, state)) |= WNDS_ANSIWINDOWPROC;    /* (button, combobox, combolbox, dialog, edit, listbox,
                                                           mdiclient, static, ime) */
        unicode = 0;
    } else
        A32(WND(w, state)) &= ~WNDS_ANSIWINDOWPROC;
    A64(WND(w, pcls)) = SP(k->off);
    A64(WND(w, IDMenu)) = menu;
    A32(WND(w, cbwndExtra)) = extra;
    A64(WND(w, spwndLastActive)) = SP(w);
    props_init(w);
    if (unicode)
        AREA(W32K_WND_Unicode_BIT / 8 + w)[0] |= (uint8_t)(1 << (W32K_WND_Unicode_BIT % 8));
    /* among its parent's children: a child window last (the bottom: creation order, a dialog's tab order), others
       first (the top), as win32k */
    uint64_t first = A64(WND(parent, spwndChild));
    if ((style & (WS_CHILD | WS_MAXIMIZE)) == WS_CHILD && first) {
        uint64_t last = first;
        while (A64(WND(OFF(last), spwndNext)))
            last = A64(WND(OFF(last), spwndNext));
        A64(WND(OFF(last), spwndNext)) = SP(w);
        A64(WND(w, spwndPrev)) = last;
    } else {
        A64(WND(w, spwndNext)) = first;
        if (first)
            A64(WND(OFF(first), spwndPrev)) = SP(w);
        A64(WND(parent, spwndChild)) = SP(w);
    }

    /* CREATESTRUCTW, packed: the strings after it, their offsets in it (PackParam) */
    uint8_t *cs = s->cs;
    *(uint64_t *)(cs + 0) = param;
    *(uint64_t *)(cs + 8) = hinst;
    *(uint64_t *)(cs + 16) = menu;
    *(uint64_t *)(cs + 24) = parent_h;
    *(int32_t *)(cs + 32) = cy;
    *(int32_t *)(cs + 36) = cx;
    *(int32_t *)(cs + 40) = y;
    *(int32_t *)(cs + 44) = x;
    *(uint32_t *)(cs + 48) = style;
    *(uint64_t *)(cs + 56) = CS_SIZE;
    uint32_t at = CS_SIZE;
    memcpy(cs + at, wname, (size_t)wn * 2);
    at += (uint32_t)wn * 2;
    *(uint16_t *)(cs + at) = 0;
    at += 2;
    *(uint64_t *)(cs + 64) = at;
    if (cn > 0) {
        *(uint16_t *)(cs + at) = 'S';
        memcpy(cs + at + 2, cname, (size_t)cn * 2);
        at += 2 + (uint32_t)cn * 2;
        *(uint16_t *)(cs + at) = 0;
        at += 2;
    } else {
        *(uint16_t *)(cs + at) = 'A';
        *(uint16_t *)(cs + at + 2) = catom;
        at += 4;
    }
    *(uint32_t *)(cs + 72) = ex;
    s->cs_size = (int32_t)at;
    s->w = w;
    for (int i = 0; i < 2; i++) {       /* (lpszName, lpszClass as the caller has them: a Buffer, or an atom) */
        uint64_t ls = arg(c, i ? 1 : 3), *p = i ? &s->class_p : &s->name_p;
        struct { uint32_t len, max; uint64_t buf; } l;
        if (ls && ls < 0x10000)
            *p = ls;
        else if (ls && !peek(c->q.pid, ls, &l, sizeof l))
            *p = l.buf;
    }
    s->show = (style & WS_VISIBLE) != 0;
    uint64_t mname = A64(k->off + W32K_CLS_lpszClientUnicodeMenuName);
    if (!menu && mname && (style & (WS_CHILD | WS_POPUP)) != WS_CHILD) {
        /* the class's menu: user32 loads it (USER32_CALLBACK_LOADMENU: hModule, an integer id, or the name) */
        uint8_t a[16 + 2 * 256];
        uint32_t n = 0;
        memset(a, 0, sizeof a);
        *(uint64_t *)a = A64(k->off + W32K_CLS_hModule);
        if (mname < 0x10000)            /* (IS_INTRESOURCE) */
            *(uint64_t *)(a + 8) = mname;
        else
            while (n < 255 && !peek(c->q.pid, mname + 2 * n, a + 16 + 2 * n, 2) && *(uint16_t *)(a + 16 + 2 * n))
                n++;
        user_callback(c, 6 /* USER32_CALLBACK_LOADMENU */, a, 16 + 2 * n + 2, create_menu_loaded, s);
        return;
    }
    create_step(c, s);
}

/* NtUserDefSetText(hwnd, LARGE_STRING *): DefWindowProc's WM_SETTEXT (and WM_NCCREATE's text) */
static void frame_dirty(uint32_t w);

void nt_user_def_set_text(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    static uint16_t s[WNAME_MAX];       /* (as long as at creation: a static's text can be long) */
    uint16_t atom;
    int n = arg(c, 1) ? read_large_string(c, arg(c, 1), s, WNAME_MAX - 1, &atom) : 0;
    if (verbose && n >= 0) {
        fprintf(stderr, "not:   text \"");
        for (int i = 0; i < n && i < 80; i++)
            fputc(s[i] >= 32 && s[i] < 127 ? s[i] : '?', stderr);
        uint32_t lh[2] = { 0 };
        peek(c->q.pid, arg(c, 1), lh, 8);
        fprintf(stderr, "\" (%d; Length %u, MaximumLength %#x)\n", n, lh[0], lh[1]);
    }
    if (!w || n < 0 || wnd_set_text(w, s, (uint32_t)n)) {
        done_value(c, 0);
        return;
    }
    frame_dirty(w);                     /* (its caption shows it: WM_SETTEXT's UserPaintCaption) */
    display_titled(w);                  /* (and the host's title bar, taskbar: a top-level window's) */
    done_value(c, 1);
}

/* NtUserDestroyWindow(hwnd), as Windows' co_UserDestroyWindow: the windows it owns first (each, and its
   children, wholly), then its own: WM_DESTROY to it, then to its children (parents first), then WM_NCDESTROY
   to each the other way (children first), each freed as it has had it. A window gone meanwhile (its procedure
   destroying a child itself) skipped. NOT's own popups (menus: no procedure) are the menus' to end. */
#define DESTROY_MAX 512
struct destroy {
    uint32_t w;
    int n, at, gs, ge, phase, ngroups, group;
    uint64_t freeing;                   /* (the window whose WM_NCDESTROY is out: freed after it) */
    uint64_t h[DESTROY_MAX];            /* the windows, by group, each group its tree in preorder */
    int gend[64];                       /* each group's end in h */
};

static void destroy_tree(struct destroy *s, uint32_t w, int depth)
{
    if (s->n >= DESTROY_MAX || depth > 64)
        return;
    s->h[s->n++] = hwnd_of(w);
    for (uint64_t ch = A64(WND(w, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext)))
        destroy_tree(s, OFF(ch), depth + 1);
}

static void destroy_step(struct call *c, struct destroy *s);

static void destroy_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res;
    (void)len;
    (void)status;
    struct destroy *s = state;
    cbwnd_clear(c);
    if (s->freeing) {
        uint32_t x = live_wnd(s->freeing);
        s->freeing = 0;
        if (x)
            wnd_free(x);
    }
    destroy_step(c, s);
}

static void destroy_step(struct call *c, struct destroy *s)
{
    for (;;) {
        if (s->phase == 0) {            /* WM_DESTROY, parents first */
            while (s->at < s->ge) {
                uint32_t x = live_wnd(s->h[s->at++]);
                if (!x)
                    continue;
                A32(WND(x, state)) |= WNDS_DESTROYED;
                wnd_call(c, x, WM_DESTROY, 0, 0, 0, -1, destroy_next, s);
                return;
            }
            s->phase = 1;
            s->at = s->ge;
        }
        while (s->at > s->gs) {         /* WM_NCDESTROY, children first; each then freed */
            uint64_t hw = s->h[--s->at];
            uint32_t x = live_wnd(hw);
            if (!x)
                continue;
            s->freeing = hw;
            wnd_call(c, x, WM_NCDESTROY, 0, 0, 0, -1, destroy_next, s);
            return;
        }
        if (++s->group >= s->ngroups) {     /* (s: the callbacks' state, freed with them) */
            callback_finish(c, 1);
            return;
        }
        s->gs = s->ge;
        s->ge = s->gend[s->group];
        s->at = s->gs;
        s->phase = 0;
    }
}

static void destroy_go(struct call *c, struct destroy *s)
{
    uint32_t w = s->w;
    s->n = s->ngroups = 0;
    /* the windows it owns (top-level ones with a procedure), each a group, then its own tree */
    for (uint64_t t = A64(WND(desk_wnd, spwndChild)); t && s->ngroups < 63; t = A64(WND(OFF(t), spwndNext))) {
        uint32_t o = OFF(t);
        if (o != w && A64(WND(o, spwndOwner)) == SP(w) && A64(WND(o, lpfnWndProc)) &&
            !(A32(WND(o, state)) & WNDS_DESTROYED)) {
            destroy_tree(s, o, 0);
            s->gend[s->ngroups++] = s->n;
        }
    }
    destroy_tree(s, w, 0);
    s->gend[s->ngroups++] = s->n;
    s->group = 0;
    s->gs = 0;
    s->ge = s->gend[0];
    s->at = 0;
    s->phase = 0;
    destroy_step(c, s);
}

static void destroy_cbt(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct destroy *s = state;
    if (!status && hook_result(res, len)) {     /* (the hook says no: it stays) */
        callback_finish(c, 0);
        return;
    }
    if (!live_wnd(hwnd_of(s->w))) {
        callback_finish(c, 0);
        return;
    }
    destroy_go(c, s);
}

void nt_user_destroy_window(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    if (w && w != desk_wnd && (A32(WND(w, state)) & WNDS_DESTROYED)) {
        done_value(c, 1);               /* (being destroyed already: its own WM_DESTROY, a parent's) */
        return;
    }
    struct destroy *s = w ? calloc(1, sizeof *s) : 0;
    if (!s || w == desk_wnd) {
        free(s);
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    s->w = w;
    if (hook_first(c, WH_CBT, HCBT_DESTROYWND, hwnd_of(w), 0, 0, 0, 0, destroy_cbt, s))
        return;
    destroy_go(c, s);
}

static void style_shown(uint32_t w, int shown);

/* NtUserSetWindowLongPtr / NtUserSetWindowLong(hwnd, index, value, ansi): the old value */
static void set_long(struct call *c, int wide)
{
    uint32_t w = wnd_of(arg(c, 0));
    int32_t i = (int32_t)arg(c, 1);
    uint64_t v = arg(c, 2), old = 0;
    if (!w) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    if (i >= 0) {
        uint32_t extra = A32(WND(w, cbwndExtra)), n = wide ? 8 : 4;
        if ((uint32_t)i + n > extra) {
            set_last_error(c, 1413);    /* ERROR_INVALID_INDEX */
            done_value(c, 0);
            return;
        }
        memcpy(&old, AREA(w + W32K_WND_SIZE + (uint32_t)i), n);
        memcpy(AREA(w + W32K_WND_SIZE + (uint32_t)i), &v, n);
        done_value(c, old);
        return;
    }
    switch (i) {
    case -16:                           /* GWL_STYLE */
        old = A32(WND(w, style));
        A32(WND(w, style)) = (uint32_t)v;
        if ((old ^ v) & WS_VISIBLE)     /* (WS_VISIBLE set or cleared by its style: shown, hidden, as win32k's;
                                           JPEGView's main dialog shows itself so) */
            style_shown(w, (v & WS_VISIBLE) != 0);
        break;
    case -20:                           /* GWL_EXSTYLE */
        old = A32(WND(w, ExStyle));
        A32(WND(w, ExStyle)) = (uint32_t)v;
        break;
    case -4:                            /* GWLP_WNDPROC */
        old = A64(WND(w, lpfnWndProc));
        A64(WND(w, lpfnWndProc)) = v;
        if ((uint32_t)arg(c, 3))
            A32(WND(w, state)) |= WNDS_ANSIWINDOWPROC;
        else
            A32(WND(w, state)) &= ~WNDS_ANSIWINDOWPROC;
        break;
    case -6:                            /* GWLP_HINSTANCE */
        old = A64(WND(w, hModule));
        A64(WND(w, hModule)) = v;
        break;
    case -12:                           /* GWLP_ID */
        old = A64(WND(w, IDMenu));
        A64(WND(w, IDMenu)) = v;
        break;
    case -21:                           /* GWLP_USERDATA */
        old = A64(WND(w, dwUserData));
        A64(WND(w, dwUserData)) = v;
        break;
    default:
        set_last_error(c, 1413);
        done_value(c, 0);
        return;
    }
    done_value(c, old);
}

void nt_user_set_window_long_ptr(struct call *c) { set_long(c, 1); }
void nt_user_set_window_long(struct call *c) { set_long(c, 0); }

/* ---- painting: what needs it, WM_PAINT, DCs ---- */

/* the windows that need painting: their update rectangle (client coordinates), whether to erase */
#define NUPD 1024
static struct upd { uint32_t w; int erase, frame; int32_t r[4]; } upd[NUPD];    /* (frame: WM_NCPAINT owed; r may be empty then) */

static int upd_hi;                      /* (the slots in use lie below it: the scans stop there, 0155) */

static struct upd *upd_find(uint32_t w)
{
    while (upd_hi && !upd[upd_hi - 1].w)
        upd_hi--;
    for (int i = 0; i < upd_hi; i++)
        if (upd[i].w == w)
            return &upd[i];
    if (!w && upd_hi < NUPD)            /* (a free slot: the next above them) */
        return &upd[upd_hi++];
    return 0;
}

static int visible(uint32_t w)
{
    for (int n = 0; w && w != desk_wnd && n < 64; n++) {
        if (!(A32(WND(w, style)) & WS_VISIBLE))
            return 0;
        w = A64(WND(w, spwndParent)) ? OFF(A64(WND(w, spwndParent))) : 0;
    }
    return 1;
}

static struct gthr *thread_of(uint32_t w)
{
    return gthr_of(A64(WND(w, head) + W32K_THRDESKHEAD_pti));
}

/* a GetMessage waiting on the thread: it has something now */
static void wake(struct gthr *t)
{
    queue_bits(t);
    if (t->getting) {
        struct call *g = t->getting;
        struct rq r = t->getting_rq;
        t->getting = 0;
        retrieve(g, &r);
    }
}

static void frame_dirty(uint32_t w);

/* part of a window's client area (r: client coordinates; 0: all of it) to be painted; a window without
   WS_CLIPCHILDREN: the children it covers too (its painting covers theirs: as win32k's IntInvalidateWindows) */
static void invalidate(uint32_t w, const int32_t *r, int erase)
{
    static int depth;
    int32_t *rc = (int32_t *)AREA(WND(w, rcClient));
    int32_t a[4] = { 0, 0, rc[2] - rc[0], rc[3] - rc[1] };
    if (r) {
        if (r[0] > a[0]) a[0] = r[0];
        if (r[1] > a[1]) a[1] = r[1];
        if (r[2] < a[2]) a[2] = r[2];
        if (r[3] < a[3]) a[3] = r[3];
    }
    if (!visible(w) || a[0] >= a[2] || a[1] >= a[3])
        return;
    struct upd *u = upd_find(w);
    if (!u) {
        if (!(u = upd_find(0)))
            return;
        u->w = w;
        memcpy(u->r, a, 16);
        u->erase = 0;
    } else if (u->r[0] >= u->r[2] || u->r[1] >= u->r[3]) {
        memcpy(u->r, a, 16);            /* (only its frame was owed) */
    } else {
        if (a[0] < u->r[0]) u->r[0] = a[0];
        if (a[1] < u->r[1]) u->r[1] = a[1];
        if (a[2] > u->r[2]) u->r[2] = a[2];
        if (a[3] > u->r[3]) u->r[3] = a[3];
    }
    u->erase |= erase;
    A64(WND(w, hrgnUpdate)) = HRGN_WINDOW;  /* (what user32's UpdateWindow looks at) */
    struct gthr *t = thread_of(w);
    if (t)
        wake(t);
    if ((A32(WND(w, style)) & 0x02000000u /* WS_CLIPCHILDREN */) || depth > 32)
        return;
    int32_t s[4] = { a[0] + rc[0], a[1] + rc[1], a[2] + rc[0], a[3] + rc[1] };       /* (screen) */
    depth++;
    for (uint64_t ch = A64(WND(w, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext))) {
        uint32_t k = OFF(ch);
        if (!(A32(WND(k, style)) & WS_VISIBLE))
            continue;
        const int32_t *kw = (const int32_t *)AREA(WND(k, rcWindow)), *kc = (const int32_t *)AREA(WND(k, rcClient));
        if (s[0] >= kw[2] || s[2] <= kw[0] || s[1] >= kw[3] || s[3] <= kw[1])
            continue;
        if (s[0] < kc[0] || s[1] < kc[1] || s[2] > kc[2] || s[3] > kc[3])
            frame_dirty(k);             /* (its frame covered too) */
        int32_t kr[4] = { s[0] - kc[0], s[1] - kc[1], s[2] - kc[0], s[3] - kc[1] };
        invalidate(k, kr, erase);
    }
    depth--;
}

/* painted (or no longer to be): all of it (partial validation: later, with regions) */
static void validate(uint32_t w)
{
    struct upd *u = upd_find(w);
    if (u)
        memset(u, 0, sizeof *u);
    A64(WND(w, hrgnUpdate)) = 0;
    struct gthr *t = thread_of(w);
    if (t)
        queue_bits(t);
}

static int has_frame(uint32_t w);

/* its frame to be drawn anew (WM_NCPAINT, before its next WM_PAINT's erasing) */
static void frame_dirty(uint32_t w)
{
    if (!visible(w) || !has_frame(w))
        return;
    struct upd *u = upd_find(w);
    if (!u) {
        if (!(u = upd_find(0)))
            return;
        memset(u, 0, sizeof *u);
        u->w = w;
    }
    u->frame = 1;
    A64(WND(w, hrgnUpdate)) = HRGN_WINDOW;
    struct gthr *t = thread_of(w);
    if (t)
        wake(t);
}

static void paint_forget(uint32_t w)
{
    struct upd *u = upd_find(w);
    if (u)
        memset(u, 0, sizeof *u);
}

/* a window of the thread's that needs painting (hwnd: that one only), 0: none */
static uint32_t paint_window(struct gthr *t, uint64_t hwnd)
{
    for (int i = 0; i < upd_hi; i++) {
        uint32_t w = upd[i].w;
        if (w && thread_of(w) == t && (!hwnd || hwnd_of(w) == hwnd) && visible(w)) {
            if (!hwnd)                  /* (parents before their children, as win32k: a parent without WS_CLIPCHILDREN
                                           painted later would cover them; mspaint's tool box was so) */
                for (uint32_t p = w, n = 0; n < 64; n++) {
                    uint64_t pp = A64(WND(p, spwndParent));
                    if (!pp || OFF(pp) == desk_wnd)
                        break;
                    p = OFF(pp);
                    if (upd_find(p) && thread_of(p) == t)
                        w = p;
                }
            return w;
        }
    }
    return 0;
}

static int paint_pending(struct gthr *t)
{
    return paint_window(t, 0) != 0;
}

static uint32_t top_level(uint32_t w)
{
    for (int n = 0; w && n < 64; n++) {
        uint64_t p = A64(WND(w, spwndParent));
        if (!p || OFF(p) == desk_wnd)
            return w;
        w = OFF(p);
    }
    return w;
}

uint64_t wnd_top_hwnd(uint64_t hwnd)
{
    uint32_t w = live_wnd(hwnd);
    return w ? hwnd_of(top_level(w)) : 0;
}


static void frame_activate(uint32_t w)
{
    if (active_wnd == w)
        return;
    if (active_wnd) {
        A32(WND(active_wnd, state)) &= ~WNDS_ACTIVEFRAME;
        frame_dirty(active_wnd);
    }
    active_wnd = w;
    if (w)
        A32(WND(w, state)) |= WNDS_ACTIVEFRAME;
}

/* the frames of w and its children, theirs too: drawn anew (shown: what was laid out hidden had none drawn) */
static void frames_dirty(uint32_t w, int depth)
{
    if (depth > 32 || !(A32(WND(w, style)) & WS_VISIBLE))
        return;
    frame_dirty(w);
    for (uint64_t ch = A64(WND(w, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext)))
        frames_dirty(OFF(ch), depth + 1);
}

/* w and its visible children, theirs too: to be painted (shown: as win32k, RDW_ALLCHILDREN; children made while
   it was hidden were never painted) */
static void invalidate_tree(uint32_t w, int depth)
{
    if (depth > 32 || !(A32(WND(w, style)) & WS_VISIBLE))
        return;
    invalidate(w, 0, 1);
    for (uint64_t ch = A64(WND(w, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext)))
        invalidate_tree(OFF(ch), depth + 1);
}

/* the system colours changed (syscolors_set: the host's, nt_hostset.c, or SetSysColors): each top-level window told
   (WM_SYSCOLORCHANGE, posted) and repainted, frames too */
static struct qmsg *post(uint32_t w, uint32_t msg, uint64_t wp, uint64_t lp);

void win_syscolors_changed(void)
{
    for (uint64_t ch = desk_wnd ? A64(WND(desk_wnd, spwndChild)) : 0; ch; ch = A64(WND(OFF(ch), spwndNext))) {
        uint32_t w = OFF(ch);
        if (!(A32(WND(w, style)) & WS_VISIBLE))
            continue;
        post(w, 0x0015 /* WM_SYSCOLORCHANGE */, 0, 0);
        frame_dirty(w);
        invalidate_tree(w, 0);
    }
    display_flush();
}

/* NtUserSetSysColors(count, elements*, colours*, flags): session-wide, as Windows' (the host's next change wins) */
void nt_user_set_sys_colors(struct call *c)
{
    int32_t n = (int32_t)arg(c, 0), idx[31];
    uint32_t rgb[31];
    if (n <= 0 || n > 31 || peek(c->q.pid, arg(c, 1), idx, 4 * (size_t)n) || peek(c->q.pid, arg(c, 2), rgb, 4 * (size_t)n)) {
        done_value(c, 0);
        return;
    }
    syscolors_set(n, idx, rgb);
    win_syscolors_changed();
    done_value(c, 1);
}

/* WM_SIZE and WM_MOVE owed to w (WNDS_SENDSIZEMOVEMSGS: an overlapped window first shown), sent; then the call
   returns value. 0: none owed */
struct sizemove { uint32_t w; int step; uint64_t value; };

static void size_move_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len;
    struct sizemove *s = state;
    cbwnd_clear(c);
    if (status || s->step++ || !live_wnd(hwnd_of(s->w))) {
        callback_finish(c, s->value);   /* (s freed with the callback) */
        return;
    }
    const int32_t *rc = (const int32_t *)AREA(WND(s->w, rcClient));
    wnd_call(c, s->w, WM_MOVE, 0, (uint64_t)(uint16_t)rc[0] | (uint64_t)(uint16_t)rc[1] << 16, 0, -1, size_move_next, s);
}

static int size_move_owed(struct call *c, uint32_t w, uint64_t value)
{
    if (!(A32(WND(w, state)) & WNDS_SENDSIZEMOVEMSGS))
        return 0;
    A32(WND(w, state)) &= ~WNDS_SENDSIZEMOVEMSGS;
    struct sizemove *s = calloc(1, sizeof *s);
    if (!s)
        return 0;
    s->w = w, s->value = value;
    uint32_t st = A32(WND(w, style));
    const int32_t *rc = (const int32_t *)AREA(WND(w, rcClient));
    wnd_call(c, w, WM_SIZE, (st & WS_MINIMIZE) ? 1 : (st & WS_MAXIMIZE) ? 2 : 0,
             (uint64_t)(uint16_t)(rc[2] - rc[0]) | (uint64_t)(uint16_t)(rc[3] - rc[1]) << 16, 0, -1, size_move_next, s);
    return 1;
}

/* shown or hidden (its style, what needs painting, the backend) */
static void show(uint32_t w, int shown)
{
    if (shown) {
        A32(WND(w, style)) |= WS_VISIBLE;
        invalidate_tree(w, 0);
        if (top_level(w) == w && (A32(WND(w, style)) & WS_CAPTION) == WS_CAPTION)
            activate(w);
        frames_dirty(w, 0);
    } else {
        A32(WND(w, style)) &= ~WS_VISIBLE;
        validate(w);
        activate_other(w);
    }
    if (top_level(w) == w)
        display_shown(w, shown);
}

/* WS_VISIBLE changed by SetWindowLong(GWL_STYLE): what needs painting, the backend (nothing activated, no
   WM_SHOWWINDOW: as win32k's) */
static void style_shown(uint32_t w, int shown)
{
    if (shown) {
        invalidate_tree(w, 0);
        frames_dirty(w, 0);
    } else
        validate(w);
    if (top_level(w) == w)
        display_shown(w, shown);
}

/* NtUserShowWindow(hwnd, cmd): WM_SHOWWINDOW when it changes; was it visible */
struct showing { uint32_t w; int shown; uint64_t value; };

static void show_sent(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct showing *s = state;
    cbwnd_clear(c);
    show(s->w, s->shown);
    uint32_t w = s->w;
    uint64_t v = s->value;
    int shown = s->shown;               /* (s: the callback's state, freed with it) */
    if (shown && size_move_owed(c, w, v))
        return;
    callback_finish(c, v);
}

/* ShowWindow's command on w; the call then returns value (~0: was it visible). (Ends by callback_finish: also
   as a chained operation's last step.) */
static void show_cmd(struct call *c, uint32_t w, uint32_t cmd, uint64_t value)
{
    uint32_t st = A32(WND(w, style));
    if (value == ~0ull)
        value = (st & WS_VISIBLE) != 0;
    int what = (cmd == 2 || cmd == 6 || cmd == 7 || cmd == 11) && !(st & WS_MINIMIZE) ? 1
             : cmd == 3 && !(st & WS_MAXIMIZE) ? 1 : (cmd == 9 || cmd == 1) && (st & (WS_MINIMIZE | WS_MAXIMIZE)) ? 1 : 0;
    if (what && hooked(c, WH_CBT)) {
        cbt_begin(c, CBT_MINMAX, w, cmd, 0, 0, value);
        return;
    }
    show_cmd_go(c, w, cmd, value);
}

static void show_cmd_go(struct call *c, uint32_t w, uint32_t cmd, uint64_t value)
{
    uint32_t st = A32(WND(w, style));
    int shown = cmd != 0 /* SW_HIDE */, was = (st & WS_VISIBLE) != 0;
    /* SW_SHOWMINIMIZED, SW_MINIMIZE, SW_SHOWMINNOACTIVE, SW_FORCEMINIMIZE; SW_MAXIMIZE; SW_RESTORE, SW_SHOWNORMAL */
    int what = (cmd == 2 || cmd == 6 || cmd == 7 || cmd == 11) && !(st & WS_MINIMIZE) ? SW_STATE_MIN
             : cmd == 3 && !(st & WS_MAXIMIZE) ? SW_STATE_MAX
             : (cmd == 9 || cmd == 1) && (st & (WS_MINIMIZE | WS_MAXIMIZE)) ? SW_STATE_RESTORE : 0;
    if (value == ~0ull)
        value = (uint64_t)was;
    if (what && top_level(w) == w) {
        wstate_run(c, w, what, value, 0, 0);
        return;
    }
    struct showing *s = shown != was ? calloc(1, sizeof *s) : 0;
    if (!s) {
        callback_finish(c, value);
        return;
    }
    s->w = w;
    s->shown = shown;
    s->value = value;
    wnd_call(c, w, WM_SHOWWINDOW, (uint64_t)shown, 0, 0, -1, show_sent, s);
}

void nt_user_show_window(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    if (!w || w == desk_wnd) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    show_cmd(c, w, (uint32_t)arg(c, 1), ~0ull);
}

/* NtUserShowWindowAsync(hwnd, cmd): ShowWindow's command, its answer "started" (TRUE), not "was it visible" (Windows
   posts it to the window's thread; NOT carries it out as ShowWindow does, the window's WM_SHOWWINDOW sent to it) */
void nt_user_show_window_async(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    if (!w || w == desk_wnd) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    show_cmd(c, w, (uint32_t)arg(c, 1), 1);
}

/* WM_PAINT sent now (UpdateWindow, RedrawWindow's RDW_UPDATENOW); the call then returns value */
struct paint_now { uint64_t value; };

static void painted_now(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct paint_now *s = state;
    cbwnd_clear(c);
    callback_finish(c, s->value);
}

/* a parent without WS_CLIPCHILDREN still owes a paint over w (that paint will cover it: w waits, painted after
   it; win32k instead takes w's area out of the parent's update region, IntValidateParents) */
static int parent_owes(uint32_t w)
{
    const int32_t *ww = (const int32_t *)AREA(WND(w, rcWindow));
    uint32_t p = w;
    for (int n = 0; n < 32; n++) {
        uint64_t pp = A64(WND(p, spwndParent));
        if (!pp || OFF(pp) == desk_wnd)
            return 0;
        p = OFF(pp);
        if (A32(WND(p, style)) & 0x02000000u /* WS_CLIPCHILDREN */)
            return 0;
        struct upd *u = upd_find(p);
        if (u && u->r[0] < u->r[2] && u->r[1] < u->r[3]) {
            const int32_t *pc = (const int32_t *)AREA(WND(p, rcClient));
            if (u->r[0] + pc[0] < ww[2] && u->r[2] + pc[0] > ww[0] && u->r[1] + pc[1] < ww[3] && u->r[3] + pc[1] > ww[1])
                return 1;
        }
    }
    return 0;
}

static void paint_now(struct call *c, uint32_t w, uint64_t value)
{
    struct paint_now *s = upd_find(w) && visible(w) && !parent_owes(w) ? calloc(1, sizeof *s) : 0;
    if (!s) {
        done_value(c, value);
        return;
    }
    s->value = value;
    wnd_call(c, w, WM_PAINT, 0, 0, 0, -1, painted_now, s);
}

/* NtUserCallHwndLock(hwnd, routine) */
void nt_user_call_hwnd_lock(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    uint32_t routine = (uint32_t)arg(c, 1);
    if (!w) {
        done_value(c, 0);
        return;
    }
    if (routine == W32K_HWNDLOCK_ROUTINE_UPDATEWINDOW) {   /* (its children: later) */
        paint_now(c, w, 1);
        return;
    }
    if (routine == W32K_HWNDLOCK_ROUTINE_REDRAWFRAME) {    /* (frames: later) */
        done_value(c, 1);
        return;
    }
    if (routine == W32K_HWNDLOCK_ROUTINE_SETFOREGROUNDWINDOW || routine == 0xfffd0052u /* ..MOUSE */) {
        uint32_t w = live_wnd(arg(c, 0));
        if (w)
            cbt_begin(c, CBT_FOREGROUND, w, 0, 0, 0, 0);
        else
            done_value(c, 0);
        return;
    }
    if (routine == W32K_HWNDLOCK_ROUTINE_DRAWMENUBAR) {    /* (the frame recalculated, the bar drawn anew) */
        uint32_t w = wnd_of(arg(c, 0));
        if (w && !(A32(WND(w, style)) & WS_CHILD))
            frame_changed(c, w);
        else
            done_value(c, w != 0);
        return;
    }
    fprintf(stderr, "not: NtUserCallHwndLock: routine %u not implemented\n", routine);
    done_value(c, 0);
}

/* (r: a RECT read from the caller, 0 if addr is; -1: unreadable) */
static int read_rect(struct call *c, uint64_t addr, int32_t r[4], int32_t **out)
{
    *out = 0;
    if (!addr)
        return 0;
    if (peek(c->q.pid, addr, r, 16))
        return -1;
    *out = r;
    return 0;
}

/* NtUserInvalidateRect(hwnd, RECT *, erase): hwnd 0: every window */
void nt_user_invalidate_rect(struct call *c)
{
    int32_t b[4], *r;
    if (read_rect(c, arg(c, 1), b, &r)) {
        done_value(c, 0);
        return;
    }
    if (!arg(c, 0)) {
        for (uint32_t e = 0; e < N_HE; e++)
            if (*AREA(HE(e) + W32K_USER_HANDLE_ENTRY_type) == TYPE_WINDOW)
                invalidate(OFF(A64(HE(e) + W32K_USER_HANDLE_ENTRY_ptr)), 0, (uint32_t)arg(c, 2) != 0);
        done_value(c, 1);
        return;
    }
    uint32_t w = wnd_of(arg(c, 0));
    if (!w) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    invalidate(w, r, (uint32_t)arg(c, 2) != 0);
    done_value(c, 1);
}

/* NtUserScrollWindowEx(hwnd, dx, dy, scroll RECT *, clip RECT *, update HRGN, update RECT *, flags): the client
   area's pixels moved (within scroll and clip: by default all of it); what they left, the update (SW_INVALIDATE 2:
   to be painted, SW_ERASE 4: its background too); the window's owed painting moved along */
void nt_user_scroll_window_ex(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    int32_t dx = (int32_t)arg(c, 1), dy = (int32_t)arg(c, 2), sb[4], cb[4], *sr, *cr;
    uint32_t flags = (uint32_t)arg(c, 7);
    if (!w || read_rect(c, arg(c, 3), sb, &sr) || read_rect(c, arg(c, 4), cb, &cr)) {
        set_last_error(c, w ? 87 : ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);               /* (ERROR) */
        return;
    }
    int32_t *rcl = (int32_t *)AREA(WND(w, rcClient));
    int32_t a[4] = { 0, 0, rcl[2] - rcl[0], rcl[3] - rcl[1] };
    for (int k = 0; k < 2; k++) {
        const int32_t *r = k ? cr : sr;
        if (!r)
            continue;
        if (r[0] > a[0]) a[0] = r[0];
        if (r[1] > a[1]) a[1] = r[1];
        if (r[2] < a[2]) a[2] = r[2];
        if (r[3] < a[3]) a[3] = r[3];
    }
    if (flags & 1 /* SW_SCROLLCHILDREN */ && verbose)
        fprintf(stderr, "not: ScrollWindowEx: SW_SCROLLCHILDREN not yet\n");
    int32_t up[4] = { 0, 0, 0, 0 }, ex[2][4];      /* (what's left uncovered: a strip across, a strip down) */
    int nex = 0;
    if (a[0] < a[2] && a[1] < a[3] && visible(w) && (dx || dy)) {
        caret_off_in(w);
        gdi_scroll(w, a, dx, dy);
        caret_scrolled(w, a, dx, dy);
        int32_t k[4] = { a[0] + dx, a[1] + dy, a[2] + dx, a[3] + dy };   /* (what stays, within a) */
        for (int i = 0; i < 2; i++)
            if (k[i] < a[i]) k[i] = a[i];
        for (int i = 2; i < 4; i++)
            if (k[i] > a[i]) k[i] = a[i];
        if (k[0] >= k[2] || k[1] >= k[3])
            memcpy(ex[nex++], a, 16);
        else {
            if (dy) {
                int32_t e[4] = { a[0], dy > 0 ? a[1] : k[3], a[2], dy > 0 ? k[1] : a[3] };
                memcpy(ex[nex++], e, 16);
            }
            if (dx) {
                int32_t e[4] = { dx > 0 ? a[0] : k[2], k[1], dx > 0 ? k[0] : a[2], k[3] };
                memcpy(ex[nex++], e, 16);
            }
        }
        struct upd *u = upd_find(w);    /* (owed painting inside a: there, and where it went) */
        if (u && u->r[0] < u->r[2] && u->r[1] < u->r[3] &&
            u->r[0] < a[2] && u->r[2] > a[0] && u->r[1] < a[3] && u->r[3] > a[1]) {
            int32_t m[4] = { u->r[0] + dx, u->r[1] + dy, u->r[2] + dx, u->r[3] + dy };
            invalidate(w, m, u->erase);
        }
        for (int i = 0; i < nex; i++) {
            if (ex[i][0] >= ex[i][2] || ex[i][1] >= ex[i][3])
                continue;
            if (up[0] >= up[2] || up[1] >= up[3])
                memcpy(up, ex[i], 16);
            else {
                if (ex[i][0] < up[0]) up[0] = ex[i][0];
                if (ex[i][1] < up[1]) up[1] = ex[i][1];
                if (ex[i][2] > up[2]) up[2] = ex[i][2];
                if (ex[i][3] > up[3]) up[3] = ex[i][3];
            }
            if (flags & 2)
                invalidate(w, ex[i], (flags & 4) != 0);
        }
    }
    if (arg(c, 5))
        gdi_region_set_rect(arg(c, 5), up);
    if (arg(c, 6))
        poke(c->q.pid, arg(c, 6), up, 16);
    done_value(c, up[0] < up[2] && up[1] < up[3] ? 2 : 1);   /* SIMPLEREGION, NULLREGION */
}

/* NtUserValidateRect(hwnd, RECT *) */
void nt_user_validate_rect(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    if (w)
        validate(w);
    done_value(c, w != 0);
}

/* NtUserRedrawWindow(hwnd, RECT *, hrgn, flags) (the region: later) */
#define RDW_INVALIDATE 0x0001u
#define RDW_ERASE 0x0004u
#define RDW_VALIDATE 0x0008u
#define RDW_UPDATENOW 0x0100u
#define RDW_FRAME 0x0400u
#define RDW_ERASENOW 0x0200u

/* NtUserLockWindowUpdate(hwnd): one window at a time locked, none with 0. Its drawing is not held back
   (NOT draws each window's own surface: nothing of one window spills into another's) */
void nt_user_lock_window_update(struct call *c)
{
    static uint64_t locked;
    uint64_t h = arg(c, 0);
    if (h && locked && locked != h && wnd_of(locked)) {
        done_value(c, 0);
        return;
    }
    locked = h;
    done_value(c, 1);
}

void nt_user_redraw_window(struct call *c)
{
    uint32_t w = arg(c, 0) ? wnd_of(arg(c, 0)) : desk_wnd, flags = (uint32_t)arg(c, 3);
    int32_t b[4], *r;
    if (!w || read_rect(c, arg(c, 1), b, &r)) {
        done_value(c, 0);
        return;
    }
    if (flags & RDW_INVALIDATE)
        invalidate(w, r, (flags & RDW_ERASE) != 0);
    if ((flags & (RDW_INVALIDATE | RDW_FRAME)) == (RDW_INVALIDATE | RDW_FRAME))
        frame_dirty(w);
    if (flags & RDW_VALIDATE)
        validate(w);
    if (flags & (RDW_UPDATENOW | RDW_ERASENOW)) {
        paint_now(c, w, 1);
        return;
    }
    done_value(c, 1);
}

/* NtUserGetUpdateRect(hwnd, RECT *, erase): whether it needs painting */
void nt_user_get_update_rect(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    struct upd *u = w ? upd_find(w) : 0;
    int32_t z[4] = { 0, 0, 0, 0 };
    if (arg(c, 1))
        poke(c->q.pid, arg(c, 1), u ? u->r : z, 16);
    done_value(c, u != 0);
}

/* NtUserGetUpdateRgn(hwnd, hrgn, erase): what needs painting, into hrgn (client coordinates; NOT keeps it a
   rectangle); NULLREGION 1, SIMPLEREGION 2, ERROR 0 */
void nt_user_get_update_rgn(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    struct upd *u = w ? upd_find(w) : 0;
    int32_t z[4] = { 0, 0, 0, 0 };
    const int32_t *r = u ? u->r : z;
    if (!w || !gdi_region_set_rect(arg(c, 1), r)) {
        done_value(c, 0);
        return;
    }
    done_value(c, r[0] < r[2] && r[1] < r[3] ? 2 : 1);
}

/* NtUserBeginPaint(hwnd, PAINTSTRUCT *): a DC on the client area; what needs painting validated,
   erased first if asked (WM_ERASEBKGND: the procedure's, or DefWindowProc's class brush) */
struct begin { uint64_t ps, hdc; int32_t r[4]; uint32_t w; int erase; };

static int paintstruct(struct call *c, struct begin *s, int erase_left)
{
    uint8_t b[36] = { 0 };              /* hdc, fErase, rcPaint, fRestore, fIncUpdate */
    *(uint64_t *)(b + 0) = s->hdc;
    *(uint32_t *)(b + 8) = (uint32_t)erase_left;
    memcpy(b + 12, s->r, 16);
    return poke(c->q.pid, s->ps, b, sizeof b);
}

static void erased(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct begin *s = state;
    uint64_t r = cb_result(res, len);
    cbwnd_clear(c);
    paintstruct(c, s, status || !r);
    callback_finish(c, s->hdc);
}

static void begin_erase(struct call *c, struct begin *s)
{
    if (s->erase) {
        wnd_call(c, s->w, WM_ERASEBKGND, s->hdc, 0, 0, -1, erased, s);
        return;
    }
    int bad = paintstruct(c, s, 0);
    callback_finish(c, bad ? 0 : s->hdc);   /* (frees s) */
}

static void nc_painted(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    cbwnd_clear(c);
    begin_erase(c, state);
}

void nt_user_begin_paint(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    uint64_t hdc = w ? gdi_dc_make(c, w, 1) : 0;
    struct begin *s = hdc ? calloc(1, sizeof *s) : 0;
    if (!s) {
        if (hdc)
            gdi_dc_free(c, hdc);
        done_value(c, 0);
        return;
    }
    struct upd *u = upd_find(w);
    int erase = u && u->erase, frame = u && u->frame;
    caret_off_in(w);                    /* (as Windows: not drawn over; it comes back blinking) */
    s->ps = arg(c, 1);
    s->hdc = hdc;
    s->w = w;
    s->erase = erase;
    if (u) {
        memcpy(s->r, u->r, 16);
        /* (its DC clipped to the update area, as win32k: WM_ERASEBKGND, whole-window fills leave the rest
           alone. A toolbar re-enabling some buttons erases those, not the others.) */
        uint64_t cls = A64(WND(w, pcls));
        uint32_t fl = 0x10000u /* DCX_USESTYLE */ | 0x200u /* DCX_INTERSECTUPDATE */;
        if (cls && (A32(OFF(cls) + W32K_CLS_style) & 0x80u /* CS_PARENTDC */))
            fl |= 0x20u;                /* DCX_PARENTCLIP */
        int32_t *cr = (int32_t *)AREA(WND(w, rcClient)), us[4];
        us[0] = u->r[0] + cr[0], us[1] = u->r[1] + cr[1], us[2] = u->r[2] + cr[0], us[3] = u->r[3] + cr[1];
        gdi_dc_flags(hdc, fl, 0, us);
    }
    validate(w);
    if (frame) {                        /* (the frame first, as Windows: WM_NCPAINT, the whole of it) */
        wnd_call(c, w, WM_NCPAINT, 1, 0, 0, -1, nc_painted, s);
        return;
    }
    if (erase) {
        wnd_call(c, w, WM_ERASEBKGND, hdc, 0, 0, -1, erased, s);
        return;
    }
    int bad = paintstruct(c, s, 0);
    free(s);
    done_value(c, bad ? 0 : hdc);
}

/* NtUserEndPaint(hwnd, PAINTSTRUCT *): its DC gone, what it drew shown */
void nt_user_end_paint(struct call *c)
{
    uint64_t hdc = 0;
    if (arg(c, 1))
        peek(c->q.pid, arg(c, 1), &hdc, 8);
    if (hdc)
        gdi_dc_free(c, hdc);
    display_flush();
    done_value(c, 1);
}

/* NtUserGetDC(hwnd), NtUserGetDCEx(hwnd, hrgn, flags), NtUserGetWindowDC(hwnd): hwnd 0: the screen */
#define DCX_WINDOW 0x1u

static void get_dc(struct call *c, int client)
{
    uint32_t w = arg(c, 0) ? wnd_of(arg(c, 0)) : desk_wnd;
    done_value(c, w ? gdi_dc_make(c, w, client) : 0);
}

void nt_user_get_dc(struct call *c) { get_dc(c, 1); }
void nt_user_get_window_dc(struct call *c) { get_dc(c, 0); }

/* GetDCEx: DCX_CLIPCHILDREN, DCX_CLIPSIBLINGS, DCX_USESTYLE (CS_PARENTDC with it: DCX_PARENTCLIP),
   DCX_PARENTCLIP, DCX_INTERSECTRGN, DCX_EXCLUDERGN, DCX_INTERSECTUPDATE, DCX_EXCLUDEUPDATE */
void nt_user_get_dc_ex(struct call *c)
{
    uint32_t flags = (uint32_t)arg(c, 2), w = arg(c, 0) ? wnd_of(arg(c, 0)) : desk_wnd;
    uint64_t hdc = w ? gdi_dc_make(c, w, !(flags & DCX_WINDOW)) : 0;
    if (hdc && w != desk_wnd) {
        uint64_t cls = A64(WND(w, pcls));
        if ((flags & 0x10000u /* DCX_USESTYLE */) && cls && (A32(OFF(cls) + W32K_CLS_style) & 0x80u /* CS_PARENTDC */))
            flags |= 0x20u;
        struct upd *u = upd_find(w);
        int32_t *cr = (int32_t *)AREA(WND(w, rcClient)), us[4];
        if (u)
            us[0] = u->r[0] + cr[0], us[1] = u->r[1] + cr[1], us[2] = u->r[2] + cr[0], us[3] = u->r[3] + cr[1];
        gdi_dc_flags(hdc, flags, arg(c, 1), u ? us : 0);
    }
    done_value(c, hdc);
}

static uint64_t dwp_begin(struct call *c, uint64_t count);
/* NtUserCallOneParam's routines that are windows' (1: answered) */
int win_call_one_param(struct call *c, uint64_t param, uint32_t routine)
{
    if (routine == 0xfffe000e) {        /* ONEPARAM_ROUTINE_GETDESKTOPMAPPING: a desktop pointer at the client's view
                                           (user32's DesktopPtrToUser, past its own desktop's range); 0: none */
        uint64_t v = w32k_view(c->q.pid), r = 0;
        if (w32k_wow(c->q.pid)) {
            if (v && param >= W32K_SERVER32 && param < W32K_SERVER32 + (uint64_t)W32K_SIZE)
                r = v + (param - W32K_SERVER32);
        } else if (v && param >= W32K_SERVER && param < W32K_SERVER + W32K_SIZE)
            r = v + (param - W32K_SERVER);
        done_value(c, r);
        return 1;
    }
    if (routine == 0xfffe000d) {        /* ONEPARAM_ROUTINE_ENABLEPROCWNDGHSTING (DisableProcessWindowsGhosting:
                                           Inno Setup's): no ghost windows here, nothing to turn off */
        done_value(c, 1);
        return 1;
    }
    if (routine == 0x35) {              /* ONEPARAM_ROUTINE_REALIZEPALETTE (after POSTQUITMESSAGE 51, PREPAREFORLOGOFF) */
        done_value(c, gdi_realize_palette(param));
        return 1;
    }
    if (routine == 46) {                /* ONEPARAM_ROUTINE_LOCKFOREGNDWINDOW (GETWINSTAINFO 44, HANDLESYSTHRDCREATFAIL
                                           45): LockSetForegroundWindow, Notepad3's: taken (no foreground lock to keep) */
        done_value(c, 1);
        return 1;
    }
    if (routine == 41) {                /* ONEPARAM_ROUTINE_GETKEYBOARDTYPE: an enhanced 101/102-key, 12 F keys */
        done_value(c, param == 0 ? 4 : param == 2 ? 12 : 0);
        return 1;
    }
    if (routine == 37) {                /* ONEPARAM_ROUTINE_ENUMCLIPBOARDFORMATS (CREATEEMPTYCUROBJECT 33 + 4) */
        done_value(c, clip_enum(c, (uint32_t)param));
        return 1;
    }
    if (routine == 0x1e) {              /* ONEPARAM_ROUTINE_BEGINDEFERWNDPOS (just before WINDOWFROMDC, 31) */
        done_value(c, dwp_begin(c, param));
        return 1;
    }
    if (routine == 39) {                /* ONEPARAM_ROUTINE_GETINPUTEVENT (GETCURSORPOS 38 + 1): MsgWaitForMultipleObjects'
                                           wake mask set, its event's handle back (0149: a later user32 waits on it) */
        struct gthr *t = gui_thread(c);
        if (t && !t->wake_o) {
            uint64_t h = event_new(c->q.pid, 0, 1);
            struct handle *x = h ? handle_get(c->q.pid, h, H_EVENT) : 0;
            if (x) {
                t->wake_h = h;
                t->wake_o = obj_get(x->o);
            }
        }
        if (!t || !t->wake_o) {
            done_value(c, 0);
            return 1;
        }
        t->wake_mask = (uint32_t)param;
        queue_bits(t);                  /* (and wake_check) */
        done_value(c, t->wake_h);
        return 1;
    }
    if (routine == W32K_ONEPARAM_ROUTINE_SHOWCURSOR) {     /* ShowCursor(show): the thread's display count, new
                                                               (the host's pointer stays: hiding it, later) */
        static struct { int pid, tid, n; } sc[64];
        int i, free_i = -1;
        for (i = 0; i < 64; i++) {
            if (sc[i].pid == c->q.pid && sc[i].tid == c->q.tid)
                break;
            if (free_i < 0 && !sc[i].pid)
                free_i = i;
        }
        if (i == 64)
            i = free_i >= 0 ? free_i : (int)(c->q.tid % 64);
        if (sc[i].pid != c->q.pid || sc[i].tid != c->q.tid)
            sc[i].pid = c->q.pid, sc[i].tid = c->q.tid, sc[i].n = 0;
        sc[i].n += param ? 1 : -1;
        done_value(c, (uint64_t)(int64_t)sc[i].n);
        return 1;
    }
    if (routine == 43) {                /* ONEPARAM_ROUTINE_GETQUEUESTATUS (between GETWINSTAINFO's 44 and
                                           GETPROCDEFLAYOUT's 42): win32k's IntGetQueueStatus, the kinds asked:
                                           new ones low, all waiting high, the new ones reported cleared (Qt's
                                           event loop asks on every pass) */
        struct gthr *t = gui_thread(c);
        if (!t || !t->cti) {
            done_value(c, 0);
            return 1;
        }
        uint16_t ask = (uint16_t)(param & (0x04FF /* QS_ALLINPUT */ | 0x0100 /* QS_ALLPOSTMESSAGE */ | 0x8000 /* QS_SMRESULT */));
        uint16_t *wake = (uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsWakeBits);
        uint16_t *change = (uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsChangeBits);
        uint16_t w0 = *wake, c0 = *change;
        queue_bits(t);                  /* (what waits now; new: only kinds not waiting before, queue_bits sets the
                                           change bits of all that waits) */
        *change = (uint16_t)(c0 | (*wake & ~w0)) & *wake;
        uint32_t r = (uint32_t)(*change & ask) | (uint32_t)(*wake & ask) << 16;
        *change &= (uint16_t)~ask;
        done_value(c, r);
        return 1;
    }
    if (routine == W32K_ONEPARAM_ROUTINE_MESSAGEBEEP) {    /* (no sound yet: done) */
        done_value(c, 1);
        return 1;
    }
    if (routine == W32K_ONEPARAM_ROUTINE_GETKEYBOARDLAYOUT) {  /* (the host's: every thread's the same) */
        done_value(c, kl_hkl[kl_cur]);
        return 1;
    }
    if (routine == W32K_ONEPARAM_ROUTINE_CREATEEMPTYCUROBJECT) {
        done_value(c, cursor_create_empty(c));
        return 1;
    }
    if (routine == W32K_ONEPARAM_ROUTINE_GETCURSORPOS) {
        int32_t pt[2] = { last_sx, last_sy };
        done_value(c, param && !poke(c->q.pid, param, pt, 8));
        return 1;
    }
    if (routine == W32K_ONEPARAM_ROUTINE_RELEASEDC) {
        done_value(c, (uint64_t)gdi_dc_free(c, param));
        display_flush();
        return 1;
    }
    if (routine == W32K_ONEPARAM_ROUTINE_WINDOWFROMDC) {
        done_value(c, hwnd_of(gdi_dc_window(param)));
        return 1;
    }
    if (routine == W32K_ONEPARAM_ROUTINE_POSTQUITMESSAGE) {
        struct gthr *t = gui_thread(c);
        if (t) {
            t->quit = 1;
            t->quit_code = (uint32_t)param;
            wake(t);
        }
        done_value(c, t != 0);
        return 1;
    }
    return 0;
}

/* ---- messages ---- */

/* NtUserPostMessage(hwnd, msg, wParam, lParam): to the window's thread's queue (0: the caller's) */
void nt_user_post_message(struct call *c)
{
    uint64_t hwnd = arg(c, 0);
    struct gthr *t;
    if (hwnd) {
        uint32_t w = wnd_of(hwnd);
        t = w ? gthr_of(A64(WND(w, head) + W32K_THRDESKHEAD_pti)) : 0;
    } else
        t = gui_thread(c);
    struct qmsg *m = t ? calloc(1, sizeof *m) : 0;
    if (!m) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    m->hwnd = hwnd;
    m->msg = (uint32_t)arg(c, 1);
    m->wp = arg(c, 2);
    m->lp = arg(c, 3);
    m->time = now_ms();
    *t->posted_end = m;
    t->posted_end = &m->next;
    done_value(c, 1);
    wake(t);
}

/* NtUserFindWindowEx(parent, child after, UNICODE_STRING *class, UNICODE_STRING *name, type): the next of parent's
   children (0 or HWND_MESSAGE: top-level windows) after that one whose class (an atom as Buffer, or a name) and
   title (case ignored; none given: any) match; 0: none */
void nt_user_find_window_ex(struct call *c)
{
    uint64_t ph = arg(c, 0);
    uint32_t parent = ph && ph != (uint64_t)-3 ? live_wnd(ph) : desk_wnd;
    struct { uint16_t len, max; uint32_t pad; uint64_t buf; } cu = { 0 }, nu = { 0 };
    if (!parent || (arg(c, 2) && peek(c->q.pid, arg(c, 2), &cu, sizeof cu)) ||
        (arg(c, 3) && peek(c->q.pid, arg(c, 3), &nu, sizeof nu))) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    uint16_t atom = 0;
    if (cu.buf) {
        atom = class_atom(c, arg(c, 2), 0, 0, 0);
        if (!atom) {                    /* (a class nobody registered: nothing is of it) */
            done_value(c, 0);
            return;
        }
    }
    uint16_t name[256];
    uint32_t nn = 0;
    if (nu.buf) {
        nn = nu.len / 2u;
        if (nn > 255 || peek(c->q.pid, nu.buf, name, 2 * nn)) {
            done_value(c, 0);
            return;
        }
    }
    uint64_t ch = A64(WND(parent, spwndChild));
    if (arg(c, 1)) {
        uint32_t after = live_wnd(arg(c, 1));
        if (!after || OFF(A64(WND(after, spwndParent))) != parent) {
            done_value(c, 0);
            return;
        }
        ch = A64(WND(after, spwndNext));
    }
    for (; ch; ch = A64(WND(OFF(ch), spwndNext))) {
        uint32_t w = OFF(ch);
        if (atom) {
            uint32_t k = OFF(A64(WND(w, pcls)));
            if (*(uint16_t *)AREA(k + W32K_CLS_atomClassName) != atom && *(uint16_t *)AREA(k + W32K_CLS_atomNVClassName) != atom)
                continue;
        }
        if (nu.buf) {
            uint32_t tl = A32(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Length) / 2;
            uint64_t tb = A64(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Buffer);
            if (tl != nn)
                continue;
            const uint16_t *t = tb ? (const uint16_t *)AREA(OFF(tb)) : 0;
            uint32_t i = 0;
            for (; i < nn && t; i++) {
                uint16_t a = t[i], b = name[i];
                if (a < 128 && b < 128 && (a | 0x20) >= 'a' && (a | 0x20) <= 'z')
                    a |= 0x20, b |= 0x20;
                if (a != b)
                    break;
            }
            if (i != nn)
                continue;
        }
        done_value(c, hwnd_of(w));
        return;
    }
    done_value(c, 0);
}

/* NtUserQueryWindow(hwnd, what): its process's and thread's ids (0, 1; REAL_ID 5 the process's), the active and
   focus windows (2, 3; NOT has one of each), hung (4: no), the foreground (6: the active one); IME ones (7-9): none */
void nt_user_query_window(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    struct gthr *t = w ? gthr_of(A64(WND(w, head) + W32K_THRDESKHEAD_pti)) : 0;
    uint64_t r = 0;
    if (!w) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    switch ((uint32_t)arg(c, 1)) {
    case 0:
    case 5:
        r = t ? NT_ID(t->pid) : 0;
        break;
    case 1:
        r = t ? NT_ID(t->tid) : 0;
        break;
    case 2:
    case 6:
        r = hwnd_of(active_wnd);
        break;
    case 3:
        r = hwnd_of(focus_wnd);
        break;
    }
    done_value(c, r);
}

/* NtUserEnumDisplaySettings(device, mode, DEVMODEW *, flags): one mode, the screen as it is (32 bits, 60 Hz, at
   0,0): mode 0, ENUM_CURRENT_SETTINGS (-1), ENUM_REGISTRY_SETTINGS (-2); copied as far as the caller's dmSize */
void nt_user_enum_display_settings(struct call *c)
{
    int32_t mode = (int32_t)arg(c, 1);
    uint16_t size = 0;
    if (!arg(c, 2) || peek(c->q.pid, arg(c, 2) + 68, &size, 2)) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    if (mode != 0 && mode != -1 && mode != -2) {
        done(c, 0xC0000001u);           /* STATUS_UNSUCCESSFUL: no more modes */
        return;
    }
    uint8_t dm[220] = { 0 };
    static const char name[] = "NOT";
    for (int i = 0; name[i]; i++)
        *(uint16_t *)(dm + 2 * i) = (uint8_t)name[i];
    *(uint16_t *)(dm + 64) = 0x401;     /* dmSpecVersion: DM_SPECVERSION */
    *(uint16_t *)(dm + 68) = sizeof dm;
    *(uint32_t *)(dm + 72) = 0x20 | 0x40000 | 0x80000 | 0x100000 | 0x200000 | 0x400000;  /* POSITION, BITSPERPEL,
                                           PELSWIDTH, PELSHEIGHT, DISPLAYFLAGS, DISPLAYFREQUENCY */
    *(uint32_t *)(dm + 168) = 32;
    *(uint32_t *)(dm + 172) = A32(OFF_SI + W32K_SERVERINFO_aiSysMet);
    *(uint32_t *)(dm + 176) = A32(OFF_SI + W32K_SERVERINFO_aiSysMet + 4);
    *(uint32_t *)(dm + 184) = 60;
    uint32_t n = size < sizeof dm ? size : sizeof dm;
    done(c, poke(c->q.pid, arg(c, 2), dm, n) ? STATUS_ACCESS_VIOLATION : STATUS_SUCCESS);
}

/* NtUserChangeDisplaySettings(device, DEVMODEW *, flags, lParam): NOT's one mode, the screen as it is (a host
   window system's: NOT does not change the host's mode). No DEVMODE (back to the registry's) or a mode that is the
   current one in every field it names: DISP_CHANGE_SUCCESSFUL, CDS_TEST too; another mode: DISP_CHANGE_BADMODE, so
   a game falls back to a window or the desktop's size */
void nt_user_change_display_settings(struct call *c)
{
    uint64_t pdm = arg(c, 1);
    if (!pdm) {
        done_value(c, 0);
        return;
    }
    uint8_t dm[188];
    uint16_t size = 0;
    if (peek(c->q.pid, pdm + 68, &size, 2) || size < sizeof dm || peek(c->q.pid, pdm, dm, sizeof dm)) {
        done_value(c, (uint64_t)(int64_t)-5);   /* DISP_CHANGE_BADPARAM */
        return;
    }
    uint32_t fields = *(uint32_t *)(dm + 72);
    uint32_t bpp = *(uint32_t *)(dm + 168), w = *(uint32_t *)(dm + 172), h = *(uint32_t *)(dm + 176),
             hz = *(uint32_t *)(dm + 184);
    int same = (!(fields & 0x40000) || bpp == 32) &&
               (!(fields & 0x80000) || w == A32(OFF_SI + W32K_SERVERINFO_aiSysMet)) &&
               (!(fields & 0x100000) || h == A32(OFF_SI + W32K_SERVERINFO_aiSysMet + 4)) &&
               (!(fields & 0x400000) || hz <= 1 || hz == 60);
    if (!same && verbose)
        fprintf(stderr, "not: ChangeDisplaySettings %ux%u %u bits %u Hz: not the screen's mode\n", w, h, bpp, hz);
    done_value(c, same ? 0 : (uint64_t)(int64_t)-2);    /* DISP_CHANGE_BADMODE */
}

/* NtUserGetGuiResources(process, what): its GDI objects (0, and the peak 2: the same) or its windows (1: the
   user objects NOT counts); only the caller's own process (-1) */
void nt_user_get_gui_resources(struct call *c)
{
    if (arg(c, 0) != (uint64_t)-1) {
        set_last_error(c, 6);           /* ERROR_INVALID_HANDLE: (no other processes' handles in NOT) */
        done_value(c, 0);
        return;
    }
    uint32_t what = (uint32_t)arg(c, 1), n = 0;
    if (what == 0 || what == 2)
        n = (uint32_t)gdi_count(c->q.pid);
    else if (what == 1 || what == 4)
        for (int64_t i = 0; i < N_HE; i++) {
            uint32_t e = HE(i);
            if (*AREA(e + W32K_USER_HANDLE_ENTRY_type) != TYPE_WINDOW || !A64(e + W32K_USER_HANDLE_ENTRY_ptr))
                continue;
            struct gthr *t = gthr_of(A64(WND(OFF(A64(e + W32K_USER_HANDLE_ENTRY_ptr)), head) + W32K_THRDESKHEAD_pti));
            n += t && t->pid == c->q.pid;
        }
    done_value(c, n);
}

/* NtUserPostThreadMessage(thread id, msg, wParam, lParam): onto that thread's queue, no window */
void nt_user_post_thread_message(struct call *c)
{
    struct gthr *t = 0;
    for (int i = 0; i < NGTHR && !t; i++)
        if (gthr[i].pid && NT_ID(gthr[i].tid) == (uint32_t)arg(c, 0))
            t = &gthr[i];
    struct qmsg *m = t ? calloc(1, sizeof *m) : 0;
    if (!m) {
        set_last_error(c, 1444);        /* ERROR_INVALID_THREAD_ID: (no such thread, or no queue) */
        done_value(c, 0);
        return;
    }
    m->msg = (uint32_t)arg(c, 1);
    m->wp = arg(c, 2);
    m->lp = arg(c, 3);
    m->time = now_ms();
    *t->posted_end = m;
    t->posted_end = &m->next;
    done_value(c, 1);
    wake(t);
}

/* the first message matching (hwnd 0: any; min..max, 0 0: any); removed if asked. Posted ones before the
   input's (the mouse's, the keyboard's), as Windows' two queues: what a hook posts on a pointer move is taken
   before the button pressed after it (the shell menus' tracked item) */
static struct qmsg *take(struct gthr *t, uint64_t hwnd, uint32_t lo, uint32_t hi, int remove)
{
    for (int pass = 0; pass < 2; pass++)
    for (struct qmsg **e = &t->posted; *e; e = &(*e)->next) {
        struct qmsg *m = *e;
        if (m->input != pass && m->msg < NOT_MSG_FIRST)
            continue;
        if (pass && m->msg >= NOT_MSG_FIRST)
            continue;                   /* (NOT's own: seen in the first pass) */
        if (hwnd == (uint64_t)-1 ? m->hwnd != 0 : hwnd && m->hwnd != hwnd)   /* (-1: the thread's own, no window) */
            continue;
        int internal = m->msg >= NOT_MSG_FIRST;
        if ((lo || hi) && !internal && (m->msg < lo || m->msg > hi))
            continue;
        if (remove || internal) {
            *e = m->next;
            if (!*e)
                t->posted_end = e;
        }
        return m;
    }
    return 0;
}

static int in_range(uint32_t msg, uint32_t lo, uint32_t hi)
{
    return (!lo && !hi) || (msg >= lo && msg <= hi);
}

/* MSG: hwnd, message, wParam, lParam, time, pt, lPrivate */
static int msg_out(struct call *c, uint64_t at, struct qmsg *m)
{
    uint8_t b[48] = { 0 };
    *(uint64_t *)(b + 0) = m->hwnd;
    *(uint32_t *)(b + 8) = m->msg;
    *(uint64_t *)(b + 16) = m->wp;
    *(uint64_t *)(b + 24) = m->lp;
    *(uint32_t *)(b + 32) = m->time;
    memcpy(b + 36, AREA(OFF_SI + W32K_SERVERINFO_ptCursor), 8);
    return poke(c->q.pid, at, b, sizeof b);
}

/* the message given (MSG at at): WH_GETMESSAGE sees it first (and may change it); then the call's value */
struct getmsg { uint64_t at, v; };

static void getmsg_after(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct getmsg *g = state;
    if (!status && len >= HA + 48)
        poke(c->q.pid, g->at, (const uint8_t *)res + HA, 48);
    callback_finish(c, g->v);
}

static void getmsg_done(struct call *c, uint64_t at, int bad, uint64_t ok_v, uint64_t bad_v, int removed)
{
    uint8_t msg[48];
    struct getmsg *g;
    if (!bad && hooked(c, WH_GETMESSAGE) && !peek(c->q.pid, at, msg, 48) && (g = calloc(1, sizeof *g))) {
        g->at = at, g->v = ok_v;
        hook_first(c, WH_GETMESSAGE, 0 /* HC_ACTION */, (uint64_t)removed, 0, 1, msg, 48, getmsg_after, g);
        return;
    }
    callback_finish(c, bad ? bad_v : ok_v);
}

/* NtUserPeekMessage(MSG *, hwnd, min, max, remove), NtUserGetMessage(MSG *, hwnd, min, max): one search; GetMessage
   waits (FALSE for WM_QUIT). Messages sent to the thread run first; the call's value by callback_finish (the call
   may be a callback's return by then) */
static void retrieve(struct call *c, const struct rq *r)
{
    struct gthr *t = gui_thread(c);
    uint64_t bad_v = r->peek ? 0 : (uint64_t)-1;
    if (!t) {
        callback_finish(c, bad_v);
        return;
    }
    int remove = r->peek == 2 ? 0 : r->peek ? (r->flags & 1) != 0 : 1;   /* (PM_REMOVE) */
    if (sent_first(c, t, r))
        return;
    if (r->peek != 2) {                 /* (the change bits of what it looks at: cleared, to be waited on if it finds
                                           nothing; as win32k's co_IntPeekMessage. PM_QS_*: those kinds alone) */
        uint32_t pm = r->peek && r->flags >> 16 ? r->flags >> 16 : 0xFFFF;
        uint16_t *change = (uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsChangeBits);
        if (pm & QS_POSTMESSAGE)
            *change &= (uint16_t)~(QS_POSTMESSAGE | 0x0080 /* QS_HOTKEY */ | 0x0010 /* QS_TIMER */ |
                                   (!r->lo && !r->hi ? QS_ALLPOSTMESSAGE : 0));
        if (pm & 0x0007)                /* QS_INPUT */
            *change &= (uint16_t)~0x0407;
    }
    struct qmsg *m;
    while ((m = take(t, r->hwnd, r->lo, r->hi, remove)) && m->msg >= NOT_MSG_FIRST)
        if (m->msg == NOT_MSG_ACTIVATE ? act_run(c, m, r) : host_pos(c, m, r))
            return;
    struct qmsg quit = { 0, 0, t->quit_code, 0, WM_QUIT, now_ms() };
    if (!m && t->quit) {
        m = &quit;
        if (remove)
            t->quit = 0;
    }
    struct qmsg paint = { 0, 0, 0, 0, WM_PAINT, now_ms() };   /* (WM_PAINT stays until painted) */
    if (!m && in_range(WM_PAINT, r->lo, r->hi) && (paint.hwnd = hwnd_of(paint_window(t, r->hwnd))))
        m = &paint;
    struct qmsg tm;                     /* (a timer due: the last, as Windows) */
    if (!m && timer_take(t, r->hwnd, r->lo, r->hi, remove, &tm))
        m = &paint, paint = tm;
    if (!m) {
        queue_bits(t);
        if (r->peek == 1) {
            callback_finish(c, 0);
            return;
        }
        t->getting = c;                 /* (waits: answered when a message comes, or a timer's due) */
        t->getting_rq = *r;
        return;
    }
    if (r->peek == 2) {                 /* (WaitMessage: one is there) */
        queue_bits(t);
        callback_finish(c, 1);
        return;
    }
    if (remove && m != &quit && m != &paint && input_hooked(c, m, r))
        return;
    if (remove && m != &quit && m != &paint && setcursor_first(c, m, r))
        return;
    int bad = msg_out(c, r->at, m), is_quit = m->msg == WM_QUIT;   /* (FALSE for any WM_QUIT, as win32k: a posted
                                                                        one too, Far's way to end its window thread) */
    if (remove && m != &quit && m != &paint)
        free(m);
    queue_bits(t);
    getmsg_done(c, r->at, bad, is_quit && !r->peek ? 0 : 1, bad_v, remove);
}

/* a message taken, on its way out (m freed): the mouse's first (WM_NCHITTEST, WM_SETCURSOR), else as it is */
static void deliver(struct call *c, struct qmsg *m, const struct rq *r)
{
    struct gthr *t = gui_thread(c);
    if (setcursor_first(c, m, r))
        return;
    int bad = msg_out(c, r->at, m);
    free(m);
    if (t)
        queue_bits(t);
    getmsg_done(c, r->at, bad, 1, r->peek ? 0 : (uint64_t)-1, 1);
}

/* WH_KEYBOARD, WH_MOUSE: a keyboard or mouse message taken goes by them first; nonzero: thrown away, on to
   the next (1: a hook runs, the call held) */
struct inhook { struct qmsg *m; struct rq rq; };

static void input_hook_done(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct inhook *h = state;
    struct qmsg *m = h->m;
    struct rq r = h->rq;
    if (!status && hook_result(res, len)) {
        free(m);
        restart(c, &r, h);
        return;
    }
    callback_state_set(c, 0);           /* (frees h) */
    deliver(c, m, &r);
}

static int input_hooked(struct call *c, struct qmsg *m, const struct rq *r)
{
    int key = m->msg >= 0x0100 && m->msg <= 0x0109;
    int mouse = (m->msg >= 0x0200 && m->msg <= 0x020E) || (m->msg >= 0x00A0 && m->msg <= 0x00AD);
    if (!(key && hooked(c, 2 /* WH_KEYBOARD */)) && !(mouse && hooked(c, WH_MOUSE)))
        return 0;
    struct inhook *h = calloc(1, sizeof *h);
    if (!h)
        return 0;
    h->m = m, h->rq = *r;
    if (key)                            /* (the key, the keystroke's flags: as WM_KEYDOWN's) */
        return hook_first(c, 2, 0 /* HC_ACTION */, m->wp, m->lp, 0, 0, 0, input_hook_done, h) || (free(h), 0);
    uint8_t e[40];                      /* MOUSEHOOKSTRUCTEX: pt, hwnd, wHitTestCode, dwExtraInfo, mouseData */
    memset(e, 0, sizeof e);
    int32_t pt[2];
    memcpy(pt, AREA(OFF_SI + W32K_SERVERINFO_ptCursor), 8);
    if (m->has_pt)                      /* (its own point: kept after its WM_NCHITTEST was asked) */
        pt[0] = m->sx, pt[1] = m->sy;
    memcpy(e, pt, 8);
    memcpy(e + 8, &m->hwnd, 8);
    uint32_t hit = m->msg >= 0x0200 ? 1 /* HTCLIENT */ : (uint32_t)m->wp;
    memcpy(e + 16, &hit, 4);
    uint32_t md = m->msg == 0x020A || m->msg == 0x020E ? (uint32_t)(m->wp >> 16) << 16 : 0;   /* (the wheel's delta) */
    memcpy(e + 32, &md, 4);
    return hook_first(c, WH_MOUSE, 0, m->msg, 0, 1, e, sizeof e, input_hook_done, h) || (free(h), 0);
}

/* what took the call first is done (st its state, freed): the search again */
static void restart(struct call *c, const struct rq *r, void *st)
{
    struct rq rr = *r;
    if (callback_running(c) && callback_state(c) == st)
        callback_state_set(c, 0);       /* (frees st) */
    else
        free(st);
    retrieve(c, &rr);
}

void nt_user_peek_message(struct call *c)
{
    struct rq r = { arg(c, 0), arg(c, 1), (uint32_t)arg(c, 2), (uint32_t)arg(c, 3), (uint32_t)arg(c, 4), 1 };
    retrieve(c, &r);
}

/* NtUserWaitForInputIdle(process, ms, shared wow): answered at once, idle (0): as Windows for a console program or one
   with no message queue; a GUI program's first wait for input is not tracked (otvdm's WinExec of a 32-bit program
   asks, 0218) */
/* NtUserSetLayeredWindowAttributes(hwnd, colour key, alpha, flags): a layered window's transparency. NOT's
   windows are composed opaque: taken, as a display without composition (wxWidgets' splash and popups ask) */
void nt_user_set_layered_window_attributes(struct call *c)
{
    done_value(c, live_wnd(arg(c, 0)) ? 1 : 0);
}

void nt_user_wait_for_input_idle(struct call *c)
{
    done_value(c, 0);
}

/* NtUserWaitMessage(): till a message is in the thread's queue (sent ones run meanwhile), as GetMessage waits; none
   taken */
void nt_user_wait_message(struct call *c)
{
    struct rq r = { 0, 0, 0, 0, 0, 2 };
    retrieve(c, &r);
}

void nt_user_get_message(struct call *c)
{
    struct rq r = { arg(c, 0), arg(c, 1), (uint32_t)arg(c, 2), (uint32_t)arg(c, 3), 0, 0 };
    retrieve(c, &r);
}

/* the system's metric i */
static int32_t met(int i)
{
    return (int32_t)A32(OFF_SI + W32K_SERVERINFO_aiSysMet + 4 * (uint32_t)i);
}

/* a window's non-client edges (Windows' classic frame): l, t, r, b inward */
static void nc_edges(uint32_t w, int32_t e[4])
{
    uint32_t st = A32(WND(w, style)), ex = A32(WND(w, ExStyle));
    int32_t fx = 0, fy = 0;
    if (st & WS_THICKFRAME) {
        fx = met(32);                   /* SM_CXFRAME */
        fy = met(33);
    } else if ((st & WS_DLGFRAME) || (ex & WS_EX_DLGMODALFRAME)) {
        fx = met(7);                    /* SM_CXDLGFRAME */
        fy = met(8);
    } else if (st & 0x00800000u) {      /* WS_BORDER */
        fx = met(5);
        fy = met(6);
    }
    e[0] = e[2] = fx;
    e[1] = e[3] = fy;
    if ((st & WS_CAPTION) == WS_CAPTION)
        e[1] += (ex & 0x80u /* WS_EX_TOOLWINDOW */) ? met(51) : met(4);    /* SM_CYSMCAPTION, SM_CYCAPTION */
    if (A64(WND(w, IDMenu)) && !(st & WS_CHILD))
        e[1] += bar_height();           /* (SM_CYMENU, or the menu font's) */
    if (ex & 0x200u) {                  /* WS_EX_CLIENTEDGE */
        e[0] += met(45);
        e[2] += met(45);
        e[1] += met(46);
        e[3] += met(46);
    }
    if (st & 0x00200000u)               /* WS_VSCROLL */
        e[2] += met(2);
    if (st & 0x00100000u)               /* WS_HSCROLL */
        e[3] += met(3);
}

static int has_frame(uint32_t w)
{
    int32_t e[4];
    nc_edges(w, e);
    return e[0] || e[1] || e[2] || e[3];
}

/* ---- the frame: Windows' classic one, drawn by win32k (WM_NCPAINT, WM_NCACTIVATE) ---- */

static uint32_t syscolor(int i)         /* COLORREF */
{
    return A32(OFF_SI + W32K_SERVERINFO_argbSystem + 4 * (uint32_t)i);
}

enum { C_ACTIVECAPTION = 2, C_INACTIVECAPTION = 3, C_WINDOWFRAME = 6, C_CAPTIONTEXT = 9, C_ACTIVEBORDER = 10,
       C_INACTIVEBORDER = 11, C_BTNFACE = 15, C_BTNSHADOW = 16, C_GRAYTEXT = 17, C_BTNTEXT = 18,
       C_INACTIVECAPTIONTEXT = 19, C_BTNHIGHLIGHT = 20, C_3DDKSHADOW = 21, C_3DLIGHT = 22,
       C_GRADIENTACTIVECAPTION = 27, C_GRADIENTINACTIVECAPTION = 28 };

/* a one-pixel ring inside r (top and left one colour, bottom and right another), r then inside it */
static void ring(uint32_t w, int32_t r[4], uint32_t tl, uint32_t br)
{
    int32_t t[4] = { r[0], r[1], r[2] - 1, r[1] + 1 }, l[4] = { r[0], r[1], r[0] + 1, r[3] - 1 };
    int32_t b[4] = { r[0], r[3] - 1, r[2], r[3] }, rr[4] = { r[2] - 1, r[1], r[2], r[3] };
    gdi_frame_fill(w, t, tl);
    gdi_frame_fill(w, l, tl);
    gdi_frame_fill(w, b, br);
    gdi_frame_fill(w, rr, br);
    r[0]++, r[1]++, r[2]--, r[3]--;
}

static void lf_face(struct logfont *lf, const char *face, int32_t height, int32_t weight)
{
    memset(lf, 0, sizeof *lf);
    lf->height = height;
    lf->weight = weight;
    for (int i = 0; face[i] && i < 31; i++)
        lf->face[i] = (uint16_t)face[i];
}

/* a caption button (a raised square, Marlett's glyph ch on it) */
static void caption_button(uint32_t w, const int32_t b[4], char ch, int enabled)
{
    int32_t r[4] = { b[0], b[1], b[2], b[3] };
    ring(w, r, syscolor(C_BTNHIGHLIGHT), syscolor(C_3DDKSHADOW));
    ring(w, r, syscolor(C_3DLIGHT), syscolor(C_BTNSHADOW));
    gdi_frame_fill(w, r, syscolor(C_BTNFACE));
    int32_t bw = b[2] - b[0], bh = b[3] - b[1], side = bw < bh ? bw : bh, th = 0;
    static int marlett = -1;
    if (marlett < 0)
        marlett = gdi_has_family("Marlett");
    if (!marlett) {                     /* (no Marlett here: the glyphs drawn as lines, as near as that goes) */
        uint32_t col = syscolor(enabled ? C_BTNTEXT : C_GRAYTEXT);
        int32_t s = side * 9 / 16, x0 = b[0] + (bw - s) / 2, y0 = b[1] + (bh - s) / 2, x1 = x0 + s, y1 = y0 + s;
        if (ch == 'r')                  /* close: a cross */
            for (int32_t i = 0; i < s - 1; i++) {
                int32_t a[4] = { x0 + i, y0 + i, x0 + i + 2, y0 + i + 1 }, d[4] = { x1 - i - 2, y0 + i, x1 - i, y0 + i + 1 };
                gdi_frame_fill(w, a, col);
                gdi_frame_fill(w, d, col);
            }
        else if (ch == '0') {           /* minimize: a bar at the bottom */
            int32_t a[4] = { x0, y1 - 2, x0 + s * 2 / 3, y1 };
            gdi_frame_fill(w, a, col);
        } else {                        /* maximize: a box, its top thick; restore: two of them */
            int n = ch == '2' ? 2 : 1;
            for (int k = 0; k < n; k++) {
                int32_t o = n == 2 ? (k ? 0 : s / 3) : 0, e = n == 2 ? s * 2 / 3 : s;
                int32_t bx0 = x0 + o, by0 = y0 + (n == 2 ? (k ? s / 3 : 0) : 0), bx1 = bx0 + e, by1 = by0 + e;
                int32_t t[4] = { bx0, by0, bx1, by0 + 2 }, l[4] = { bx0, by0, bx0 + 1, by1 }, r[4] = { bx1 - 1, by0, bx1, by1 },
                        bo[4] = { bx0, by1 - 1, bx1, by1 };
                if (k == 1) {           /* (the front one hides the back one's lines) */
                    int32_t in[4] = { bx0 + 1, by0 + 2, bx1 - 1, by1 - 1 };
                    gdi_frame_fill(w, in, syscolor(C_BTNFACE));
                }
                gdi_frame_fill(w, t, col);
                gdi_frame_fill(w, l, col);
                gdi_frame_fill(w, r, col);
                gdi_frame_fill(w, bo, col);
            }
        }
        return;
    }
    struct logfont lf;
    lf_face(&lf, "Marlett", -(side - 4), 400);
    uint16_t g = (uint16_t)ch;
    int32_t tw = gdi_frame_text_width(&lf, &g, 1, &th);
    int32_t x = b[0] + (bw - tw) / 2, y = b[1] + (bh - th) / 2;
    if (!enabled)                       /* (greyed: etched, as Windows) */
        gdi_frame_text(w, b, x + 1, y + 1, &g, 1, &lf, syscolor(C_BTNHIGHLIGHT));
    gdi_frame_text(w, b, x, y, &g, 1, &lf, syscolor(enabled ? C_BTNTEXT : C_GRAYTEXT));
}

/* a window's frame, in window coordinates: inside the border, the caption and its buttons */
#define HTNOWHERE 0
#define HTCLIENT 1
#define HTCAPTION 2
#define HTMINBUTTON 8
#define HTMAXBUTTON 9
#define HTLEFT 10
#define HTBOTTOMRIGHT 17
#define HTRIGHT 11
#define HTTOP 12
#define HTTOPLEFT 13
#define HTTOPRIGHT 14
#define HTBOTTOM 15
#define HTBOTTOMLEFT 16
#define HTBORDER 18
#define HTCLOSE 20
struct ncgeo {
    int32_t win[4], inner[4];           /* the window; inside its border */
    int border;                         /* 0 none, 1 thin, 2 dialog, 3 thick (sizing) */
    int caption;                        /* (cap: valid) */
    int32_t cap[4];                     /* the caption bar (its line below not in it) */
    int nbtn;
    struct { int32_t r[4]; char glyph; int enabled, hit; } btn[3];
    int32_t text_right;
};

static void nc_geometry(uint32_t w, struct ncgeo *g)
{
    uint32_t st = A32(WND(w, style)), ex = A32(WND(w, ExStyle));
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
    memset(g, 0, sizeof *g);
    g->win[2] = rw[2] - rw[0];
    g->win[3] = rw[3] - rw[1];
    memcpy(g->inner, g->win, 16);
    int32_t b = 0;
    if (st & WS_THICKFRAME)
        g->border = 3, b = met(32);
    else if ((st & WS_DLGFRAME) || (ex & WS_EX_DLGMODALFRAME))
        g->border = 2, b = met(7);
    else if (st & WS_BORDER)
        g->border = 1, b = 1;
    g->inner[0] += b, g->inner[1] += b, g->inner[2] -= b, g->inner[3] -= b;
    if ((st & WS_CAPTION) != WS_CAPTION)
        return;
    int tool = (ex & WS_EX_TOOLWINDOW) != 0;
    g->caption = 1;
    memcpy(g->cap, g->inner, 16);
    g->cap[3] = g->inner[1] + (tool ? met(51) : met(4)) - 1;
    g->text_right = g->cap[2] - 2;
    if (!(st & WS_SYSMENU))
        return;
    int32_t bw = (tool ? met(52) : met(30)) - 2, bh = (tool ? met(53) : met(31)) - 4;
    int32_t top = g->cap[1] + (g->cap[3] - g->cap[1] - bh) / 2, right = g->cap[2] - 2;
    int32_t x[3] = { right - bw, right - 2 - 2 * bw, right - 2 - 3 * bw };
    int n = !tool && (st & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) ? 3 : 1;
    const char glyph[3] = { 'r', (st & WS_MAXIMIZE) ? '2' : '1', '0' };
    const int en[3] = { 1, (st & WS_MAXIMIZEBOX) != 0, (st & WS_MINIMIZEBOX) != 0 };
    const int hit[3] = { HTCLOSE, HTMAXBUTTON, HTMINBUTTON };
    for (int i = 0; i < n; i++) {
        int32_t r[4] = { x[i], top, x[i] + bw, top + bh };
        memcpy(g->btn[i].r, r, 16);
        g->btn[i].glyph = glyph[i];
        g->btn[i].enabled = en[i];
        g->btn[i].hit = hit[i];
    }
    g->nbtn = n;
    g->text_right = x[n - 1];
}

static int in_rect(const int32_t r[4], int32_t x, int32_t y)
{
    return x >= r[0] && x < r[2] && y >= r[1] && y < r[3];
}

/* what part of window w a point is (window coordinates): HT* (DefWindowProc's WM_NCHITTEST) */
static int nc_hit(uint32_t w, int32_t x, int32_t y)
{
    struct ncgeo g;
    nc_geometry(w, &g);
    if (!in_rect(g.win, x, y))
        return HTNOWHERE;
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), *rcl = (int32_t *)AREA(WND(w, rcClient));
    int32_t cl[4] = { rcl[0] - rw[0], rcl[1] - rw[1], rcl[2] - rw[0], rcl[3] - rw[1] };
    if (in_rect(cl, x, y))
        return HTCLIENT;
    for (int i = 0; i < g.nbtn; i++)
        if (in_rect(g.btn[i].r, x, y))
            return g.btn[i].hit;
    if (g.caption && in_rect(g.cap, x, y))
        return HTCAPTION;
    int32_t bar[4];
    if (bar_rect(w, bar) && in_rect(bar, x, y))
        return HTMENU;
    int32_t sb[4], arrow;
    if (sb_rect(w, 1, sb, &arrow) && in_rect(sb, x, y))
        return 7;                       /* HTVSCROLL */
    if (sb_rect(w, 0, sb, &arrow) && in_rect(sb, x, y))
        return 6;                       /* HTHSCROLL */
    if (!in_rect(g.inner, x, y)) {      /* the border: thick ones size (corners as far as a caption's height) */
        if (g.border != 3)
            return HTBORDER;
        int32_t k = met(4);
        int l = x < g.inner[0], r = x >= g.inner[2], t = y < g.inner[1], b = y >= g.inner[3];
        if (!l && !r)
            l = x < k, r = x >= g.win[2] - k;
        if (!t && !b)
            t = y < k, b = y >= g.win[3] - k;
        if (t)
            return l ? 13 : r ? 14 : 12;     /* HTTOPLEFT, HTTOPRIGHT, HTTOP */
        if (b)
            return l ? 16 : r ? HTBOTTOMRIGHT : 15;
        return l ? HTLEFT : 11;              /* HTLEFT, HTRIGHT */
    }
    return HTBORDER;
}

/* the whole frame of window w: border, caption (its text, its buttons), the client edge */
static void nc_paint(uint32_t w)
{
    if (!visible(w))
        return;
    uint32_t st = A32(WND(w, style)), ex = A32(WND(w, ExStyle));
    int active = (A32(WND(w, state)) & WNDS_ACTIVEFRAME) != 0;
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), *rcl = (int32_t *)AREA(WND(w, rcClient));
    struct ncgeo g;
    nc_geometry(w, &g);
    int32_t r[4] = { 0, 0, g.win[2], g.win[3] };
    if (g.border >= 2) {
        ring(w, r, syscolor(C_3DLIGHT), syscolor(C_3DDKSHADOW));
        ring(w, r, syscolor(C_BTNHIGHLIGHT), syscolor(C_BTNSHADOW));
        uint32_t fc = syscolor(g.border == 3 ? (active ? C_ACTIVEBORDER : C_INACTIVEBORDER) : C_BTNFACE);
        while (r[0] < g.inner[0])
            ring(w, r, fc, fc);
    } else if (g.border == 1)
        ring(w, r, syscolor(C_WINDOWFRAME), syscolor(C_WINDOWFRAME));
    if (g.caption) {
        int32_t *cap = g.cap, line[4] = { cap[0], cap[3], cap[2], cap[3] + 1 };
        gdi_frame_fill(w, line, syscolor(C_BTNFACE));
        uint32_t a = syscolor(active ? C_ACTIVECAPTION : C_INACTIVECAPTION);
        uint32_t z = syscolor(active ? C_GRADIENTACTIVECAPTION : C_GRADIENTINACTIVECAPTION);
        int32_t cw = cap[2] - cap[0];
        for (int32_t x = 0; x < cw; x++) {  /* (the gradient, left to right) */
            uint32_t c = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                int32_t ca = (int32_t)(a >> sh & 0xFF), cz = (int32_t)(z >> sh & 0xFF);
                c |= (uint32_t)(ca + (cz - ca) * x / (cw > 1 ? cw - 1 : 1)) << sh;
            }
            int32_t col[4] = { cap[0] + x, cap[1], cap[0] + x + 1, cap[3] };
            gdi_frame_fill(w, col, c);
        }
        for (int i = 0; i < g.nbtn; i++)
            caption_button(w, g.btn[i].r, g.btn[i].glyph, g.btn[i].enabled);
        uint32_t nb = A32(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Length) / 2;
        uint64_t buf = A64(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Buffer);
        if (nb && buf) {
            struct logfont lf;
            lf_face(&lf, "Tahoma", dpi_px((ex & WS_EX_TOOLWINDOW) ? -10 : -11), 700);  /* (NONCLIENTMETRICS' caption fonts, ReactOS's) */
            int32_t th = 0;
            gdi_frame_text_width(&lf, (const uint16_t *)AREA(OFF(buf)), (int)nb, &th);
            int32_t clip[4] = { cap[0] + 2, cap[1], g.text_right - 2, cap[3] };
            gdi_frame_text(w, clip, cap[0] + 3, cap[1] + (cap[3] - cap[1] - th) / 2, (const uint16_t *)AREA(OFF(buf)),
                           (int)nb, &lf, syscolor(active ? C_CAPTIONTEXT : C_INACTIVECAPTIONTEXT));
        }
    }
    bar_paint(w);
    scrollbars_paint(w);
    if (ex & WS_EX_CLIENTEDGE) {        /* (sunken, around the client area and its scroll bars) */
        int32_t e[4] = { rcl[0] - rw[0] - 2, rcl[1] - rw[1] - 2, rcl[2] - rw[0] + 2, rcl[3] - rw[1] + 2 };
        if (st & 0x00200000u)
            e[2] += met(2);
        if (st & 0x00100000u)
            e[3] += met(3);
        ring(w, e, syscolor(C_BTNSHADOW), syscolor(C_BTNHIGHLIGHT));
        ring(w, e, syscolor(C_3DDKSHADOW), syscolor(C_3DLIGHT));
    }
    display_flush();
}

/* NtUserMessageCall's FNID_DEFWINDOWPROC: what user32's DefWindowProc hands win32k */
/* ---- positions: SetWindowPos's sequence, minimized and maximized, the move/size loop ---- */

#define SWP_NOSIZE 0x0001u
#define SWP_NOMOVE 0x0002u
#define SWP_NOZORDER 0x0004u
#define SWP_NOREDRAW 0x0008u
#define SWP_NOACTIVATE 0x0010u
#define SWP_FRAMECHANGED 0x0020u
#define SWP_SHOWWINDOW 0x0040u
#define SWP_HIDEWINDOW 0x0080u
#define SWP_NOSENDCHANGING 0x0400u
#define SWP_STATECHANGED 0x8000u
#define WM_WINDOWPOSCHANGING 0x0046
#define WM_WINDOWPOSCHANGED 0x0047
#define WM_GETMINMAXINFO 0x0024
#define WS_EX_TOPMOST 0x00000008u

/* one SetWindowPos (x y: in the parent's client area), its messages sent in the calling thread.
   The state that runs it embeds this first (the callbacks' state: freed when the call ends) */
struct winpos;
typedef void winpos_k(struct call *c, struct winpos *p);
struct winpos {
    uint32_t w;
    uint64_t after;
    int32_t x, y, cx, cy;
    uint32_t flags;
    int step, paint;                    /* paint: WM_PAINT sent at the end (the move/size loop) */
    int32_t client[4];                  /* (WM_NCCALCSIZE's answer, screen coordinates) */
    int calc;
    winpos_k *done;                     /* afterwards (0: the call ends, value its result) */
    uint64_t value;
};

static void winpos_step(struct call *c, struct winpos *p);
static void offset_tree(uint32_t w, int32_t dx, int32_t dy, int depth);

static void winpos_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct winpos *p = state;
    cbwnd_clear(c);
    const uint8_t *buf = len > W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE && !status
                             ? (const uint8_t *)res + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE : 0;
    if (p->step == 1 && buf && len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + 40) {
        /* WM_WINDOWPOSCHANGING: what the procedure (and DefWindowProc's limits) made of it */
        p->after = *(const uint64_t *)(buf + 8);
        p->x = *(const int32_t *)(buf + 16);
        p->y = *(const int32_t *)(buf + 20);
        p->cx = *(const int32_t *)(buf + 24);
        p->cy = *(const int32_t *)(buf + 28);
        p->flags = *(const uint32_t *)(buf + 32);
    } else if (p->step == 2 && buf && len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + 16) {
        memcpy(p->client, buf, 16);     /* WM_NCCALCSIZE: the client rectangle */
        int32_t win[4] = { p->x, p->y, p->x + p->cx, p->y + p->cy };
        client_clamp(p->client, win);
        p->calc = 1;
    }
    winpos_step(c, p);
}

static void winpos_buf(struct winpos *p, uint8_t b[40])
{
    memset(b, 0, 40);
    *(uint64_t *)b = hwnd_of(p->w);
    *(uint64_t *)(b + 8) = p->after;
    memcpy(b + 16, &p->x, 16);          /* x y cx cy */
    *(uint32_t *)(b + 32) = p->flags;
}

/* the window moved in its parent's list of children (Z order: the first on top) */
static void zorder(uint32_t w, uint64_t after)
{
    uint64_t pp = A64(WND(w, spwndParent));
    if (!pp)
        return;
    uint32_t parent = OFF(pp);
    uint32_t ex = A32(WND(w, ExStyle));
    if (after == (uint64_t)-1)
        A32(WND(w, ExStyle)) = ex | WS_EX_TOPMOST;
    else if (after == (uint64_t)-2)
        A32(WND(w, ExStyle)) = ex & ~WS_EX_TOPMOST;
    if ((A32(WND(w, ExStyle)) ^ ex) & WS_EX_TOPMOST && parent == desk_wnd)
        display_above(w, (A32(WND(w, ExStyle)) & WS_EX_TOPMOST) != 0);
    uint32_t a = 0;                     /* (0: first) */
    if (after == 1) {                   /* HWND_BOTTOM: last */
        for (uint64_t ch = A64(WND(parent, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext)))
            if (OFF(ch) != w)
                a = OFF(ch);
    } else if (after > 1 && after < (uint64_t)-2) {
        a = live_wnd(after);
        if (!a || a == w || OFF(A64(WND(a, spwndParent))) != parent)
            return;
    }
    /* out of the list */
    uint64_t next = A64(WND(w, spwndNext)), prev = A64(WND(w, spwndPrev));
    if (prev)
        A64(WND(OFF(prev), spwndNext)) = next;
    else
        A64(WND(parent, spwndChild)) = next;
    if (next)
        A64(WND(OFF(next), spwndPrev)) = prev;
    /* and in again, after a (0: first) */
    uint64_t me = SP(w);
    if (!a) {
        uint64_t first = A64(WND(parent, spwndChild));
        A64(WND(w, spwndPrev)) = 0;
        A64(WND(w, spwndNext)) = first;
        if (first)
            A64(WND(OFF(first), spwndPrev)) = me;
        A64(WND(parent, spwndChild)) = me;
    } else {
        uint64_t an = A64(WND(a, spwndNext));
        A64(WND(w, spwndPrev)) = SP(a);
        A64(WND(w, spwndNext)) = an;
        if (an)
            A64(WND(OFF(an), spwndPrev)) = me;
        A64(WND(a, spwndNext)) = me;
    }
}

static void winpos_apply(struct winpos *p)
{
    uint32_t w = p->w;
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), *rcl = (int32_t *)AREA(WND(w, rcClient));
    int32_t ow[4], oc[4];
    memcpy(ow, rw, 16);
    memcpy(oc, rcl, 16);
    int32_t nw[4];
    nw[0] = p->x, nw[1] = p->y, nw[2] = p->x + p->cx, nw[3] = p->y + p->cy;
    int moved = nw[0] != ow[0] || nw[1] != ow[1], sized = nw[2] - nw[0] != ow[2] - ow[0] || nw[3] - nw[1] != ow[3] - ow[1];
    memcpy(rw, nw, 16);
    if (A32(WND(w, style)) & WS_MINIMIZE)
        rcl[0] = rcl[2] = nw[0], rcl[1] = rcl[3] = nw[1];      /* (minimized: no client area) */
    else if (p->calc)
        memcpy(rcl, p->client, 16);
    else {
        rcl[0] += nw[0] - ow[0], rcl[2] += nw[0] - ow[0];
        rcl[1] += nw[1] - ow[1], rcl[3] += nw[1] - ow[1];
    }
    int32_t dx = rcl[0] - oc[0], dy = rcl[1] - oc[1];
    if (dx || dy)                       /* (the children go with the client area) */
        for (uint64_t ch = A64(WND(w, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext)))
            offset_tree(OFF(ch), dx, dy, 1);
    if (!(p->flags & SWP_NOZORDER))
        zorder(w, p->after);
    int top = top_level(w) == w;
    if ((p->flags & SWP_SHOWWINDOW) && !(A32(WND(w, style)) & WS_VISIBLE))
        show(w, 1);
    else if ((p->flags & SWP_HIDEWINDOW) && (A32(WND(w, style)) & WS_VISIBLE))
        show(w, 0);
    if (top && (moved || sized))
        display_moved(w);
    if (!(p->flags & SWP_NOREDRAW) && visible(w)) {
        if (sized || (!top && moved) || (p->flags & SWP_FRAMECHANGED)) {     /* (a child moved: its old bits not
                                                                                  carried along; drawn again,
                                                                                  its children too: RDW_ALLCHILDREN) */
            invalidate_tree(w, 0);
            frames_dirty(w, 0);
        }
        if (!top && (moved || sized)) {  /* (where it was: its parent's to paint) */
            uint32_t parent = OFF(A64(WND(w, spwndParent)));
            int32_t *pc = (int32_t *)AREA(WND(parent, rcClient));
            int32_t r[4] = { ow[0] - pc[0], ow[1] - pc[1], ow[2] - pc[0], ow[3] - pc[1] };
            invalidate(parent, r, 1);
        }
    }
    if (!(p->flags & SWP_NOACTIVATE) && top && (A32(WND(w, style)) & WS_CAPTION) == WS_CAPTION && visible(w))
        activate(w);
    if (!moved)
        p->flags |= SWP_NOMOVE;
    if (!sized)
        p->flags |= SWP_NOSIZE;
}

static void winpos_step(struct call *c, struct winpos *p)
{
    uint32_t w = p->w;
    if (!live_wnd(hwnd_of(w)) && p->step < 5)
        p->step = 5;                    /* (gone meanwhile) */
    switch (p->step++) {
    case 0: {
        int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
        int32_t px = 0, py = 0;
        uint64_t pp = A64(WND(w, spwndParent));
        if (pp && OFF(pp) != desk_wnd) {
            px = ((int32_t *)AREA(WND(OFF(pp), rcClient)))[0];
            py = ((int32_t *)AREA(WND(OFF(pp), rcClient)))[1];
        }
        if (p->flags & SWP_NOMOVE)
            p->x = rw[0] - px, p->y = rw[1] - py;
        if (p->flags & SWP_NOSIZE)
            p->cx = rw[2] - rw[0], p->cy = rw[3] - rw[1];
        if (!(p->flags & SWP_NOSENDCHANGING)) {
            uint8_t b[40];
            winpos_buf(p, b);
            wnd_call(c, w, WM_WINDOWPOSCHANGING, 0, 0, b, 40, winpos_next, p);
            return;
        }
        winpos_step(c, p);
        return;
    }
    case 1: {                           /* (to screen coordinates; the client area asked for if the size changes) */
        uint64_t pp = A64(WND(w, spwndParent));
        if (pp && OFF(pp) != desk_wnd) {
            p->x += ((int32_t *)AREA(WND(OFF(pp), rcClient)))[0];
            p->y += ((int32_t *)AREA(WND(OFF(pp), rcClient)))[1];
        }
        if (p->cx < 0)
            p->cx = 0;
        if (p->cy < 0)
            p->cy = 0;
        int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
        if (p->cx != rw[2] - rw[0] || p->cy != rw[3] - rw[1] || (p->flags & SWP_FRAMECHANGED)) {
            int32_t r[4] = { p->x, p->y, p->x + p->cx, p->y + p->cy };
            wnd_call(c, w, WM_NCCALCSIZE, 0, 0, r, 16, winpos_next, p);
            return;
        }
        winpos_step(c, p);
        return;
    }
    case 2: {
        winpos_apply(p);
        uint8_t b[40];
        int32_t sx = p->x, sy = p->y;   /* (WM_WINDOWPOSCHANGED: in the parent's coordinates again) */
        uint64_t pp = A64(WND(w, spwndParent));
        if (pp && OFF(pp) != desk_wnd) {
            p->x -= ((int32_t *)AREA(WND(OFF(pp), rcClient)))[0];
            p->y -= ((int32_t *)AREA(WND(OFF(pp), rcClient)))[1];
        }
        winpos_buf(p, b);
        p->x = sx, p->y = sy;
        wnd_call(c, w, WM_WINDOWPOSCHANGED, 0, 0, b, 40, winpos_next, p);
        return;
    }
    case 3:
        if (p->paint && upd_find(w) && visible(w)) {
            wnd_call(c, w, WM_PAINT, 0, 0, 0, -1, winpos_next, p);
            return;
        }
        /* fall through */
    default:
        display_flush();
        if (p->done)
            p->done(c, p);
        else
            callback_finish(c, p->value);
        return;
    }
}

/* SetWindowPos in the calling thread; afterwards done (0: the call returns value) */
static void winpos_run(struct call *c, struct winpos *p)
{
    p->step = 0;
    p->calc = 0;
    winpos_step(c, p);
}

/* NtUserSetWindowPos(hwnd, after, x, y, cx, cy, flags) */
void nt_user_set_window_pos(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    struct winpos *p = w ? calloc(1, sizeof *p) : 0;
    if (!p) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    p->w = w;
    p->after = arg(c, 1);
    p->x = (int32_t)arg(c, 2), p->y = (int32_t)arg(c, 3), p->cx = (int32_t)arg(c, 4), p->cy = (int32_t)arg(c, 5);
    p->flags = (uint32_t)arg(c, 6);
    p->value = 1;
    winpos_run(c, p);
}

/* ---- BeginDeferWindowPos, DeferWindowPos, EndDeferWindowPos: the moves kept, then made one by one ---- */

#define NDWP 64
struct dwp {
    int pid, n, cap;
    struct winpos *e;                   /* (w, after, x, y, cx, cy, flags of each) */
};
static struct dwp *dwps[NDWP];
#define DWP_HANDLE(i) (0x7D0000u + (uint64_t)(i) + 1)

static struct dwp *dwp_get(int pid, uint64_t h)
{
    uint64_t i = h - 0x7D0001u;
    return i < NDWP && dwps[i] && dwps[i]->pid == pid ? dwps[i] : 0;
}

static void dwp_free(struct dwp *d)
{
    for (int i = 0; i < NDWP; i++)
        if (dwps[i] == d)
            dwps[i] = 0;
    free(d->e);
    free(d);
}

/* BeginDeferWindowPos(count) (NtUserCallOneParam): its handle */
static uint64_t dwp_begin(struct call *c, uint64_t count)
{
    if ((int64_t)count < 0) {
        set_last_error(c, 87);
        return 0;
    }
    for (int i = 0; i < NDWP; i++)
        if (!dwps[i]) {
            struct dwp *d = calloc(1, sizeof *d);
            if (!d)
                break;
            d->pid = c->q.pid;
            dwps[i] = d;
            return DWP_HANDLE(i);
        }
    set_last_error(c, 8);               /* ERROR_NOT_ENOUGH_MEMORY */
    return 0;
}

/* NtUserDeferWindowPos(hdwp, hwnd, after, x, y, cx, cy, flags): hdwp (a second one for the same window merged in) */
void nt_user_defer_window_pos(struct call *c)
{
    struct dwp *d = dwp_get(c->q.pid, arg(c, 0));
    uint32_t w = live_wnd(arg(c, 1)), fl = (uint32_t)arg(c, 7);
    if (!d || !w || w == desk_wnd) {
        set_last_error(c, d ? ERROR_INVALID_WINDOW_HANDLE : 6);
        done_value(c, 0);
        return;
    }
    struct winpos *p = 0;
    for (int i = 0; i < d->n; i++)
        if (d->e[i].w == w)
            p = &d->e[i];
    if (!p) {
        if (d->n == d->cap) {
            int cap = d->cap ? d->cap * 2 : 8;
            struct winpos *e = realloc(d->e, (size_t)cap * sizeof *e);
            if (!e) {
                set_last_error(c, 8);
                done_value(c, 0);
                return;
            }
            d->e = e, d->cap = cap;
        }
        p = &d->e[d->n++];
        memset(p, 0, sizeof *p);
        p->w = w;
        p->value = arg(c, 1);           /* (its handle, until it runs: is it still there then) */
        p->flags = fl | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER;
    }
    if (!(fl & SWP_NOMOVE))
        p->x = (int32_t)arg(c, 3), p->y = (int32_t)arg(c, 4), p->flags &= ~SWP_NOMOVE;
    if (!(fl & SWP_NOSIZE))
        p->cx = (int32_t)arg(c, 5), p->cy = (int32_t)arg(c, 6), p->flags &= ~SWP_NOSIZE;
    if (!(fl & SWP_NOZORDER))
        p->after = arg(c, 2), p->flags &= ~SWP_NOZORDER;
    p->flags |= fl & ~(SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
    p->flags &= fl | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_SHOWWINDOW | SWP_HIDEWINDOW | SWP_FRAMECHANGED;
    done_value(c, arg(c, 0));
}

/* ---- NtUserUpdateLayeredWindow(hwnd, hdcDst, pptDst*, psize*, hdcSrc, pptSrc*, crKey, pblend*, flags, prcDirty*):
   a layered window's whole picture (Qt 6 flushes a frameless or translucent window so: Audacity 4's stayed black,
   0234). Moved and sized first when pptDst or psize asks (a SetWindowPos), then hdcSrc's bits at pptSrc copied
   onto the window; composed opaque, as SetLayeredWindowAttributes' ---- */

struct ulw {
    struct winpos p;                    /* (first: winpos's done gets it) */
    uint64_t src;
    int32_t sx, sy;
};

static void ulw_done(struct call *c, struct winpos *p)
{
    struct ulw *u = (struct ulw *)p;
    if (u->src)
        gdi_layered_blit(c, u->p.w, u->src, u->sx, u->sy);
    display_flush();
    if (callback_state(c) != u)         /* (no callback ran for it: it is not the call's state, which frees its own) */
        free(u);
    callback_finish(c, 1);
}

void nt_user_update_layered_window(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int32_t pt[2], sz[2], sp[2] = { 0, 0 };
    int have_pt = arg(c, 2) && !peek(c->q.pid, arg(c, 2), pt, 8), have_sz = arg(c, 3) && !peek(c->q.pid, arg(c, 3), sz, 8);
    if (arg(c, 5))
        peek(c->q.pid, arg(c, 5), sp, 8);
    struct ulw *u = w ? calloc(1, sizeof *u) : 0;
    if (!u) {
        set_last_error(c, w ? 8 /* ERROR_NOT_ENOUGH_MEMORY */ : ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    u->src = arg(c, 4), u->sx = sp[0], u->sy = sp[1];
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
    int move = have_pt && (pt[0] != rw[0] || pt[1] != rw[1]);
    int size = have_sz && sz[0] > 0 && sz[1] > 0 && (sz[0] != rw[2] - rw[0] || sz[1] != rw[3] - rw[1]);
    if (!move && !size) {
        if (u->src)
            gdi_layered_blit(c, w, u->src, u->sx, u->sy);
        display_flush();
        free(u);
        done_value(c, 1);
        return;
    }
    u->p.w = w;
    u->p.x = move ? pt[0] : rw[0], u->p.y = move ? pt[1] : rw[1];
    u->p.cx = size ? sz[0] : rw[2] - rw[0], u->p.cy = size ? sz[1] : rw[3] - rw[1];
    u->p.flags = 0x4 | 0x10 | (move ? 0 : 0x2) | (size ? 0 : 0x1);   /* SWP_NOZORDER | SWP_NOACTIVATE (NOMOVE, NOSIZE) */
    u->p.value = 1;
    u->p.done = ulw_done;
    winpos_run(c, &u->p);
}

struct dwprun {
    struct winpos p;                    /* (first: winpos's done gets it) */
    struct dwp *d;
    int i;
};
/* (struct dwp's e[].value: the window's handle) */

static void dwp_next(struct call *c, struct dwp *d, int i);

static void dwp_ran(struct call *c, struct winpos *p)
{
    struct dwprun *r = (struct dwprun *)p;
    struct dwp *d = r->d;
    int i = r->i + 1;
    if (callback_state(c) != r)         /* (no callback ran for it: it is not the call's state, which frees its own) */
        free(r);
    dwp_next(c, d, i);
}

static void dwp_next(struct call *c, struct dwp *d, int i)
{
    for (; i < d->n && live_wnd(d->e[i].value) != d->e[i].w; i++)
        ;
    struct dwprun *r = i < d->n ? calloc(1, sizeof *r) : 0;
    if (!r) {
        dwp_free(d);
        callback_finish(c, 1);
        return;
    }
    r->p = d->e[i];
    r->p.value = 1;
    r->p.done = dwp_ran;
    r->d = d, r->i = i;
    winpos_run(c, &r->p);
}

/* NtUserEndDeferWindowPosEx(hdwp, async) */
void nt_user_end_defer_window_pos_ex(struct call *c)
{
    struct dwp *d = dwp_get(c->q.pid, arg(c, 0));
    if (!d) {
        set_last_error(c, 6);
        done_value(c, 0);
        return;
    }
    dwp_next(c, d, 0);
}

/* NtUserMoveWindow(hwnd, x, y, cx, cy, repaint) */
void nt_user_move_window(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    struct winpos *p = w ? calloc(1, sizeof *p) : 0;
    if (!p) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    p->w = w;
    p->x = (int32_t)arg(c, 1), p->y = (int32_t)arg(c, 2), p->cx = (int32_t)arg(c, 3), p->cy = (int32_t)arg(c, 4);
    p->flags = SWP_NOZORDER | SWP_NOACTIVATE | (arg(c, 5) ? 0 : SWP_NOREDRAW);
    p->value = 1;
    winpos_run(c, p);
}

/* ---- minimized, maximized, restored (ShowWindow's, WM_SYSCOMMAND's) ---- */

#define NORMALRECT(w) ((int32_t *)AREA(WND(w, InternalPos)))   /* (INTERNALPOS: NormalRect first) */
#define RESTORE_MAX(w) (*(uint32_t *)AREA(WND(w, InternalPos) + 32))   /* (its flags: 1 restore to maximized) */

/* MINMAXINFO's defaults (ptReserved, ptMaxSize, ptMaxPosition, ptMinTrackSize, ptMaxTrackSize) */
static void minmax_default(uint32_t w, int32_t mm[10])
{
    int32_t e[4];
    nc_edges(w, e);
    int32_t bx = 0, by = 0;
    uint32_t st = A32(WND(w, style));
    if (st & WS_THICKFRAME)
        bx = met(32), by = met(33);
    else if (st & WS_DLGFRAME)
        bx = met(7), by = met(8);
    else if (st & WS_BORDER)
        bx = by = 1;
    memset(mm, 0, 40);
    int32_t wa[4];
    work_area(wa);                      /* (the work area, its border outside: Windows' fit to the monitor's) */
    mm[2] = wa[2] - wa[0] + 2 * bx, mm[3] = wa[3] - wa[1] + 2 * by;
    mm[4] = wa[0] - bx, mm[5] = wa[1] - by;
    mm[6] = met(34) > 0 ? met(34) : 112, mm[7] = met(35) > 0 ? met(35) : 27;
    mm[8] = met(59) > 0 ? met(59) : met(0) + 2 * bx + 24, mm[9] = met(60) > 0 ? met(60) : met(1) + 2 * by + 24;
}

/* a state change: its own state (the window, the command, what happens afterwards) embeds the winpos first */
struct wstate {
    struct winpos p;
    int what, step;
    int32_t mm[10];
    uint64_t result_at;                 /* (WM_SYSCOMMAND's: its result written there) */
    int sysc;                           /* from WM_SYSCOMMAND (DefWindowProc's call: it returns 1, its result 0) */
};

static void wstate_step(struct call *c, struct wstate *s);

static void wstate_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct wstate *s = state;
    cbwnd_clear(c);
    if (s->step == 1 && !status && len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + 40)
        memcpy(s->mm, (const uint8_t *)res + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE, 40);
    wstate_step(c, s);
}

static void wstate_done(struct call *c, struct winpos *p)
{
    struct wstate *s = (struct wstate *)p;
    if (s->sysc) {
        uint64_t zero = 0;
        if (s->result_at)
            poke_lr(c->q.pid, s->result_at, &zero);
        callback_finish(c, 1);
    } else
        callback_finish(c, s->p.value);
}

static void wstate_step(struct call *c, struct wstate *s)
{
    uint32_t w = s->p.w;
    uint32_t st = A32(WND(w, style));
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
    switch (s->step++) {
    case 0:
        if (s->what == SW_STATE_MAX || (s->what == SW_STATE_RESTORE && (st & WS_MINIMIZE) && RESTORE_MAX(w))) {
            minmax_default(w, s->mm);
            wnd_call(c, w, WM_GETMINMAXINFO, 0, 0, s->mm, 40, wstate_next, s);
            return;
        }
        /* fall through */
    case 1: {
        if (!(st & (WS_MINIMIZE | WS_MAXIMIZE)))
            memcpy(NORMALRECT(w), rw, 16);      /* (the rectangle to come back to) */
        int max = s->what == SW_STATE_MAX || (s->what == SW_STATE_RESTORE && (st & WS_MINIMIZE) && RESTORE_MAX(w));
        uint32_t ns = st & ~(WS_MINIMIZE | WS_MAXIMIZE);
        struct winpos *p = &s->p;
        p->flags = SWP_NOZORDER | SWP_FRAMECHANGED | SWP_STATECHANGED | (st & WS_VISIBLE ? 0 : SWP_SHOWWINDOW);
        if (s->what == SW_STATE_MIN) {
            RESTORE_MAX(w) = (st & WS_MAXIMIZE) != 0;
            ns |= WS_MINIMIZE;
            p->x = p->y = -32000;       /* (as Windows: out of sight, the host shows it minimized) */
            p->cx = met(57) > 0 ? met(57) : 160;
            p->cy = met(58) > 0 ? met(58) : 24;
            p->flags |= SWP_NOACTIVATE;
        } else if (max) {
            ns |= WS_MAXIMIZE;
            p->x = s->mm[4], p->y = s->mm[5], p->cx = s->mm[2], p->cy = s->mm[3];
        } else {
            int32_t *nr = NORMALRECT(w);
            p->x = nr[0], p->y = nr[1], p->cx = nr[2] - nr[0], p->cy = nr[3] - nr[1];
            if (p->cx <= 0 || p->cy <= 0)
                p->x = rw[0], p->y = rw[1], p->cx = rw[2] - rw[0], p->cy = rw[3] - rw[1];
        }
        A32(WND(w, style)) = ns;
        if (s->what == SW_STATE_MIN)
            activate_other(w);
        display_state(w, (ns & WS_MINIMIZE) ? 1 : (ns & WS_MAXIMIZE) ? 2 : 0);
        p->done = wstate_done;
        winpos_run(c, p);
        return;
    }
    }
}

/* minimize, maximize or restore w in the calling thread; then the call returns value (sysc: as WM_SYSCOMMAND) */
static void wstate_run(struct call *c, uint32_t w, int what, uint64_t value, int sysc, uint64_t result_at)
{
    struct wstate *s = calloc(1, sizeof *s);
    if (!s) {
        done_value(c, 0);
        return;
    }
    s->p.w = w;
    s->p.value = value;
    s->what = what;
    s->sysc = sysc;
    s->result_at = result_at;
    wstate_step(c, s);
}

/* ---- the move/size loop: DefWindowProc's WM_NCLBUTTONDOWN on the caption or a border holds the
   call; the pointer's moves (win_pointer) run SetWindowPos in it, the release ends it ---- */

static struct track {
    struct winpos p;                    /* (first: the callbacks' state) */
    struct call *c;                     /* the held call */
    int hit, busy, up, have, kbd;       /* (kbd: SC_MOVE, SC_SIZE from the system menu: no button held) */
    int32_t sx, sy, r0[4];              /* where the button went down; the window then */
    int32_t px, py;                     /* the pointer now (screen) */
    uint64_t result_at;
} *tracking;

static void track_go(void);
static struct { uint32_t w; int hit, up; int32_t sx, sy, px, py; } drag;   /* a drag's pointer, for the loop */

static void track_ran(struct call *c, struct winpos *p)
{
    struct track *t = (struct track *)p;
    t->c = c;
    t->busy = 0;
    track_go();
}

/* the next step: the window where the pointer says, or the end */
static void track_go(void)
{
    struct track *t = tracking;
    if (!t || t->busy)
        return;
    if (t->have) {
        t->have = 0;
        int32_t dx = t->px - t->sx, dy = t->py - t->sy, r[4];
        memcpy(r, t->r0, 16);
        int h = t->hit;
        if (h == HTCAPTION) {
            r[0] += dx, r[2] += dx, r[1] += dy, r[3] += dy;
        } else {
            if (h == HTLEFT || h == 13 || h == 16) r[0] += dx;
            if (h == 11 || h == 14 || h == HTBOTTOMRIGHT) r[2] += dx;
            if (h == 12 || h == 13 || h == 14) r[1] += dy;
            if (h == 15 || h == 16 || h == HTBOTTOMRIGHT) r[3] += dy;
            if (r[2] - r[0] < 1) r[2] = r[0] + 1;
            if (r[3] - r[1] < 1) r[3] = r[1] + 1;
        }
        struct winpos *p = &t->p;
        p->x = r[0], p->y = r[1], p->cx = r[2] - r[0], p->cy = r[3] - r[1];
        p->flags = SWP_NOZORDER | SWP_NOACTIVATE | (h == HTCAPTION ? SWP_NOSIZE : 0);
        p->paint = h != HTCAPTION;
        p->done = track_ran;
        t->busy = 1;
        winpos_run(t->c, p);
        return;
    }
    if (t->up) {
        tracking = 0;
        uint64_t zero = 0;
        if (t->result_at)
            poke_lr(t->c->q.pid, t->result_at, &zero);
        int had = t->c->v[11] == 0xCA11BAC4ull;     /* (a callback made: t is its state, freed with it) */
        callback_finish(t->c, 1);
        if (!had)
            free(t);
    }
}

/* DefWindowProc's WM_NCLBUTTONDOWN (hit: wParam): the loop, if the button is still down on that part */
static int track_start(struct call *c, uint32_t w, int hit, uint64_t result_at);
static int track_kbd(struct call *c, uint32_t w, int hit, uint64_t result_at);

/* DefWindowProc's WM_WINDOWPOSCHANGING (the size kept within WM_GETMINMAXINFO's) and
   WM_WINDOWPOSCHANGED (WM_MOVE, WM_SIZE), in the procedure's call */
struct posmsg { uint32_t w, msg; uint64_t lp, result_at; uint8_t wpos[40]; int32_t mm[10]; int step, called; };

static void pos_step(struct call *c, struct posmsg *s);

static void pos_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct posmsg *s = state;
    cbwnd_clear(c);
    if (s->msg == WM_WINDOWPOSCHANGING && !status && len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + 40)
        memcpy(s->mm, (const uint8_t *)res + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE, 40);
    pos_step(c, s);
}

static void pos_end(struct call *c, struct posmsg *s)
{
    uint64_t zero = 0;
    if (s->result_at)
        poke_lr(c->q.pid, s->result_at, &zero);
    if (s->called)
        callback_finish(c, 1);          /* (frees s) */
    else {
        free(s);
        done_value(c, 1);
    }
}

static void pos_step(struct call *c, struct posmsg *s)
{
    uint32_t w = s->w, st = A32(WND(w, style)), flags = *(uint32_t *)(s->wpos + 32);
    int32_t *rcl = (int32_t *)AREA(WND(w, rcClient));
    int step = s->step++;
    if (s->msg == WM_WINDOWPOSCHANGING) {
        if (step == 0 && !(flags & SWP_NOSIZE) && ((st & WS_THICKFRAME) || !(st & (WS_POPUP | WS_CHILD)))) {
            minmax_default(w, s->mm);
            s->called = 1;
            wnd_call(c, w, WM_GETMINMAXINFO, 0, 0, s->mm, 40, pos_next, s);
            return;
        }
        if (step == 1) {                /* (cx, cy within the tracking sizes) */
            int32_t *cx = (int32_t *)(s->wpos + 24), *cy = (int32_t *)(s->wpos + 28);
            if (!(st & (WS_MINIMIZE | WS_MAXIMIZE))) {
                if (*cx < s->mm[6]) *cx = s->mm[6];
                if (*cy < s->mm[7]) *cy = s->mm[7];
                if (*cx > s->mm[8]) *cx = s->mm[8];
                if (*cy > s->mm[9]) *cy = s->mm[9];
            }
            poke(c->q.pid, s->lp, s->wpos, 40);
        }
        pos_end(c, s);
        return;
    }
    int32_t px = 0, py = 0;             /* WM_WINDOWPOSCHANGED */
    uint64_t pp = A64(WND(w, spwndParent));
    if (pp && OFF(pp) != desk_wnd) {
        px = ((int32_t *)AREA(WND(OFF(pp), rcClient)))[0];
        py = ((int32_t *)AREA(WND(OFF(pp), rcClient)))[1];
    }
    if (step == 0 && !(flags & SWP_NOMOVE)) {
        s->called = 1;
        wnd_call(c, w, 0x0003 /* WM_MOVE */, 0,
                 (uint64_t)(uint16_t)(rcl[0] - px) | (uint64_t)(uint16_t)(rcl[1] - py) << 16, 0, -1, pos_next, s);
        return;
    }
    if (step <= 1 && !(flags & SWP_NOSIZE)) {
        s->step = 2;
        s->called = 1;
        uint64_t kind = (st & WS_MINIMIZE) ? 1 : (st & WS_MAXIMIZE) ? 2 : 0;   /* SIZE_MINIMIZED, SIZE_MAXIMIZED, SIZE_RESTORED */
        wnd_call(c, w, 0x0005 /* WM_SIZE */, kind,
                 (uint64_t)(uint16_t)(rcl[2] - rcl[0]) | (uint64_t)(uint16_t)(rcl[3] - rcl[1]) << 16, 0, -1, pos_next, s);
        return;
    }
    pos_end(c, s);
}

static void pos_msg(struct call *c, uint32_t w, uint32_t msg, uint64_t lp)
{
    struct posmsg *s = calloc(1, sizeof *s);
    if (!s || !lp || peek(c->q.pid, lp, s->wpos, 40)) {
        free(s);
        done_value(c, 1);
        return;
    }
    s->w = w;
    s->msg = msg;
    s->lp = lp;
    s->result_at = arg(c, 4);
    pos_step(c, s);
}

/* WM_SYSCOMMAND's SC_CLOSE: WM_CLOSE sent (its DefWindowProc: DestroyWindow) */
struct sysclose { uint64_t result_at; };

static void sys_closed(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct sysclose *s = state;
    uint64_t zero = 0;
    cbwnd_clear(c);
    if (s->result_at)
        poke_lr(c->q.pid, s->result_at, &zero);
    callback_finish(c, 1);
}

/* WM_PRINT (DefWindowProc's, as win32k's DefWndPrint): WM_ERASEBKGND, then WM_PRINTCLIENT, with its DC (PRF_NONCLIENT,
   PRF_CHILDREN, PRF_OWNED: not done, as ReactOS's) */
struct defprint { uint64_t result_at, hdc; uint32_t w, flags; };

static void print_done(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct defprint *s = state;
    uint64_t zero = 0;
    cbwnd_clear(c);
    if (s->result_at)
        poke_lr(c->q.pid, s->result_at, &zero);
    if (!callback_running(c))
        free(s);                        /* (no callback ran: s is no callback's) */
    callback_finish(c, 1);
}

static void print_erased(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct defprint *s = state;
    cbwnd_clear(c);
    if ((s->flags & 4 /* PRF_CLIENT */) && wnd_of(hwnd_of(s->w))) {    /* (s goes on: the callback's state still) */
        wnd_call(c, s->w, 0x0318 /* WM_PRINTCLIENT */, s->hdc, s->flags, 0, -1, print_done, s);
        return;
    }
    print_done(c, s, 0, 0, 0);
}

static void def_window_proc(struct call *c, uint32_t w)
{
    uint32_t msg = (uint32_t)arg(c, 1);
    uint64_t wp = arg(c, 2), lp = arg(c, 3), result = 0;
    uint32_t sc = (uint32_t)wp & 0xFFF0;
    if (msg == 0x0112 && (sc == 0xF020 || sc == 0xF030 || sc == 0xF120)) {   /* SC_MINIMIZE, SC_MAXIMIZE, SC_RESTORE */
        if (sc == 0xF120 && !(A32(WND(w, style)) & (WS_MINIMIZE | WS_MAXIMIZE))) {
            done_value(c, 1);
            return;
        }
        wstate_run(c, w, sc == 0xF020 ? SW_STATE_MIN : sc == 0xF030 ? SW_STATE_MAX : SW_STATE_RESTORE, 1, 1, arg(c, 4));
        return;
    }
    if (msg == 0x00A1 && track_start(c, w, (int)wp, arg(c, 4)))  /* WM_NCLBUTTONDOWN: the move/size loop */
        return;
    if ((msg == 0x00A3 && wp == HTCAPTION) && (A32(WND(w, style)) & WS_MAXIMIZEBOX)) {   /* WM_NCLBUTTONDBLCLK */
        int st = (A32(WND(w, style)) & (WS_MINIMIZE | WS_MAXIMIZE)) ? SW_STATE_RESTORE : SW_STATE_MAX;
        wstate_run(c, w, st, 1, 1, arg(c, 4));
        return;
    }
    if (msg == 0x0006 && (wp & 0xFFFF) && !(A32(WND(w, style)) & WS_MINIMIZE)) {   /* WM_ACTIVATE: the focus to it */
        cbt_begin(c, CBT_FOCUS, w, 0, 1, arg(c, 4), 0);
        return;
    }
    if (msg == 0x0020) {                        /* WM_SETCURSOR */
        dwp_setcursor(c, w, wp, lp, arg(c, 4));
        return;
    }
    if (msg == WM_PAINT) {                      /* (BeginPaint and EndPaint's work: the frame, the background) */
        dwp_paint(c, w, arg(c, 4));
        return;
    }
    if (msg == 0x00A1 && wp == HTMENU) {        /* (the menu bar: the menu loop) */
        ml_start_bar(c, w, (int16_t)(lp & 0xFFFF), (int16_t)(lp >> 16 & 0xFFFF), arg(c, 4));
        return;
    }
    if (msg == 0x00A1 && (wp == 6 || wp == 7)) {   /* on a scroll bar: SC_HSCROLL, SC_VSCROLL (user32's loop) */
        struct sysclose *s = calloc(1, sizeof *s);
        if (s) {
            s->result_at = arg(c, 4);
            wnd_call(c, w, 0x0112, (wp == 7 ? 0xF070u : 0xF080u) + wp, lp, 0, -1, sys_closed, s);
            return;
        }
    }
    if (msg == 0x0112 && sc == 0xF100 && lp == ' ' && (A32(WND(w, style)) & WS_SYSMENU)) {   /* Alt+Space */
        ml_start_sys_key(c, w, arg(c, 4));
        return;
    }
    if (msg == 0x0112 && sc == 0xF100) {        /* SC_KEYMENU: Alt and a letter (lParam), the bar's */
        ml_start_key(c, w, (uint32_t)lp, arg(c, 4));
        return;
    }
    if (msg == 0x0112 && (sc == 0xF010 || sc == 0xF000) && track_kbd(c, w, sc == 0xF010 ? HTCAPTION : HTBOTTOMRIGHT, arg(c, 4)))
        return;                         /* SC_MOVE, SC_SIZE: the loop, by keys or the pointer without a button */
    if (msg == 0x0112 && sc == 0xF090) {        /* SC_MOUSEMENU: at the pointer */
        ml_start_sys(c, w, (int16_t)(lp & 0xFFFF), (int16_t)(lp >> 16 & 0xFFFF), 0, arg(c, 4));
        return;
    }
    if (msg == 0x00A4 /* WM_NCRBUTTONDOWN */ && (wp == 2 || wp == 3) && !(A32(WND(w, style)) & WS_CHILD)) {
        struct sysclose *s = calloc(1, sizeof *s);    /* (on the caption: WM_CONTEXTMENU, as win32k's) */
        if (s) {
            s->result_at = arg(c, 4);
            wnd_call(c, w, 0x007B /* WM_CONTEXTMENU */, hwnd_of(w), lp, 0, -1, sys_closed, s);
            return;
        }
    }
    if (msg == 0x007B /* WM_CONTEXTMENU */ && !(A32(WND(w, style)) & WS_CHILD)) {
        int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
        int32_t sx = (int16_t)(lp & 0xFFFF), sy = (int16_t)(lp >> 16 & 0xFFFF);
        int hit = nc_hit(w, sx - rw[0], sy - rw[1]);
        if ((hit == 2 || hit == 3) && (A32(WND(w, style)) & WS_SYSMENU)) {
            ml_start_sys(c, w, sx, sy, 0, arg(c, 4));
            return;
        }
    }
    {   /* Alt pressed and let go alone, or F10: the bar's first item (SC_KEYMENU 0), as ReactOS's DefWindowProc */
        static uint32_t key_w;
        static int key_menu;
        if (msg == 0x0104)
            key_w = w, key_menu = (wp == 0x12 && !(lp >> 30 & 1)) || wp == 0x79 ? 1 : (wp == 0x12 ? key_menu : 0);
        else if (msg == 0x0100 /* WM_KEYDOWN */)
            key_menu = 0;
        else if ((msg == 0x0105 || msg == 0x0101) && (wp == 0x12 || wp == 0x79) && key_menu && key_w == w) {
            key_menu = 0;
            struct sysclose *s = calloc(1, sizeof *s);
            if (s && A64(WND(w, IDMenu)) && !(A32(WND(w, style)) & WS_CHILD)) {
                s->result_at = arg(c, 4);
                wnd_call(c, w, 0x0112, 0xF100 /* SC_KEYMENU */, 0, 0, -1, sys_closed, s);
                return;
            }
            free(s);
        }
    }
    if (msg == 0x0106 /* WM_SYSCHAR */ && (lp >> 29 & 1) && wp && wp != 9 && wp != 27) {   /* (Alt and a key) */
        struct sysclose *s = calloc(1, sizeof *s);
        uint32_t p = OFF(A64(WND(w, spwndParent)));
        if (s) {                        /* (as win32k's: Alt+Space in a child goes up to its parent) */
            s->result_at = arg(c, 4);
            if (wp == ' ' && (A32(WND(w, style)) & WS_CHILD) && p && p != desk_wnd)
                wnd_call(c, p, 0x0106, wp, lp, 0, -1, sys_closed, s);
            else
                wnd_call(c, w, 0x0112, 0xF100 /* SC_KEYMENU */, wp, 0, -1, sys_closed, s);
            return;
        }
    }
    if (msg == WM_WINDOWPOSCHANGING || msg == WM_WINDOWPOSCHANGED) {
        pos_msg(c, w, msg, lp);
        return;
    }
    if (msg == 0x0112 /* WM_SYSCOMMAND */ && (wp & 0xFFF0) == 0xF060 /* SC_CLOSE */) {
        struct sysclose *s = calloc(1, sizeof *s);
        if (s) {
            s->result_at = arg(c, 4);
            wnd_call(c, w, 0x0010 /* WM_CLOSE */, 0, 0, 0, -1, sys_closed, s);
            return;
        }
    } else if (msg == 0x0317 /* WM_PRINT */) {
        if (!((lp & 1 /* PRF_CHECKVISIBLE */) && !visible(w))) {
            struct defprint *s = calloc(1, sizeof *s);
            if (s) {
                s->result_at = arg(c, 4), s->hdc = wp, s->w = w, s->flags = (uint32_t)lp;
                if (lp & 8) {               /* PRF_ERASEBKGND */
                    wnd_call(c, w, 0x0014 /* WM_ERASEBKGND */, wp, 0, 0, -1, print_erased, s);
                    return;
                }
                print_erased(c, s, 0, 0, 0);
                return;
            }
        }
    } else if (msg >= 0x0132 && msg <= 0x0138) {      /* WM_CTLCOLOR*: the system's colours */
        result = gdi_ctlcolor_default(wp, msg);
    } else if (msg == 0x0084 /* WM_NCHITTEST */) {     /* lParam: a screen point */
        int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
        result = (uint64_t)nc_hit(w, (int16_t)(lp & 0xFFFF) - rw[0], (int16_t)(lp >> 16 & 0xFFFF) - rw[1]);
    } else if (msg == 0x0112) {
        if (verbose)
            fprintf(stderr, "not: WM_SYSCOMMAND %#llx: not yet\n", (unsigned long long)(wp & 0xFFF0));
    } else if (msg == 0x00A1 || msg == 0x00A4 || msg == 0x00A3 || msg == 0x00A6 ||    /* WM_NC[LR]BUTTONDOWN, DBLCLK: */
               msg == 0x0201 || msg == 0x0204 || msg == 0x0207 || msg == 0x0203 ||    /* the input layer tracks them; */
               msg == 0x0100 || msg == 0x0101 || msg == 0x0104 || msg == 0x0105 ||    /* keys, mouse, showing, positions, */
               msg == 0x0106 || msg == 0x0018 || msg == 0x0046 || msg == 0x0047 ||    /* the cursor: nothing more here */
               msg == 0x0020 || msg == 0x001F || msg == 0x000F || msg == 0x0015) {
        if (msg == 0x000F) {            /* WM_PAINT reaching win32k (no procedure painted): its frame, validated */
            struct upd *u = upd_find(w);
            if (u && u->frame)
                nc_paint(w);
            validate(w);
        }
    } else if (msg == WM_NCCALCSIZE) {         /* lParam: the window's RECT (or NCCALCSIZE_PARAMS: its first) -> the client's */
        int32_t r[4], e[4];
        if (!lp || peek(c->q.pid, lp, r, 16)) {
            done_value(c, 0);
            return;
        }
        nc_edges(w, e);
        r[0] += e[0];
        r[1] += e[1];
        r[2] -= e[2];
        r[3] -= e[3];
        if (r[2] < r[0])
            r[2] = r[0];
        if (r[3] < r[1])
            r[3] = r[1];
        poke(c->q.pid, lp, r, 16);
        (void)wp;
    } else if (msg == 0x0080 || msg == 0x007F) {   /* WM_SETICON, WM_GETICON: the icons kept as system properties */
        uint16_t big = *(uint16_t *)AREA(OFF_SI + W32K_SERVERINFO_atomIconProp),
                 small = *(uint16_t *)AREA(OFF_SI + W32K_SERVERINFO_atomIconSmProp);
        if (wp > 2 /* ICON_SMALL2 */) {
            set_last_error(c, 87);
        } else {
            uint32_t pb = prop_find_as(w, big, 1), ps = prop_find_as(w, small, 1);
            uint64_t ib = pb ? A64(pb + 16) : 0, is = ps ? A64(ps + 16) : 0;
            result = wp == 1 /* ICON_BIG */ ? ib : is;
            if (msg == 0x0080 && wp != 2) {
                prop_set(w, wp == 1 ? big : small, lp, 1);
                if ((A32(WND(w, style)) & WS_CAPTION) == WS_CAPTION)
                    nc_paint(w);
            }
        }
    } else if (msg == 0x000B) {         /* WM_SETREDRAW: taken; NOT keeps drawing (redraw off is only a saving) */
        result = 0;
    } else if (msg == WM_NCPAINT) {
        nc_paint(w);
    } else if (msg == WM_NCACTIVATE) {  /* (wParam: active; the frame redrawn so; TRUE: go ahead) */
        if (wp)
            A32(WND(w, state)) |= WNDS_ACTIVEFRAME;
        else
            A32(WND(w, state)) &= ~WNDS_ACTIVEFRAME;
        nc_paint(w);
        result = 1;
    } else {
        fprintf(stderr, "not: DefWindowProc (win32k's part): message %#x not implemented\n", msg);
    }
    if (arg(c, 4))
        poke_lr(c->q.pid, arg(c, 4), &result);
    done_value(c, 1);
}

/* ---- messages sent to another thread's window (SendMessage, SendMessageTimeout, SendNotifyMessage):
   queued for that thread and run there, as win32k: through the call it waits in, GetMessage's or its own
   SendMessage's (two threads sending to each other go on), else at its next GetMessage/PeekMessage; the
   sender's call waits for the answer (a notification's does not). Within a process: lParam as it is;
   between processes the pointer-carrying messages are not copied yet ---- */

struct waiter {
    struct call *c;                     /* the call to answer (the SendMessage, or the callback return standing in for it) */
    struct waiter *prev;                /* (the thread's earlier sends, beneath it; asyncs: the next) */
    struct gthr *t;
    int pid, kind, replied, busy, dead; /* kind: the result at ResultInfo (0), a DOSENDMESSAGE's Result (1),
                                           SendMessageCallback's (2: its callback called in t, nobody waits) */
    uint64_t result, result_at;
    uint64_t deadline;                  /* (SendMessageTimeout's: now_ms; 0 none) */
    uint64_t cb, ctx, hwnd;             /* (kind 2: CALL_BACK_INFO, the message) */
    uint32_t msg;
    void (*then)(struct call *c, void *state, uint64_t r);  /* (NOT's own send: this instead of an answer) */
    void *then_state;
};

struct sentmsg {
    struct sentmsg *next;
    uint64_t hwnd, wp, lp;
    uint32_t msg;
    struct waiter *wt;
    uint8_t *lbuf;                      /* (another process's: what lParam points at, copied; the receiver's user32
                                           points lParam at it) */
    int hook1;                          /* (a low-level hook to call instead, its index + 1: code, ext its lParam) */
    uint32_t code;
    uint8_t ext[32];
    struct llev *ll;                    /* (whose answer it is; 0: nobody waits any more) */
    int32_t lsize;
    int out, out_pid;                   /* (copied back after: 1 all of it, 2 WM_GETTEXT's text) */
    uint64_t out_at;
    uint32_t omsg;                      /* (out 3: the message, for its i386 layout) */
};

static void ll_result(struct llev *ev, uint64_t r);
static int hook_live(int i);
static void ll_tick(uint32_t now);
static void hook_call(struct call *c, int i, int code, uint64_t wp, uint64_t lp, int lp_off, const void *extra,
                      uint32_t esize, callback_k *k, void *state);
static void waiter_reply(struct waiter *wt, uint64_t r);

/* a sent message's answer (a hook's: to the input event it asked about) */
static void sm_done(struct sentmsg *sm, uint64_t r)
{
    if (sm->hook1) {
        if (sm->ll)
            ll_result(sm->ll, r);
    } else
        waiter_reply(sm->wt, r);
}

static void sm_free(struct sentmsg *sm)
{
    free(sm->lbuf);
    free(sm);
}

/* a message between processes: what its lParam points at, as win32k copies it (0: a value, or not known: as
   it is, which only a process's own pointers survive). out: copied back after (1 the whole, 2 text) */
static int marshal(struct call *c, struct sentmsg *sm)
{
    uint32_t m = sm->msg;
    uint64_t lp = sm->lp;
    uint32_t size = 0;
    int out = 0;
    if (!lp)
        return 0;
    if (w32k_wow(c->q.pid) && m != 0x004A && m != 0x0046 && m != 0x0047) {
        /* (a 32-bit sender: its structures with pointer-sized fields, i386's, as x64's: DRAWITEM, MEASUREITEM...;
           WINDOWPOS NtUserMessageCall's 32-bit side made x64's already) */
        uint8_t b64[64];
        uint32_t n = w32k32_lparam_in(c->q.pid, m, lp, b64);
        if (n) {
            if (!(sm->lbuf = malloc(n)))
                return -1;
            memcpy(sm->lbuf, b64, n);
            sm->lsize = (int32_t)n;
            if (m == 0x002C)                        /* (MEASUREITEM's answer back, i386's) */
                sm->out = 3, sm->out_pid = c->q.pid, sm->out_at = lp, sm->omsg = m;
            return 0;
        }
    }
    if (w32k_wow(c->q.pid) && m == 0x004A) {        /* (WM_COPYDATA from a 32-bit sender: COPYDATASTRUCT32) */
        uint32_t cd[3];
        if (peek(c->q.pid, lp, cd, 12) || cd[1] > (1u << 20))
            return -1;
        uint8_t *b = malloc(24 + cd[1]);
        if (!b || (cd[1] && peek(c->q.pid, cd[2], b + 24, cd[1]))) {
            free(b);
            return -1;
        }
        uint64_t h[3] = { cd[0], cd[1], cd[2] };
        memcpy(b, h, 24);
        sm->lbuf = b, sm->lsize = (int32_t)(24 + cd[1]);
        return 0;
    }
    switch (m) {
    case 0x000C: case 0x001A: case 0x00C2:          /* WM_SETTEXT, WM_SETTINGCHANGE, EM_REPLACESEL */
    case 0x0143: case 0x014A: case 0x014C: case 0x014D: case 0x0158:   /* CB_ADDSTRING ... CB_FINDSTRINGEXACT */
    case 0x0180: case 0x0181: case 0x018C: case 0x018F: case 0x01A2: { /* LB_ADDSTRING ... LB_FINDSTRINGEXACT */
        uint16_t ch = 1;                            /* (a string: to its NUL) */
        while (size < 65536 && !peek(c->q.pid, lp + size, &ch, 2) && ch)
            size += 2;
        if (ch)
            return -1;
        size += 2;
        break;
    }
    case 0x000D:                                    /* WM_GETTEXT: wParam characters back */
        size = (uint32_t)(sm->wp > 32768 ? 32768 : sm->wp) * 2, out = 2;
        break;
    case 0x004A: {                                  /* WM_COPYDATA: COPYDATASTRUCT, its data after it */
        uint64_t cd[3];
        if (peek(c->q.pid, lp, cd, 24))
            return -1;
        cd[1] = (uint32_t)cd[1];                    /* (cbData a DWORD: its padding left as it is) */
        if (cd[1] > (1u << 20))
            return -1;
        uint8_t *b = malloc(24 + cd[1]);
        if (!b || (cd[1] && peek(c->q.pid, cd[2], b + 24, cd[1]))) {
            free(b);
            return -1;
        }
        memcpy(b, cd, 24);
        sm->lbuf = b, sm->lsize = (int32_t)(24 + cd[1]);
        return 0;
    }
    case 0x0024: size = 40, out = 1; break;         /* WM_GETMINMAXINFO */
    case 0x0046: case 0x0047: size = 40, out = 1; break;    /* WM_WINDOWPOSCHANGING, -CHANGED */
    case 0x007C: case 0x007D: size = 8; break;      /* WM_STYLECHANGING, -CHANGED */
    case 0x0214: case 0x0216: size = 16, out = 1; break;    /* WM_SIZING, WM_MOVING */
    case 0x002B: size = 64; break;                  /* WM_DRAWITEM */
    case 0x002C: size = 32, out = 1; break;         /* WM_MEASUREITEM */
    case 0x002D: size = 32; break;                  /* WM_DELETEITEM */
    case 0x0039: size = 56; break;                  /* WM_COMPAREITEM */
    case 0x00B2: size = 16, out = 1; break;         /* EM_GETRECT */
    case 0x00B3: case 0x00B4: size = 16; break;     /* EM_SETRECT, EM_SETRECTNP */
    default:
        return 0;
    }
    sm->lbuf = calloc(1, size ? size : 1);
    if (!sm->lbuf)
        return -1;
    if (out != 2 && peek(c->q.pid, lp, sm->lbuf, size))
        return -1;
    sm->lsize = (int32_t)size;
    if (out)
        sm->out = out, sm->out_pid = c->q.pid, sm->out_at = lp;
    return 0;
}

struct sentctx { struct sentmsg *sm; struct gthr *t; int mode; struct rq rq; struct waiter *self; };

static void sent_run(struct call *c, struct sentctx *x);

static void async_ran(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    sent_run(c, state);
}

/* a send answered: its sender's call goes on, if it's on top of its thread's sends and not running one itself */
static void waiter_finish(struct waiter *wt)
{
    struct gthr *t = wt->t;
    if (t->waiting == wt)
        t->waiting = wt->prev;
    if (wt->then) {
        wt->then(wt->c, wt->then_state, wt->result);
        free(wt);
        return;
    }
    if (wt->result_at)
        poke_lr(wt->pid, wt->result_at + (wt->kind ? 8 : 0), &wt->result);
    callback_finish(wt->c, 1);
    free(wt);
}

static void waiter_reply(struct waiter *wt, uint64_t r)
{
    if (!wt)
        return;
    if (wt->dead) {
        free(wt->then_state);
        free(wt);
        return;
    }
    wt->result = r;
    if (wt->kind == 2) {                /* (its callback, in the sender's thread, when it takes messages) */
        struct gthr *t = wt->t;
        wt->prev = 0;
        if (!t->asyncs)
            t->asyncs_end = &t->asyncs;
        *t->asyncs_end = wt;
        t->asyncs_end = &wt->prev;
        queue_bits(t);
        sent_deliver(t);
        return;
    }
    wt->replied = 1;
    if (!wt->busy && wt->t->waiting == wt)
        waiter_finish(wt);
}

static struct sentmsg *sent_take(struct gthr *t)
{
    struct sentmsg *sm = t->sent;
    if (sm && !(t->sent = sm->next))
        t->sent_end = &t->sent;
    return sm;
}

/* one ran: answered; the next, or the call's own end (GetMessage/PeekMessage: a WM_NULL taken; a
   SendMessage: waiting on, or answered if its answer came meanwhile) */
static void sent_ran(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct sentctx *x = state;
    uint64_t r = status ? 0 : cb_result(res, len);
    cbwnd_clear(c);
    struct sentmsg *sm = x->sm;
    if (sm->out && !status && sm->wt && !sm->wt->dead && len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + (uint32_t)sm->lsize) {
        const uint8_t *b = (const uint8_t *)res + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE;
        uint32_t n = (uint32_t)sm->lsize;
        if (sm->out == 2)                           /* (the text and its NUL, as much as fits) */
            n = r * 2 + 2 < n ? (uint32_t)r * 2 + 2 : n;
        if (sm->out == 3)                           /* (a 32-bit sender's structure: i386's) */
            w32k32_lparam_out(sm->out_pid, sm->omsg, sm->out_at, b);
        else
            poke(sm->out_pid, sm->out_at, b, n);
    }
    waiter_reply(sm->wt, r);
    sm_free(sm);
    x->sm = 0;
    sent_run(c, x);
}

static void sent_hook_ran(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct sentctx *x = state;
    struct sentmsg *sm = x->sm;
    x->sm = 0;
    sm_done(sm, status ? 0 : hook_result(res, len));
    sm_free(sm);
    sent_run(c, x);
}

static void sent_run(struct call *c, struct sentctx *x)
{
    struct sentmsg *sm;
    while ((sm = sent_take(x->t))) {
        if (sm->hook1) {                /* (a low-level hook asked about an input event) */
            int i = sm->hook1 - 1;
            if (!hook_live(i)) {
                sm_done(sm, 0);
                sm_free(sm);
                continue;
            }
            x->sm = sm;
            if (x->self)
                x->self->busy = 1;
            hook_call(c, i, sm->code, sm->wp, 0, 1, sm->ext, sizeof sm->ext, sent_hook_ran, x);
            return;
        }
        uint32_t w = live_wnd(sm->hwnd);
        if (!w) {                       /* (its window gone: 0) */
            sm_done(sm, 0);
            sm_free(sm);
            continue;
        }
        x->sm = sm;
        if (x->self)
            x->self->busy = 1;
        wnd_call(c, w, sm->msg, sm->wp, sm->lp, sm->lbuf, sm->lbuf ? sm->lsize : -1, sent_ran, x);
        return;
    }
    struct waiter *as = x->t->asyncs;
    if (as) {                           /* SendMessageCallback's callbacks (USER32_CALLBACK_SENDASYNCPROC) */
        x->t->asyncs = as->prev;
        uint64_t a[5] = { as->cb, as->hwnd, as->msg, as->ctx, as->result };
        free(as);
        if (x->self)
            x->self->busy = 1;
        user_callback(c, 1, a, sizeof a, async_ran, x);
        return;
    }
    int in_cb = callback_running(c);    /* (a callback ran: the call is its return now) */
    if (x->mode == 0) {                 /* (GetMessage/PeekMessage: on to what it looks for) */
        restart(c, &x->rq, x);
        return;
    }
    struct waiter *wt = x->self;        /* (a waiting SendMessage's call: waits on, as this call now) */
    wt->busy = 0;
    wt->c = c;
    if (in_cb)
        callback_state_drop(c);         /* (x freed) */
    else
        free(x);
    if (wt->replied && wt->t->waiting == wt)
        waiter_finish(wt);
}

/* a thread with sent messages: run them now if it waits in a call they can use */
static void sent_deliver(struct gthr *t)
{
    struct sentctx *x;
    if (!t->sent && !t->asyncs)
        return;
    if (t->getting) {
        struct call *g = t->getting;
        if (!(x = calloc(1, sizeof *x)))
            return;
        t->getting = 0;
        x->t = t, x->mode = 0, x->rq = t->getting_rq;
        sent_run(g, x);
    } else if (t->waiting && !t->waiting->busy && !t->waiting->replied) {
        if (!(x = calloc(1, sizeof *x)))
            return;
        x->t = t, x->mode = 1, x->self = t->waiting;
        sent_run(t->waiting->c, x);
    }
}

/* GetMessage/PeekMessage: the messages sent to the thread first (1: they run, the call answered after) */
static int sent_first(struct call *c, struct gthr *t, const struct rq *r)
{
    struct sentctx *x = t->sent || t->asyncs ? calloc(1, sizeof *x) : 0;
    if (!x)
        return 0;
    x->t = t, x->mode = 0, x->rq = *r;
    sent_run(c, x);
    return 1;
}

/* a call gone with its thread (not.c's RULSW_GONE): win32k's references to it dropped (0: freed as any) */
int w32k_call_gone(uint64_t tag)
{
    for (int i = 0; i < NGTHR; i++) {
        struct gthr *t = &gthr[i];
        if (!t->pid)
            continue;
        if (t->getting && t->getting->q.tag == tag)
            t->getting = 0;
        for (struct waiter *wt = t->waiting; wt; wt = wt->prev)
            if (wt->c && wt->c->q.tag == tag)
                wt->c = 0, wt->dead = 1;
    }
    return 0;
}

/* a thread's sent messages and sends when its process goes */
static void sent_gone(struct gthr *t)
{
    struct sentmsg *sm;
    while ((sm = sent_take(t))) {
        sm_done(sm, 0);
        sm_free(sm);
    }
    for (struct waiter *wt = t->waiting, *p; wt; wt = p) {
        p = wt->prev;
        wt->dead = 1, wt->c = 0;        /* (freed when answered: their messages are queued elsewhere) */
    }
    t->waiting = 0;
    for (struct waiter *wt = t->asyncs, *p; wt; wt = p) {
        p = wt->prev;
        free(wt);
    }
    t->asyncs = 0;
    for (int i = 0; i < NGTHR; i++)     /* (its SendMessageCallbacks not answered yet: their callbacks dropped) */
        for (struct sentmsg *o = gthr[i].sent; o; o = o->next)
            if (o->wt && o->wt->kind == 2 && o->wt->t == t)
                o->wt->dead = 1;
}

/* a message sent to another thread's window: queued there; the sender waits (not for a notification) */
static void send_other(struct call *c, struct gthr *t, uint32_t w, uint32_t type)
{
    struct gthr *tt = thread_of(w);
    struct sentmsg *sm = tt ? calloc(1, sizeof *sm) : 0;
    struct waiter *wt = sm && type != FNID_SENDNOTIFYMESSAGE && t ? calloc(1, sizeof *wt) : 0;
    if (!sm || (!wt && type != FNID_SENDNOTIFYMESSAGE)) {
        free(sm);
        done_value(c, 0);
        return;
    }
    sm->hwnd = hwnd_of(w), sm->msg = (uint32_t)arg(c, 1), sm->wp = arg(c, 2), sm->lp = arg(c, 3), sm->wt = wt;
    if (tt->pid != c->q.pid && marshal(c, sm) < 0) {    /* (another process's window: lParam's contents copied) */
        free(wt);
        sm_free(sm);
        set_last_error(c, 87);          /* ERROR_INVALID_PARAMETER */
        done_value(c, 0);
        return;
    }
    if (wt && type == FNID_SENDMESSAGECALLBACK) {   /* (CALL_BACK_INFO: CallBack, Context) */
        uint64_t cbi[2] = { 0, 0 };
        if (arg(c, 4))
            peek(c->q.pid, arg(c, 4), cbi, sizeof cbi);
        if (!cbi[0]) {                  /* (no callback: a notification) */
            free(wt);
            wt = sm->wt = 0;
        } else
            wt->kind = 2, wt->t = t, wt->pid = c->q.pid, wt->cb = cbi[0], wt->ctx = cbi[1], wt->hwnd = sm->hwnd, wt->msg = sm->msg;
    }
    if (!tt->sent)
        tt->sent_end = &tt->sent;
    *tt->sent_end = sm;
    tt->sent_end = &sm->next;
    queue_bits(tt);
    if (!wt || wt->kind == 2) {         /* (a notification, a callback's: on at once) */
        done_value(c, 1);
        sent_deliver(tt);
        return;
    }
    wt->c = c, wt->t = t, wt->pid = c->q.pid, wt->result_at = arg(c, 4);
    wt->kind = type == FNID_SENDMESSAGEWTOOPTION;
    uint32_t dsm[2];                    /* (DOSENDMESSAGE: uFlags, uTimeout) */
    if (wt->kind && wt->result_at && !peek(c->q.pid, wt->result_at, dsm, 8) && dsm[1])
        wt->deadline = now_ms() + dsm[1];
    wt->prev = t->waiting;
    t->waiting = wt;
    sent_deliver(tt);
    sent_deliver(t);                    /* (what was sent to the sender meanwhile: run while it waits) */
}

/* NOT's own message to another thread's window (w), the calling thread waiting as in SendMessage (what is sent
   to it meanwhile runs); then(c, state, result) after (state freed by it; by NOT if the call goes). -1: not sent */
static int send_other_then(struct call *c, uint32_t w, uint32_t msg, uint64_t wp, uint64_t lp,
                           void (*then)(struct call *, void *, uint64_t), void *state)
{
    struct gthr *t = gui_thread(c), *tt = thread_of(w);
    struct sentmsg *sm = t && tt && tt != t ? calloc(1, sizeof *sm) : 0;
    struct waiter *wt = sm ? calloc(1, sizeof *wt) : 0;
    if (!wt) {
        free(sm);
        return -1;
    }
    sm->hwnd = hwnd_of(w), sm->msg = msg, sm->wp = wp, sm->lp = lp, sm->wt = wt;
    wt->c = c, wt->t = t, wt->pid = c->q.pid, wt->then = then, wt->then_state = state;
    if (!tt->sent)
        tt->sent_end = &tt->sent;
    *tt->sent_end = sm;
    tt->sent_end = &sm->next;
    queue_bits(tt);
    wt->prev = t->waiting;
    t->waiting = wt;
    sent_deliver(tt);
    sent_deliver(t);
    return 0;
}

/* NtUserMessageCall(hwnd, msg, wParam, lParam, ResultInfo, type, ansi): SendMessage and kin
   that user32 hands win32k. Within the calling thread: the procedure, through the callback */
struct send { uint64_t result_at; uint64_t cb[2], hwnd; uint32_t msg; };

static void send_async_done(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)state, (void)res, (void)len, (void)status;
    callback_finish(c, 1);
}

static void send_done(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct send *s = state;
    uint64_t r = cb_result(res, len);
    cbwnd_clear(c);
    if (s->result_at)
        poke_lr(c->q.pid, s->result_at, &r);
    if (s->cb[0] && !status) {          /* (SendMessageCallback within the thread: its callback at once, as win32k) */
        uint64_t a[5] = { s->cb[0], s->hwnd, s->msg, s->cb[1], r };
        user_callback(c, 1, a, sizeof a, send_async_done, s);
        return;
    }
    callback_finish(c, status ? 0 : 1);
}

static void next_wndproc_hook(struct call *c, int ret);

void nt_user_message_call(struct call *c)
{
    uint32_t type = (uint32_t)arg(c, 5);
    uint32_t w = wnd_of(arg(c, 0));
    struct gthr *t = gui_thread(c);
    int sendish = type == FNID_SENDMESSAGE || type == FNID_SENDMESSAGEWTOOPTION || type == FNID_SENDNOTIFYMESSAGE ||
                  type == FNID_SENDMESSAGECALLBACK;
    if (sendish && w && t && A64(WND(w, head) + W32K_THRDESKHEAD_pti) == SP(t->ti)) {
        struct send *s = calloc(1, sizeof *s);
        if (!s) {
            done_value(c, 0);
            return;
        }
        s->result_at = type == FNID_SENDMESSAGE ? arg(c, 4)
                     : type == FNID_SENDMESSAGEWTOOPTION && arg(c, 4) ? arg(c, 4) + 8 : 0;
        if (type == FNID_SENDMESSAGECALLBACK && arg(c, 4))
            peek(c->q.pid, arg(c, 4), s->cb, sizeof s->cb);
        s->hwnd = hwnd_of(w), s->msg = (uint32_t)arg(c, 1);
        wnd_call(c, w, (uint32_t)arg(c, 1), arg(c, 2), arg(c, 3), 0, -1, send_done, s);
        return;
    }
    if (sendish && w) {                 /* (another thread's window) */
        send_other(c, t, w, type);
        return;
    }
    if (type == FNID_DEFWINDOWPROC && w) {
        def_window_proc(c, w);
        return;
    }
    if (!w && (sendish || type == FNID_DEFWINDOWPROC)) {    /* (no such window: 0, as Windows) */
        uint64_t zero = 0;              /* (win32k writes its result back whatever happened: user32 returns it) */
        if (arg(c, 4))
            poke_lr(c->q.pid, arg(c, 4), &zero);
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, type == FNID_SENDMESSAGE || type == FNID_SENDMESSAGEWTOOPTION);
        return;
    }
    if (type == FNID_CALLWNDPROC || type == FNID_CALLWNDPROCRET) {
        next_wndproc_hook(c, type == FNID_CALLWNDPROCRET);
        return;
    }
    fprintf(stderr, "not: NtUserMessageCall: type %#x (message %#x) not implemented\n", type, (uint32_t)arg(c, 1));
    uint64_t zero = 0;
    if (arg(c, 4))
        poke_lr(c->q.pid, arg(c, 4), &zero);
    done_value(c, 0);
}

/* NtUserDispatchMessage(MSG *): what user32 leaves to win32k (WM_PAINT, server-side procedures): the
   window's procedure, through the callback; its result */
static void dispatched(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)state;
    uint64_t r = status ? 0 : cb_result(res, len);
    cbwnd_clear(c);
    callback_finish(c, r);
}

void nt_user_dispatch_message(struct call *c)
{
    struct { uint64_t hwnd; uint32_t msg, pad; uint64_t wp, lp; } m;
    struct gthr *t = gui_thread(c);
    uint32_t w = 0;
    if (!t || peek(c->q.pid, arg(c, 0), &m, sizeof m) || !(w = wnd_of(m.hwnd)) ||
        A64(WND(w, head) + W32K_THRDESKHEAD_pti) != SP(t->ti)) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    wnd_call(c, w, m.msg, m.wp, m.lp, 0, -1, dispatched, 0);
}

/* NtUserGetThreadState(routine) */
static uint64_t thread_wnd(struct gthr *t, uint32_t w);
static int capture_set;

void nt_user_get_thread_state(struct call *c)
{
    struct gthr *t = gui_thread(c);
    uint32_t r = (uint32_t)arg(c, 0);
    if (!t) {
        done_value(c, 0);
        return;
    }
    switch (r) {
    case 12:                            /* THREADSTATE_FOREGROUNDTHREAD: is the active window this thread's */
        done_value(c, active_wnd && thread_of(active_wnd) == t);
        return;
    case 19:                            /* THREADSTATE_PROGMANWINDOW, TASKMANWINDOW: the desktop's */
        done_value(c, A64(desk_info + W32K_DESKTOPINFO_hProgmanWindow));
        return;
    case 20:
        done_value(c, A64(desk_info + W32K_DESKTOPINFO_hTaskManWindow));
        return;
    case 18:                            /* THREADSTATE_GETTHREADINFO */
        done_value(c, SP(t->ti));
        return;
    case 7:                             /* THREADSTATE_CHANGEBITS */
        done_value(c, *(uint16_t *)AREA(t->cti + W32K_CLIENTTHREADINFO_fsChangeBits));
        return;
    case 11:                            /* THREADSTATE_GETMESSAGETIME */
        done_value(c, now_ms());
        return;
    case 0:                             /* THREADSTATE_FOCUSWINDOW */
        done_value(c, thread_wnd(t, focus_wnd));
        return;
    case W32K_THREADSTATE_GETCURSOR:
        done_value(c, cursor_current());
        return;
    case 1:                             /* ACTIVEWINDOW */
        done_value(c, thread_wnd(t, active_wnd));
        return;
    case 2:                             /* CAPTUREWINDOW (SetCapture's: a button held is not one) */
        done_value(c, capture_set ? thread_wnd(t, capture_wnd) : 0);
        return;
    case 5:                             /* GETINPUTSTATE */
    case 9:                             /* GETMESSAGEEXTRAINFO */
    case 10:                            /* INSENDMESSAGE */
        done_value(c, 0);
        return;
    }
    fprintf(stderr, "not: NtUserGetThreadState: %u not implemented\n", r);
    done_value(c, 0);
}

/* ---- start, end ---- */

uint32_t win_desktop(void)
{
    return desk_wnd;
}

void win_init(void)
{
    heap_init();
    desktop_init();
    /* (the system properties' atoms, as win32k's: the icons DefWindowProc keeps, the help context) */
    *(uint16_t *)AREA(OFF_SI + W32K_SERVERINFO_atomIconSmProp) = atom_find("SysICS", 1);
    *(uint16_t *)AREA(OFF_SI + W32K_SERVERINFO_atomIconProp) = atom_find("SysIC", 1);
    *(uint16_t *)AREA(OFF_SI + W32K_SERVERINFO_atomContextHelpIdProp) = atom_find("SysCH", 1);
}

void win_gone(int pid)
{
    if (!w32k_area)
        return;
    for (int i = 0; i < NDWP; i++)
        if (dwps[i] && dwps[i]->pid == pid)
            dwp_free(dwps[i]);
    ml_gone(pid);
    menu_gone(pid);
    clip_process_gone(pid);
    hooks_process_gone(pid);
    cursor_process_gone(pid);
    accel_process_gone(pid);
    /* its threads' windows (the desktop's children, and theirs: later) */
    for (int i = 0; i < NGTHR; i++) {
        struct gthr *t = &gthr[i];
        if (t->pid != pid)
            continue;
        for (uint32_t e = 0; e < N_HE; e++)
            if (*AREA(HE(e) + W32K_USER_HANDLE_ENTRY_type) == TYPE_WINDOW &&
                A64(HE(e) + W32K_USER_HANDLE_ENTRY_pi) == SP(t->ti))
                wnd_free(OFF(A64(HE(e) + W32K_USER_HANDLE_ENTRY_ptr)));
        while (t->posted) {
            struct qmsg *m = t->posted;
            t->posted = m->next;
            free(m);
        }
        sent_gone(t);
        timers_forget(t, 0);
        hotkeys_drop(t, 0);
        heap_free(t->ti);
        heap_free(t->cti);
        caret_clear(&t->caret);
        if (t->wake_o)
            obj_put(t->wake_o);      /* (our reference; its handle goes with the process's) */
        memset(t, 0, sizeof *t);
    }
    for (int i = 0; i < NCLASS; i++)
        if (classes[i].pid == pid) {
            heap_free(classes[i].off);
            if (classes[i].menu_name)
                heap_free(classes[i].menu_name);
            memset(&classes[i], 0, sizeof classes[i]);
        }
    for (int i = 0; i < 64; i++)
        if (gproc[i].pid == pid) {
            heap_free(gproc[i].ppi);
            gproc[i].pid = 0;
        }
}

/* ---- input: the pointer and the keyboard, from the display helper (nt_display.c) ---- */

#define WM_MOUSEMOVE 0x0200
#define WM_LBUTTONDOWN 0x0201
#define WM_NCMOUSEMOVE 0x00A0
#define WM_NCLBUTTONDOWN 0x00A1
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_SYSCHAR 0x0106
#define WM_SYSCOMMAND 0x0112
#define SC_MINIMIZE 0xF020
#define SC_MAXIMIZE 0xF030
#define SC_CLOSE 0xF060
#define SC_RESTORE 0xF120
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12

/* (focus_wnd, capture_wnd: declared above; capture_wnd SetCapture's, or the window a button went down in) */
static int buttons;                       /* MK_LBUTTON 1, MK_RBUTTON 2, MK_MBUTTON 0x10 */
static uint8_t keys[256];                 /* 0x80 down, 0x01 toggled (GetKeyState's) */
static uint32_t key_char[512];
                                                 /* (last_sx, last_sy: the pointer's last screen point, GetMessagePos; above) */            /* the character a scan code typed last (TranslateMessage's) */
static struct { uint32_t w; int hit; int32_t sx, sy, wx, wy; } press;   /* a button down on a frame */

static void input_forget(uint32_t w)
{
    if (focus_wnd == w)
        focus_wnd = 0;
    if (capture_wnd == w)
        capture_wnd = 0, capture_set = 0;
    if (press.w == w)
        press.w = 0;
}

/* a message posted to a window's thread (input's: as PostMessage) */
static int posting_input;               /* (win_pointer, win_key running: what they post is input) */

static struct qmsg *post(uint32_t w, uint32_t msg, uint64_t wp, uint64_t lp)
{
    struct gthr *t = thread_of(w);
    struct qmsg *m = t ? calloc(1, sizeof *m) : 0;
    if (!m)
        return 0;
    m->input = posting_input;
    m->hwnd = hwnd_of(w);
    m->msg = msg;
    m->wp = wp;
    m->lp = lp;
    m->time = now_ms();
    *t->posted_end = m;
    t->posted_end = &m->next;
    wake(t);
    return m;
}

/* a mouse message aimed by the point (not captured): its WM_NCHITTEST asked when it is taken */
static struct qmsg *post_hit(uint32_t w, uint32_t msg, uint64_t wp, uint64_t lp, int32_t sx, int32_t sy)
{
    struct qmsg *m = post(w, msg, wp, lp);
    if (m)
        m->hittest = m->has_pt = 1, m->sx = sx, m->sy = sy, m->hx = last_hx, m->hy = last_hy;
    return m;
}

static uint32_t live_wnd(uint64_t hwnd)
{
    uint32_t w = hwnd ? wnd_of(hwnd) : 0;
    return w && w != desk_wnd ? w : 0;
}

/* the window at a screen point in w (its children's, the deepest; Z order: the first child on top) */
static uint32_t window_at(uint32_t w, int32_t sx, int32_t sy)
{
    for (int depth = 0; depth < 32; depth++) {
        int32_t *rcl = (int32_t *)AREA(WND(w, rcClient));
        if (!in_rect(rcl, sx, sy))
            return w;
        uint32_t found = 0;
        for (uint64_t ch = A64(WND(w, spwndChild)); ch && !found; ch = A64(WND(OFF(ch), spwndNext))) {
            uint32_t c = OFF(ch);
            if ((A32(WND(c, style)) & WS_VISIBLE) && in_window(c, sx, sy))
                found = c;
        }
        if (!found)
            return w;
        w = found;
    }
    return w;
}

/* a top-level window and all within it moved to (x, y) on the screen */
static void offset_tree(uint32_t w, int32_t dx, int32_t dy, int depth)
{
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), *rcl = (int32_t *)AREA(WND(w, rcClient));
    rw[0] += dx, rw[2] += dx, rw[1] += dy, rw[3] += dy;
    rcl[0] += dx, rcl[2] += dx, rcl[1] += dy, rcl[3] += dy;
    if (depth < 32)
        for (uint64_t ch = A64(WND(w, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext)))
            offset_tree(OFF(ch), dx, dy, depth + 1);
}

/* activated: its frame drawn so, the keyboard's (a click on it, or shown) */
static void activate(uint32_t top)
{
    activate_how(top, 1 /* WA_ACTIVE */);
}

/* activation: the frames at once; the messages in each thread (its NOT_MSG_ACTIVATE: WM_ACTIVATEAPP if the
   process changes, WM_NCACTIVATE, WM_ACTIVATE; DefWindowProc's WM_ACTIVATE sets the focus; the old one's
   focus loses it, WM_KILLFOCUS). top 0: none active (the host's focus went elsewhere) */
static int host_activating;             /* (from the host: not asked of it again) */

static void activate_how(uint32_t top, int how)
{
    uint32_t old = active_wnd;
    if (top == old || (top && !live_wnd(hwnd_of(top))))
        return;
    frame_activate(top);
    uint32_t of = focus_wnd && live_wnd(hwnd_of(focus_wnd)) ? focus_wnd : 0;
    if (of && (!top || top_level(of) != top))
        focus_wnd = 0;
    struct gthr *to = top ? thread_of(top) : 0, *from = old && live_wnd(hwnd_of(old)) ? thread_of(old) : 0;
    uint64_t other_app = !to || !from || to->pid != from->pid;
    if (from)
        post(old, NOT_MSG_ACTIVATE, (uint64_t)(uint32_t)hwnd_of(top) | other_app << 33,
             of && top_level(of) == old ? hwnd_of(of) : 0);
    if (to) {
        post(top, NOT_MSG_ACTIVATE, (uint64_t)(uint32_t)hwnd_of(old) | 1ull << 32 | other_app << 33 | (uint64_t)how << 34, 0);
        if (!host_activating)
            display_activate(top);
    }
}

/* the host's focus: on an NOT window (on 1) or elsewhere (0, from w) */
void win_focus(uint64_t hwnd, int on)
{
    uint32_t w = live_wnd(hwnd);
    if (verbose)
        fprintf(stderr, "not:   the host's focus %s %#llx (active %#llx)\n", on ? "to" : "from", (unsigned long long)hwnd,
                (unsigned long long)(active_wnd ? hwnd_of(active_wnd) : 0));
    if (!w || (!on && active_wnd != w))
        return;
    host_activating = 1;
    activate_how(on ? w : 0, 1);
    host_activating = 0;
}

/* the window active instead of w (hidden, minimized): the next visible, normal top-level one, if any */
static void activate_other(uint32_t w)
{
    if (active_wnd != w)
        return;
    uint32_t n = 0;
    for (uint64_t ch = A64(WND(desk_wnd, spwndChild)); ch && !n; ch = A64(WND(OFF(ch), spwndNext))) {
        uint32_t o = OFF(ch), st = A32(WND(o, style));
        if (o != w && (st & WS_VISIBLE) && !(st & WS_MINIMIZE) && (st & WS_CAPTION) == WS_CAPTION)
            n = o;
    }
    activate_how(n, 1);
}

struct actseq {
    uint32_t w;
    uint64_t hwnd, other, oldfocus;
    struct rq rq;
    int active, other_app, how, step, called;
};

static void act_step(struct call *c, struct actseq *a);

static void act_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    cbwnd_clear(c);
    act_step(c, state);
}

static void act_step(struct call *c, struct actseq *a)
{
    for (;;) {
        uint32_t w = live_wnd(a->hwnd);
        int step = w ? a->step++ : 9;
        switch (step) {
        case 0:
            if (a->active && a->other_app) {
                a->called = 1, wnd_call(c, w, 0x001C /* WM_ACTIVATEAPP */, 1, 0, 0, -1, act_next, a);
                return;
            }
            break;
        case 1:
            a->called = 1, wnd_call(c, w, 0x0086 /* WM_NCACTIVATE */, (uint64_t)a->active, 0, 0, -1, act_next, a);
            return;
        case 2: {
            uint64_t wp = (uint64_t)(a->active ? a->how : 0) | ((A32(WND(w, style)) & WS_MINIMIZE) ? 1u << 16 : 0);
            a->called = 1, wnd_call(c, w, 0x0006 /* WM_ACTIVATE */, wp, a->other, 0, -1, act_next, a);
            return;
        }
        case 3:
            if (!a->active && a->other_app) {
                a->called = 1, wnd_call(c, w, 0x001C /* WM_ACTIVATEAPP */, 0, 0, 0, -1, act_next, a);
                return;
            }
            break;
        case 4: {
            uint32_t f = a->oldfocus ? live_wnd(a->oldfocus) : 0;
            if (!a->active && f && f != focus_wnd && thread_of(f) == gui_thread(c)) {
                a->called = 1, wnd_call(c, f, 0x0008 /* WM_KILLFOCUS */, focus_wnd ? hwnd_of(focus_wnd) : 0, 0, 0, -1, act_next, a);
                return;
            }
            break;
        }
        default: {
            restart(c, &a->rq, a);
            return;
        }
        }
    }
}

/* NOT_MSG_ACTIVATE taken by GetMessage/PeekMessage: its sequence in the thread (1: begun) */
static int act_run(struct call *c, struct qmsg *m, const struct rq *r)
{
    struct actseq *a = calloc(1, sizeof *a);
    uint32_t mw = live_wnd(m->hwnd);
    int act = (m->wp >> 32) & 1;
    if (!a || !mw || act != (active_wnd == mw)) {
        /* (gone; or stale: another activation came after it, the window active again or not any more. Its
           WM_ACTIVATE now would undo the later one (DefWindowProc's SetFocus), and that one's this: two
           windows activating each other for ever, as two host focus changes queued close together did) */
        free(a);
        free(m);
        return 0;
    }
    a->hwnd = m->hwnd;
    a->other = (uint32_t)m->wp;
    a->active = (m->wp >> 32) & 1;
    a->other_app = (m->wp >> 33) & 1;
    a->how = (int)((m->wp >> 34) & 3);
    a->oldfocus = m->lp;
    a->rq = *r;
    free(m);
    act_step(c, a);
    return 1;
}

static int mk_state(void)
{
    return buttons | ((keys[VK_SHIFT] & 0x80) ? 4 : 0) | ((keys[VK_CONTROL] & 0x80) ? 8 : 0);
}

/* ---- menus: the classic presentation (the menu bar in the frame, popups as NOT's own popup windows)
   and the menu loop. The model is nt_menu.c's; this only shows it and runs it ---- */

enum { C_MENU = 4, C_MENUTEXT = 7, C_HIGHLIGHT = 13, C_HIGHLIGHTTEXT = 14 };

static void menu_font(struct logfont *lf, int bold)
{
    lf_face(lf, "Tahoma", dpi_px(-11), bold ? 700 : 400);   /* (NONCLIENTMETRICS' menu font; NOT's UI face draws it) */
}

static int32_t menu_text_height(void)
{
    static int32_t h, at;
    if (!h || at != host_dpi) {
        struct logfont lf;
        at = host_dpi;
        uint16_t x = 'X';
        menu_font(&lf, 0);
        gdi_frame_text_width(&lf, &x, 1, &h);
        if (h <= 0)
            h = 13;
    }
    return h;
}

static int32_t bar_height(void)
{
    int32_t h = menu_text_height() + 4;
    return h > met(15) ? h : met(15);
}

/* an item's label: '&' taken out (its next character underlined: *ul), the part after a tab apart (acc) */
static int item_label(uint32_t it, uint16_t *out, int max, int *ul, uint16_t *acc, int *nacc)
{
    const uint16_t *s;
    int n = menu_text(it, &s), o = 0, a = 0, tab = 0;
    *ul = -1;
    for (int i = 0; s && i < n; i++) {
        uint16_t ch = s[i];
        if (ch == '\t' && !tab) {
            tab = 1;
            continue;
        }
        if (ch == '&' && i + 1 < n) {
            if (s[i + 1] != '&' && !tab)
                *ul = o;
            ch = s[++i];
            if (ch != '&' && tab) {
                if (a < 63)
                    acc[a++] = ch;
                continue;
            }
        }
        if (tab) {
            if (a < 63)
                acc[a++] = ch;
        } else if (o < max)
            out[o++] = ch;
    }
    *nacc = a;
    return o;
}

static int item_selectable(uint32_t it)
{
    return it && !(A32(it + W32K_ITEM_fType) & MFT_SEPARATOR);
}

static int item_enabled(uint32_t it)
{
    return item_selectable(it) && !(A32(it + W32K_ITEM_fState) & MFS_GRAYED);
}

#define IT32(it, f) A32((it) + W32K_ITEM_##f)

/* owner-drawn items (MFT_OWNERDRAW: WM_MEASUREITEM's size kept in ulX, ulWidth) and item bitmaps (hbmp:
   MIIM_BITMAP's hbmpItem beside the text, or MFT_BITMAP's the item itself): a bitmap, one of the
   HBMMENU_* glyphs, or HBMMENU_CALLBACK's (measured and drawn by the owner, as an owner-drawn item;
   its size in cxBmp, cyBmp) */
#define MFT_OWNERDRAW 0x100u
#define HBMMENU_CALLBACK ((uint64_t)-1)
#define OD_CX(it) IT32(it, ulX)
#define OD_CY(it) IT32(it, ulWidth)
enum { BMP_NONE, BMP_BITMAP, BMP_GLYPH, BMP_CALLBACK };

static int item_owner_drawn(uint32_t it)
{
    return item_selectable(it) && (IT32(it, fType) & MFT_OWNERDRAW);
}

/* the owner's part of an item: 1 owner-drawn, 2 its bitmap HBMMENU_CALLBACK's, 0 neither */
static int item_owner_part(uint32_t it)
{
    if (item_owner_drawn(it))
        return 1;
    return item_selectable(it) && A64(it + W32K_ITEM_hbmp) == HBMMENU_CALLBACK ? 2 : 0;
}

/* HBMMENU_*'s Marlett glyph (0: none drawn: HBMMENU_SYSTEM's, the window's icon) */
static uint16_t hbmmenu_glyph(uint64_t h)
{
    switch (h) {
    case 2: case 9: return '2';         /* MBAR_RESTORE, POPUP_RESTORE */
    case 3: case 7: case 11: return '0';    /* MBAR_MINIMIZE(_D), POPUP_MINIMIZE */
    case 5: case 6: case 8: return 'r';     /* MBAR_CLOSE(_D), POPUP_CLOSE */
    case 10: return '1';                /* POPUP_MAXIMIZE */
    default: return 0;
    }
}

/* an item's bitmap: what it is, its size */
static int item_bmp(uint32_t it, int32_t *cx, int32_t *cy)
{
    uint64_t h = item_selectable(it) ? A64(it + W32K_ITEM_hbmp) : 0;
    *cx = *cy = 0;
    if (!h)
        return BMP_NONE;
    if (h == HBMMENU_CALLBACK) {
        *cx = (int32_t)IT32(it, cxBmp), *cy = (int32_t)IT32(it, cyBmp);
        return BMP_CALLBACK;
    }
    if (h <= 11) {
        *cx = *cy = menu_text_height() + 2;
        return BMP_GLYPH;
    }
    return gdi_bitmap_size(h, cx, cy) ? BMP_BITMAP : BMP_NONE;
}

/* an item's bitmap drawn (its top left at x, y; a callback's is the owner's) */
static void item_bmp_draw(uint32_t w, const int32_t clip[4], uint32_t it, int32_t x, int32_t y, uint32_t col)
{
    int32_t cx, cy;
    int k = item_bmp(it, &cx, &cy);
    uint64_t h = A64(it + W32K_ITEM_hbmp);
    if (k == BMP_BITMAP)
        gdi_frame_bitmap(w, clip, x, y, h, col);
    else if (k == BMP_GLYPH && hbmmenu_glyph(h)) {
        struct logfont mf;
        uint16_t g = hbmmenu_glyph(h);
        int32_t gh = 0;
        lf_face(&mf, "Marlett", -(cy - 2), 400);
        int32_t gw = gdi_frame_text_width(&mf, &g, 1, &gh);
        gdi_frame_text(w, clip, x + (cx - gw) / 2, y + (cy - gh) / 2, &g, 1, &mf,
                       h == 6 || h == 7 ? syscolor(C_BTNSHADOW) : col);     /* (_D: disabled) */
    }
}

/* the bar's place in the window (window coordinates); 0: none */
static int bar_rect(uint32_t w, int32_t r[4])
{
    uint32_t st = A32(WND(w, style)), ex = A32(WND(w, ExStyle));
    if ((st & WS_CHILD) || !menu_of(A64(WND(w, IDMenu))))
        return 0;
    int32_t e[4] = { 0, 0, 0, 0 };
    if (st & WS_THICKFRAME)
        e[0] = met(32), e[1] = met(33);
    else if ((st & WS_DLGFRAME) || (ex & WS_EX_DLGMODALFRAME))
        e[0] = met(7), e[1] = met(8);
    else if (st & WS_BORDER)
        e[0] = met(5), e[1] = met(6);
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
    int32_t top = e[1] + ((st & WS_CAPTION) == WS_CAPTION ? ((ex & WS_EX_TOOLWINDOW) ? met(51) : met(4)) : 0);
    r[0] = e[0], r[1] = top, r[2] = rw[2] - rw[0] - e[0], r[3] = top + bar_height();
    return 1;
}

/* the bar's items laid out in a row (their ITEM rectangles: window coordinates) */
static void bar_layout(uint32_t w)
{
    int32_t b[4];
    uint32_t m = menu_of(A64(WND(w, IDMenu)));
    if (!bar_rect(w, b) || !m)
        return;
    struct logfont lf;
    menu_font(&lf, 0);
    int32_t x = b[0];
    for (int i = 0; i < menu_count(m); i++) {
        uint32_t it = menu_item(m, i);
        uint16_t t[256], acc[64];
        int ul, na, n = item_label(it, t, 256, &ul, acc, &na);
        int32_t th = 0, tw = gdi_frame_text_width(&lf, t, n, &th), bw, bh;
        int bk = item_bmp(it, &bw, &bh);
        if (bk && (IT32(it, fType) & MFT_BITMAP))
            tw = bw;                    /* (the bitmap is the item) */
        else if (bk)
            tw += bw + (n ? 4 : 0);
        int32_t cw = item_selectable(it) ? tw + 12 : 6;
        IT32(it, xItem) = (uint32_t)x, IT32(it, yItem) = (uint32_t)b[1];
        IT32(it, cxItem) = (uint32_t)cw, IT32(it, cyItem) = (uint32_t)(b[3] - b[1]);
        x += cw;
    }
    A32(m + W32K_MENU_cxMenu) = (uint32_t)(b[2] - b[0]);
    A32(m + W32K_MENU_cyMenu) = (uint32_t)(b[3] - b[1]);
}

/* text with its mnemonic underlined; grayed: embossed, as the classic look */
static void label_draw(uint32_t w, const int32_t clip[4], int32_t x, int32_t y, const uint16_t *t, int n, int ul,
                       const struct logfont *lf, uint32_t color, int grayed)
{
    for (int pass = grayed ? 0 : 1; pass < 2; pass++) {
        int32_t dx = pass ? 0 : 1;
        uint32_t col = grayed ? syscolor(pass ? C_BTNSHADOW : C_BTNHIGHLIGHT) : color;
        gdi_frame_text(w, clip, x + dx, y + dx, t, n, lf, col);
        if (ul >= 0 && ul < n) {
            int32_t th = 0, x0 = gdi_frame_text_width(lf, t, ul, &th), x1 = gdi_frame_text_width(lf, t, ul + 1, &th);
            int32_t line[4] = { x + dx + x0, y + dx + th - 2, x + dx + x1, y + dx + th - 1 };
            gdi_frame_fill(w, line, col);
        }
    }
}

static struct mloop *ml;
static int ml_bar_sel(uint32_t w);

static void bar_paint(uint32_t w)
{
    int32_t b[4];
    uint32_t m = menu_of(A64(WND(w, IDMenu)));
    if (!bar_rect(w, b) || !m)
        return;
    bar_layout(w);
    gdi_frame_fill(w, b, syscolor(C_MENU));
    struct logfont lf;
    menu_font(&lf, 0);
    int sel = ml_bar_sel(w);
    for (int i = 0; i < menu_count(m); i++) {
        uint32_t it = menu_item(m, i);
        if (!item_selectable(it))
            continue;
        int32_t r[4] = { (int32_t)IT32(it, xItem), (int32_t)IT32(it, yItem), 0, 0 };
        r[2] = r[0] + (int32_t)IT32(it, cxItem), r[3] = r[1] + (int32_t)IT32(it, cyItem);
        if (r[0] >= b[2])
            break;
        uint16_t t[256], acc[64];
        int ul, na, n = item_label(it, t, 256, &ul, acc, &na);
        int on = i == sel || (IT32(it, fState) & MFS_HILITE);
        if (on) {                       /* (pushed in, as the classic bar while its popup is open) */
            int32_t e[4] = { r[0], r[1] + 1, r[2], r[3] - 1 };
            ring(w, e, syscolor(C_BTNSHADOW), syscolor(C_BTNHIGHLIGHT));
        }
        int32_t th = 0, bw, bh, tx = r[0] + 6 + on;
        gdi_frame_text_width(&lf, t, n, &th);
        if (item_bmp(it, &bw, &bh)) {
            item_bmp_draw(w, r, it, tx, r[1] + (r[3] - r[1] - bh) / 2 + on, syscolor(C_MENUTEXT));
            if (IT32(it, fType) & MFT_BITMAP)
                continue;
            tx += bw + 4;
        }
        label_draw(w, r, tx, r[1] + (r[3] - r[1] - th) / 2 + on, t, n, ul, &lf, syscolor(C_MENUTEXT),
                   (IT32(it, fState) & MFS_GRAYED) != 0);
    }
}

/* a popup's items laid out in a column (ITEM rectangles: the popup's coordinates); its size */
#define POPUP_EDGE 3
static void popup_layout(uint32_t m, int32_t *pw, int32_t *ph)
{
    struct logfont lf;
    menu_font(&lf, 0);
    int32_t ih = menu_text_height() + 6, y = POPUP_EDGE, lw = 0, aw = 0, ow = 0, col = 20;
    for (int i = 0; i < menu_count(m); i++) {     /* (the check column: as wide as the widest item bitmap) */
        int32_t bw, bh;
        uint32_t it = menu_item(m, i);
        if (item_bmp(it, &bw, &bh) && !(IT32(it, fType) & MFT_BITMAP) && bw + 4 > col)
            col = bw + 4;
    }
    for (int i = 0; i < menu_count(m); i++) {
        uint32_t it = menu_item(m, i);
        uint16_t t[256], acc[64];
        int ul, na, n = item_label(it, t, 256, &ul, acc, &na);
        int32_t th = 0, tw = gdi_frame_text_width(&lf, t, n, &th), at = na ? gdi_frame_text_width(&lf, acc, na, &th) : 0;
        int32_t bw, bh, h = item_selectable(it) ? ih : 8;
        int bk = item_bmp(it, &bw, &bh);
        if (item_owner_drawn(it)) {     /* (as the owner measured it, beside the check column) */
            tw = 0;
            if ((int32_t)OD_CX(it) > ow)
                ow = (int32_t)OD_CX(it);
            h = OD_CY(it) ? (int32_t)OD_CY(it) : ih;
        } else if (bk && (IT32(it, fType) & MFT_BITMAP)) {
            tw = bw;                    /* (the bitmap is the item) */
            if (bh + 4 > h)
                h = bh + 4;
        } else if (bk && bh + 4 > h)
            h = bh + 4;
        if (tw > lw)
            lw = tw;
        if (at > aw)
            aw = at;
        IT32(it, xItem) = POPUP_EDGE, IT32(it, yItem) = (uint32_t)y, IT32(it, cyItem) = (uint32_t)h;
        y += h;
    }
    int32_t cw = col + lw + (aw ? 20 + aw : 0) + 20;
    if (col + ow > cw)
        cw = col + ow;
    for (int i = 0; i < menu_count(m); i++) {
        uint32_t it = menu_item(m, i);
        IT32(it, cxItem) = (uint32_t)cw;
        IT32(it, dxTab) = (uint32_t)(col + lw + 20);
    }
    A32(m + W32K_MENU_cxTextAlign) = (uint32_t)col;
    A32(m + W32K_MENU_cxMenu) = (uint32_t)(cw + 2 * POPUP_EDGE);
    A32(m + W32K_MENU_cyMenu) = (uint32_t)(y + POPUP_EDGE);
    *pw = cw + 2 * POPUP_EDGE;
    *ph = y + POPUP_EDGE;
}

static void popup_paint(uint32_t p, uint32_t m, int sel)
{
    int32_t pw = 0, ph = 0;
    popup_layout(m, &pw, &ph);
    int32_t r[4] = { 0, 0, pw, ph };
    ring(p, r, syscolor(C_3DLIGHT), syscolor(C_3DDKSHADOW));
    ring(p, r, syscolor(C_BTNHIGHLIGHT), syscolor(C_BTNSHADOW));
    gdi_frame_fill(p, r, syscolor(C_MENU));
    struct logfont lf, mf;
    menu_font(&lf, 0);
    lf_face(&mf, "Marlett", -(menu_text_height() - 1), 400);
    for (int i = 0; i < menu_count(m); i++) {
        uint32_t it = menu_item(m, i);
        int32_t ir[4] = { (int32_t)IT32(it, xItem), (int32_t)IT32(it, yItem), 0, 0 };
        ir[2] = ir[0] + (int32_t)IT32(it, cxItem), ir[3] = ir[1] + (int32_t)IT32(it, cyItem);
        if (!item_selectable(it)) {     /* (a separator: a groove) */
            int32_t a[4] = { ir[0] + 1, ir[1] + 3, ir[2] - 1, ir[1] + 4 }, b2[4] = { ir[0] + 1, ir[1] + 4, ir[2] - 1, ir[1] + 5 };
            gdi_frame_fill(p, a, syscolor(C_BTNSHADOW));
            gdi_frame_fill(p, b2, syscolor(C_BTNHIGHLIGHT));
            continue;
        }
        uint32_t fs = IT32(it, fState);
        int on = i == sel, grayed = (fs & MFS_GRAYED) != 0;
        if (item_owner_drawn(it))       /* (the owner's: WM_DRAWITEM, ml_go's) */
            continue;
        if (on)
            gdi_frame_fill(p, ir, syscolor(C_HIGHLIGHT));
        uint32_t col = syscolor(on ? C_HIGHLIGHTTEXT : C_MENUTEXT);
        int32_t bcol = (int32_t)A32(m + W32K_MENU_cxTextAlign), bw, bh;
        if (bcol < 20)
            bcol = 20;
        if (item_bmp(it, &bw, &bh)) {   /* (MFT_BITMAP's: the item; else in the check column, unless checked) */
            int whole = (IT32(it, fType) & MFT_BITMAP) != 0;
            if (whole || !(fs & MFS_CHECKED))
                item_bmp_draw(p, ir, it, ir[0] + (whole ? bcol : (bcol - bw) / 2), ir[1] + (ir[3] - ir[1] - bh) / 2, col);
            if (whole)
                continue;
        }
        uint16_t t[256], acc[64];
        int ul, na, n = item_label(it, t, 256, &ul, acc, &na);
        int32_t th = 0;
        gdi_frame_text_width(&lf, t, n, &th);
        int32_t ty = ir[1] + (ir[3] - ir[1] - th) / 2;
        struct logfont bf = lf;
        if (fs & MFS_DEFAULT)
            bf.weight = 700;
        label_draw(p, ir, ir[0] + bcol, ty, t, n, ul, &bf, col, grayed && !on);
        if (na)
            label_draw(p, ir, ir[0] + (int32_t)IT32(it, dxTab), ty, acc, na, -1, &lf, col, grayed && !on);
        int32_t mh = 0;
        if (fs & MFS_CHECKED) {         /* (Marlett: a check, or a bullet for radio items) */
            uint16_t g = (IT32(it, fType) & MFT_RADIOCHECK) ? 'h' : 'a';
            int32_t gw = gdi_frame_text_width(&mf, &g, 1, &mh);
            gdi_frame_text(p, ir, ir[0] + (bcol - gw) / 2, ir[1] + (ir[3] - ir[1] - mh) / 2, &g, 1, &mf, col);
        }
        if (menu_sub(it)) {
            uint16_t g = '8';
            int32_t gw = gdi_frame_text_width(&mf, &g, 1, &mh);
            gdi_frame_text(p, ir, ir[2] - 4 - gw, ir[1] + (ir[3] - ir[1] - mh) / 2, &g, 1, &mf, col);
        }
    }
    display_flush();
}

/* a popup's window: NOT's own (no procedure; never sent a message), "#32768" as Windows' */
static uint32_t popup_make(uint32_t owner, int32_t x, int32_t y, int32_t cx, int32_t cy)
{
    uint32_t w = heap_alloc(W32K_WND_SIZE);
    uint64_t pti = A64(WND(owner, head) + W32K_THRDESKHEAD_pti);
    uint64_t h = w ? handle_make(TYPE_WINDOW, w, pti) : 0;
    if (!h) {
        heap_free(w);
        return 0;
    }
    int32_t sw = met(0), sh = met(1);   /* (on the screen) */
    if (x + cx > sw)
        x = sw - cx;
    if (y + cy > sh)
        y = sh - cy;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    int32_t r[4] = { x, y, x + cx, y + cy };
    A64(WND(w, head) + W32K_THRDESKHEAD_h) = h;
    A64(WND(w, head) + W32K_THRDESKHEAD_pti) = pti;
    A64(WND(w, head) + W32K_THRDESKHEAD_rpdesk) = SP(desk_info);
    A64(WND(w, head) + W32K_THRDESKHEAD_pSelf) = SP(w);
    A32(WND(w, state2)) = WNDS2_WIN31COMPAT | WNDS2_WIN40COMPAT;
    A32(WND(w, ExStyle)) = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    A32(WND(w, style)) = WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS;
    A64(WND(w, spwndParent)) = SP(desk_wnd);
    A64(WND(w, spwndOwner)) = SP(owner);
    memcpy(AREA(WND(w, rcWindow)), r, 16);
    memcpy(AREA(WND(w, rcClient)), r, 16);
    A64(WND(w, pcls)) = A64(WND(desk_wnd, pcls));
    A64(WND(w, spwndLastActive)) = SP(w);
    props_init(w);
    static const uint16_t name[] = { '#', '3', '2', '7', '6', '8' };
    wnd_set_text(w, name, 6);
    uint64_t first = A64(WND(desk_wnd, spwndChild));
    A64(WND(w, spwndNext)) = first;
    if (first)
        A64(WND(OFF(first), spwndPrev)) = SP(w);
    A64(WND(desk_wnd, spwndChild)) = SP(w);
    display_shown(w, 1);
    return w;
}

static void popup_free(uint32_t p)
{
    if (!p)
        return;
    display_gone(p);
    wnd_free(p);
}

/* ---- the menu loop: modal, in the call that started it (DefWindowProc's on the bar, TrackPopupMenuEx);
   the pointer and the keys go to it meanwhile. WM_INITMENU, WM_INITMENUPOPUP sent in that call; the
   choice posted (WM_COMMAND) or returned (TPM_RETURNCMD) ---- */

#define ML_DEPTH 8
#define ML_EVENTS 32
#define TPM_RIGHTALIGN 0x8u
#define TPM_BOTTOMALIGN 0x20u
#define TPM_NONOTIFY 0x80u
#define TPM_RETURNCMD 0x100u
enum { EV_PTR, EV_KEY };
struct mlev { int type, kind, button; int32_t sx, sy; uint32_t vk, ch; };
struct mloop {
    struct call *c;                     /* the held call (after a callback: its return's) */
    uint32_t owner;                     /* its WM_INITMENU*, WM_COMMAND */
    int bar, flags, n, busy, started, ending, chosen, called, from_dwp, open_pending, kbd, sys;    /* (sys: the system menu's: WM_SYSCOMMAND) */
    uint32_t result;
    uint64_t result_at;
    struct { uint32_t m, p; int sel; int32_t x, y; } lv[ML_DEPTH];     /* level 0: the bar (p 0), or the popup tracked */
    struct mlev ev[ML_EVENTS];
    int nev, paints;                    /* (paints: WM_PAINTs sent since the last event, at most a few) */
    int entered, ms_pending, ms_lvl, ms_k, ms_mouse, exit_sel, exit_loop;    /* WM_ENTERMENULOOP sent; a WM_MENUSELECT to send
                                           (the newest selection); at the end: the closing WM_MENUSELECT, WM_EXITMENULOOP */
    int meas_k;                         /* (a popup about to open: its next item to measure, WM_MEASUREITEM) */
    uint32_t meas_it;
    int od_k[ML_DEPTH];                 /* (each level painted: its next owner's part to draw, WM_DRAWITEM; 0 none) */
    uint64_t od_hdc;
    int idle;                           /* (WM_ENTERIDLE sent since the last event) */
};

static int ml_bar_sel(uint32_t w)
{
    return ml && ml->bar && ml->owner == w ? ml->lv[0].sel : -1;
}

static void ml_go(void);

static void ml_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct mloop *l = state;
    cbwnd_clear(c);
    l->c = c;
    l->busy = 0;
    ml_go();
}

/* the screen rectangle of level i (the bar's: the window's bar) */
static int ml_level_rect(int i, int32_t r[4])
{
    if (i == 0 && ml->bar) {
        int32_t b[4], *rw = (int32_t *)AREA(WND(ml->owner, rcWindow));
        if (!bar_rect(ml->owner, b))
            return 0;
        r[0] = rw[0] + b[0], r[1] = rw[1] + b[1], r[2] = rw[0] + b[2], r[3] = rw[1] + b[3];
        return 1;
    }
    if (!ml->lv[i].p)
        return 0;
    memcpy(r, AREA(WND(ml->lv[i].p, rcWindow)), 16);
    return 1;
}

/* the item of level i at a screen point; -1: none */
static int ml_item_at(int i, int32_t sx, int32_t sy)
{
    int32_t r[4];
    if (!ml_level_rect(i, r) || !in_rect(r, sx, sy))
        return -1;
    int32_t ox = r[0], oy = r[1];
    if (i == 0 && ml->bar) {            /* (bar items: window coordinates) */
        int32_t *rw = (int32_t *)AREA(WND(ml->owner, rcWindow));
        ox = rw[0], oy = rw[1];
    }
    uint32_t m = ml->lv[i].m;
    for (int k = 0; k < menu_count(m); k++) {
        uint32_t it = menu_item(m, k);
        int32_t ir[4] = { ox + (int32_t)IT32(it, xItem), oy + (int32_t)IT32(it, yItem), 0, 0 };
        ir[2] = ir[0] + (int32_t)IT32(it, cxItem), ir[3] = ir[1] + (int32_t)IT32(it, cyItem);
        if (in_rect(ir, sx, sy))
            return k;
    }
    return -1;
}

static void ml_redraw(int i)
{
    if (i == 0 && ml->bar)
        nc_paint(ml->owner);
    else if (ml->lv[i].p) {
        popup_paint(ml->lv[i].p, ml->lv[i].m, ml->lv[i].sel);
        ml->od_k[i] = 1;                /* (its owner-drawn parts: ml_go's) */
    }
}

/* levels from i on closed */
static void ml_close_from(int i)
{
    if (i < 1 && ml->bar)
        i = 1;
    while (ml->n > i) {
        ml->n--;
        popup_free(ml->lv[ml->n].p);
        ml->lv[ml->n].p = 0;
    }
    display_flush();
}

/* level i's selection; its popup (level i + 1) opened if it has one (and open) */
static void ml_select(int i, int k, int open)
{
    ml_close_from(i + 1);
    if (k >= 0 && k != ml->lv[i].sel)
        ml->ms_pending = 1, ml->ms_lvl = i, ml->ms_k = k, ml->ms_mouse = !ml->kbd;  /* (WM_MENUSELECT: ml_go's) */
    ml->lv[i].sel = k;
    ml_redraw(i);
    uint32_t it = k >= 0 ? menu_item(ml->lv[i].m, k) : 0;
    if (open && it && menu_sub(it) && item_enabled(it) && i + 1 < ML_DEPTH)
        ml->open_pending = 1;           /* (ml_go opens it: WM_INITMENUPOPUP first) */
}

static void ml_choose(uint32_t it)
{
    ml->result = IT32(it, wID);
    ml->chosen = 1;
    ml->ending = 1;
}

/* the next (dir 1) or previous selectable item of level i from its selection */
static void ml_step(int i, int dir, int open)
{
    uint32_t m = ml->lv[i].m;
    int n = menu_count(m), k = ml->lv[i].sel;
    for (int t = 0; t < n; t++) {
        k = k < 0 ? (dir > 0 ? 0 : n - 1) : (k + dir + n) % n;
        if (item_selectable(menu_item(m, k))) {
            ml_select(i, k, open);
            return;
        }
    }
}

static void ml_pointer(int kind, int button, int32_t sx, int32_t sy)
{
    ml->kbd = 0;
    int lvl = -1, k = -1;
    for (int i = ml->n - 1; i >= 0 && lvl < 0; i--) {
        int32_t r[4];
        if (ml_level_rect(i, r) && in_rect(r, sx, sy))
            lvl = i, k = ml_item_at(i, sx, sy);
    }
    if (lvl < 0) {
        if (kind == BK_PTR_DOWN)        /* (elsewhere: the menus closed, nothing chosen) */
            ml->ending = 1;
        return;
    }
    uint32_t it = k >= 0 ? menu_item(ml->lv[lvl].m, k) : 0;
    int barlvl = lvl == 0 && ml->bar;
    if (kind == BK_PTR_MOVE) {
        if (barlvl) {                   /* (along the bar, a popup open: the other's) */
            if (ml->n > 1 && k >= 0 && k != ml->lv[0].sel && item_selectable(it))
                ml_select(0, k, 1);
        } else if (k != ml->lv[lvl].sel)
            ml_select(lvl, item_selectable(it) ? k : -1, 1);
        return;
    }
    if (kind == BK_PTR_DOWN) {
        if (barlvl) {
            if (k >= 0 && k == ml->lv[0].sel && ml->n > 1)
                ml->ending = 1;         /* (the open one again: closed) */
            else if (k >= 0 && item_selectable(it))
                ml_select(0, k, 1);
        }
        return;
    }
    (void)button;
    if (it && item_enabled(it) && !menu_sub(it) && (!barlvl || ml->n == 1))
        ml_choose(it);                  /* (released on an item: chosen) */
}

static void ml_key(uint32_t vk, uint32_t ch)
{
    ml->kbd = 1;
    int d = ml->n - 1;                  /* (the deepest level) */
    uint32_t m = ml->lv[d].m;
    int barlvl = d == 0 && ml->bar;
    uint32_t it = menu_item(m, ml->lv[d].sel);
    switch (vk) {
    case 0x1B:                          /* VK_ESCAPE */
        if (d > 0 && !(d == 0 && ml->bar))
            ml_close_from(d), ml_redraw(d - 1);
        else
            ml->ending = 1;
        return;
    case 0x26: case 0x28:               /* VK_UP, VK_DOWN */
        if (barlvl) {
            if (it && menu_sub(it))
                ml_select(0, ml->lv[0].sel, 1);
        } else
            ml_step(d, vk == 0x28 ? 1 : -1, 0);
        return;
    case 0x27:                          /* VK_RIGHT: into a popup, or the bar's next */
        if (!barlvl && it && menu_sub(it) && item_enabled(it)) {
            ml_select(d, ml->lv[d].sel, 1);
            return;
        }
        if (ml->bar)
            ml_step(0, 1, ml->n > 1);
        return;
    case 0x25:                          /* VK_LEFT */
        if (d > 1 || (d == 1 && !ml->bar))
            ml_close_from(d), ml_redraw(d - 1);
        else if (ml->bar)
            ml_step(0, -1, ml->n > 1);
        return;
    case 0x0D:                          /* VK_RETURN */
        if (it && item_enabled(it)) {
            if (menu_sub(it))
                ml_select(d, ml->lv[d].sel, 1);
            else
                ml_choose(it);
        }
        return;
    }
    if (!ch)
        return;
    for (int k = 0; k < menu_count(m); k++) {   /* (a mnemonic) */
        uint32_t ik = menu_item(m, k);
        uint16_t t[256], acc[64];
        int ul, na;
        item_label(ik, t, 256, &ul, acc, &na);
        if (ul >= 0 && item_enabled(ik) && (t[ul] | 0x20) == (ch | 0x20)) {
            if (menu_sub(ik))
                ml_select(d, k, 1);
            else
                ml_choose(ik);
            return;
        }
    }
}

/* the popup of level i (its menu in lv[i].m) shown: under the bar's item, beside its parent's, or where tracked */
static void ml_show(int i)
{
    int32_t pw, ph, x = ml->lv[i].x, y = ml->lv[i].y;
    popup_layout(ml->lv[i].m, &pw, &ph);
    if (i > 0) {
        uint32_t pit = menu_item(ml->lv[i - 1].m, ml->lv[i - 1].sel);
        if (i == 1 && ml->bar) {
            int32_t *rw = (int32_t *)AREA(WND(ml->owner, rcWindow));
            x = rw[0] + (int32_t)IT32(pit, xItem);
            y = rw[1] + (int32_t)IT32(pit, yItem) + (int32_t)IT32(pit, cyItem);
        } else {
            int32_t *pr = (int32_t *)AREA(WND(ml->lv[i - 1].p, rcWindow));
            x = pr[2] - POPUP_EDGE;
            y = pr[1] + (int32_t)IT32(pit, yItem) - POPUP_EDGE;
        }
    } else {
        if (ml->flags & TPM_RIGHTALIGN)
            x -= pw;
        if (ml->flags & TPM_BOTTOMALIGN)
            y -= ph;
    }
    ml->lv[i].sel = -1;
    ml->lv[i].p = popup_make(ml->owner, x, y, pw, ph);
    if (ml->lv[i].p) {
        ml->n = i + 1;
        popup_paint(ml->lv[i].p, ml->lv[i].m, -1);
        ml->od_k[i] = 1;
    }
}

static void ml_finish(void)
{
    struct mloop *l = ml;
    ml_close_from(0);
    if (l->bar)
        l->lv[0].sel = -1;
    ml = 0;
    if (l->bar)
        nc_paint(l->owner);
    display_flush();
    uint64_t value;
    if (l->from_dwp) {
        if (l->chosen && l->sys)        /* (the system menu's: WM_SYSCOMMAND, where the pointer is) */
            post(l->owner, 0x0112, l->result & 0xFFF0, (uint64_t)(uint16_t)last_sx | (uint64_t)(uint16_t)last_sy << 16);
        else if (l->chosen)
            post(l->owner, 0x0111 /* WM_COMMAND */, l->result & 0xFFFF, 0);
        uint64_t zero = 0;
        if (l->result_at)
            poke_lr(l->c->q.pid, l->result_at, &zero);
        value = 1;
    } else if (l->flags & TPM_RETURNCMD)
        value = l->chosen ? l->result : 0;
    else {
        if (l->chosen)
            post(l->owner, 0x0111, l->result & 0xFFFF, 0);
        value = l->chosen;
    }
    if (l->c->v[11] == 0xCA11BAC4ull)   /* (a callback made: l is its state, freed with it) */
        callback_finish(l->c, value);
    else {
        struct call *c = l->c;
        free(l);
        done_value(c, value);
    }
}

/* WM_MEASUREITEM's answer: the item's size */
static void ml_measured(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct mloop *l = state;
    if (!status && len >= W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE + 32 && l->meas_it) {
        const uint32_t *mis = (const uint32_t *)((const uint8_t *)res + W32K_WINDOWPROC_CALLBACK_ARGUMENTS_SIZE);
        uint32_t cx = mis[3] > 4096 ? 4096 : mis[3], cy = mis[4] > 4096 ? 4096 : mis[4];   /* (itemWidth, itemHeight) */
        if (item_owner_drawn(l->meas_it))
            OD_CX(l->meas_it) = cx, OD_CY(l->meas_it) = cy;
        else
            IT32(l->meas_it, cxBmp) = cx, IT32(l->meas_it, cyBmp) = cy;
    }
    ml_next(c, state, res, len, status);
}

/* WM_DRAWITEM's done: its DC gone, what it drew shown */
static void ml_drawn(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct mloop *l = state;
    gdi_batch_flush(c);
    if (l->od_hdc)
        gdi_dc_free(c, l->od_hdc);
    l->od_hdc = 0;
    display_flush();
    ml_next(c, state, res, len, status);
}

/* the next owner's part of level i to draw, WM_DRAWITEM (ODT_MENU, a DC on the popup); 0: none left */
static int ml_draw_owners(int i, int notify)
{
    uint32_t m = ml->lv[i].m, p = ml->lv[i].p;
    for (int k = ml->od_k[i] - 1; p && notify && k < menu_count(m); k++) {
        uint32_t it = menu_item(m, k);
        int part = item_owner_part(it);
        if (!part)
            continue;
        ml->od_k[i] = k + 2;
        int32_t r[4] = { (int32_t)IT32(it, xItem), (int32_t)IT32(it, yItem), 0, 0 };
        r[2] = r[0] + (int32_t)IT32(it, cxItem), r[3] = r[1] + (int32_t)IT32(it, cyItem);
        if (part == 2) {                /* (HBMMENU_CALLBACK's: its bitmap's place) */
            int32_t bw, bh, col = (int32_t)A32(m + W32K_MENU_cxTextAlign);
            item_bmp(it, &bw, &bh);
            if (col < 20)
                col = 20;
            if (IT32(it, fType) & MFT_BITMAP)
                r[0] += col;
            else
                r[0] += (col - bw) / 2;
            r[1] += (r[3] - r[1] - bh) / 2, r[2] = r[0] + bw, r[3] = r[1] + bh;
        }
        uint64_t hdc = gdi_dc_make(ml->c, p, 1);
        if (!hdc)
            return 0;
        uint32_t fs = IT32(it, fState);
        uint32_t st = (k == ml->lv[i].sel ? 0x1u : 0) | (fs & 0x1u ? 0x2u : 0) | (fs & 0x2u ? 0x4u : 0) |
                      (fs & MFS_CHECKED ? 0x8u : 0) | (fs & MFS_DEFAULT ? 0x20u : 0);  /* ODS_SELECTED GRAYED DISABLED CHECKED DEFAULT */
        uint8_t dis[64] = { 0 };        /* DRAWITEMSTRUCT */
        uint32_t h32[5] = { 1 /* ODT_MENU */, 0, IT32(it, wID), 1 /* ODA_DRAWENTIRE */, st };
        uint64_t hm = menu_handle(m), di = A64(it + W32K_ITEM_dwItemData);
        memcpy(dis, h32, sizeof h32);
        memcpy(dis + 24, &hm, 8);
        memcpy(dis + 32, &hdc, 8);
        memcpy(dis + 40, r, 16);
        memcpy(dis + 56, &di, 8);
        ml->od_hdc = hdc;
        ml->busy = 1;
        wnd_call(ml->c, ml->owner, 0x002B /* WM_DRAWITEM */, 0, 0, dis, 64, ml_drawn, ml);
        return 1;
    }
    ml->od_k[i] = 0;
    return 0;
}

static void ml_go(void)
{
    while (ml && !ml->busy) {
        int alive = live_wnd(hwnd_of(ml->owner)) != 0, notify = alive && !(ml->flags & TPM_NONOTIFY);
        if (!alive)
            ml->ending = 1;
        if (!ml->entered) {             /* WM_ENTERMENULOOP first (wParam: TrackPopupMenu's), as Windows' */
            ml->entered = 1;
            if (notify) {
                ml->busy = 1;
                wnd_call(ml->c, ml->owner, 0x0211, !ml->from_dwp, 0, 0, -1, ml_next, ml);
                return;
            }
            continue;
        }
        if (ml->ending && notify && !ml->exit_sel) {    /* the end: WM_MENUSELECT (0xFFFF, none), WM_EXITMENULOOP */
            ml->exit_sel = 1;
            ml->busy = 1;
            wnd_call(ml->c, ml->owner, 0x011F, 0xFFFF0000u, 0, 0, -1, ml_next, ml);
            return;
        }
        if (ml->ending && notify && !ml->exit_loop) {
            ml->exit_loop = 1;
            ml->busy = 1;
            wnd_call(ml->c, ml->owner, 0x0212, !ml->from_dwp, 0, 0, -1, ml_next, ml);
            return;
        }
        if (ml->ms_pending && !ml->ending && ml->started) {     /* WM_MENUSELECT: the item (a popup's: its place),
                                                                  its state's flags, the menu */
            ml->ms_pending = 0;
            uint32_t m = ml->lv[ml->ms_lvl].m, it = menu_item(m, ml->ms_k);
            if (notify && it) {
                uint32_t f = (IT32(it, fState) & (0x3u | 0x8u | 0x1000u)) | 0x80u /* MF_HILITE */ |
                             (IT32(it, fType) & (0x4u /* MF_BITMAP */ | 0x100u /* MF_OWNERDRAW */)) |
                             (menu_sub(it) ? 0x10u /* MF_POPUP */ : 0) | (ml->sys ? 0x2000u /* MF_SYSMENU */ : 0) |
                             (ml->ms_mouse ? 0x8000u /* MF_MOUSESELECT */ : 0);
                uint32_t id = menu_sub(it) ? (uint32_t)ml->ms_k : IT32(it, wID) & 0xFFFF;
                ml->busy = 1;
                wnd_call(ml->c, ml->owner, 0x011F, (uint64_t)(id | f << 16), menu_handle(m), 0, -1, ml_next, ml);
                return;
            }
            continue;
        }
        if (!ml->started) {             /* WM_INITMENU (not for TPM_NONOTIFY) */
            ml->started = 1;
            if (!(ml->flags & TPM_NONOTIFY)) {
                ml->busy = 1;
                wnd_call(ml->c, ml->owner, 0x0116 /* WM_INITMENU */, menu_handle(ml->lv[0].m), 0, 0, -1, ml_next, ml);
                return;
            }
            continue;
        }
        if (ml->ending) {
            ml_finish();
            return;
        }
        if (ml->open_pending == 1) {    /* WM_INITMENUPOPUP, then the popup shown */
            int i = ml->n;
            uint32_t m;
            int pos = 0;
            if (i == 0)
                m = ml->lv[0].m;
            else {
                uint32_t it = menu_item(ml->lv[i - 1].m, ml->lv[i - 1].sel);
                m = it ? menu_sub(it) : 0;
                pos = ml->lv[i - 1].sel;
            }
            if (!m || i >= ML_DEPTH) {
                ml->open_pending = 0;
                continue;
            }
            ml->lv[i].m = m;
            ml->open_pending = 2;
            if (!(ml->flags & TPM_NONOTIFY)) {
                ml->busy = 1;
                wnd_call(ml->c, ml->owner, 0x0117 /* WM_INITMENUPOPUP */, menu_handle(m), (uint64_t)pos | (ml->sys && !i ? 1u << 16 : 0), 0, -1,
                         ml_next, ml);
                return;
            }
            continue;
        }
        if (ml->open_pending == 2) {    /* (its owner's parts measured first: WM_MEASUREITEM, ODT_MENU) */
            uint32_t m = ml->lv[ml->n].m;
            int k = ml->meas_k;
            while (k < menu_count(m) && !item_owner_part(menu_item(m, k)))
                k++;
            if (k < menu_count(m) && alive) {
                uint32_t it = menu_item(m, k);
                ml->meas_k = k + 1;
                ml->meas_it = it;
                uint32_t mis[8] = { 1 /* ODT_MENU */, 0, IT32(it, wID), 0, (uint32_t)(menu_text_height() + 6), 0, 0, 0 };
                uint64_t di = A64(it + W32K_ITEM_dwItemData);
                memcpy(mis + 6, &di, 8);
                ml->busy = 1;
                wnd_call(ml->c, ml->owner, 0x002C /* WM_MEASUREITEM */, 0, 0, mis, 32, ml_measured, ml);
                return;
            }
            ml->meas_k = 0, ml->meas_it = 0;
            ml->open_pending = 0;
            ml_show(ml->n);
            if (ml->kbd && ml->n)       /* (opened by a key: its first item selected) */
                ml_step(ml->n - 1, 1, 0);
            ml->kbd = 0;
            continue;
        }
        int drawing = 0;
        for (int i = 0; i < ml->n && !drawing; i++)
            if (ml->od_k[i])
                drawing = ml_draw_owners(i, alive);
        if (drawing)
            return;
        struct gthr *t = thread_of(ml->owner);
        uint32_t pw = t && ml->paints < 16 ? paint_window(t, 0) : 0;
        if (pw) {                       /* (the owner's thread's windows painted meanwhile, as Windows' loop does) */
            ml->paints++;
            ml->busy = 1;
            wnd_call(ml->c, pw, WM_PAINT, 0, 0, 0, -1, ml_next, ml);
            return;
        }
        if (!ml->nev && !ml->idle && notify) {     /* WM_ENTERIDLE (MSGF_MENU, the newest popup) once it waits */
            ml->idle = 1;
            uint32_t top = ml->n ? ml->lv[ml->n - 1].p : 0;
            ml->busy = 1;
            wnd_call(ml->c, ml->owner, 0x0121 /* WM_ENTERIDLE */, 2, top ? hwnd_of(top) : 0, 0, -1, ml_next, ml);
            return;
        }
        if (!ml->nev)
            return;
        ml->paints = 0;
        ml->idle = 0;
        struct mlev e = ml->ev[0];
        memmove(ml->ev, ml->ev + 1, (size_t)--ml->nev * sizeof ml->ev[0]);
        if (e.type == EV_PTR)
            ml_pointer(e.kind, e.button, e.sx, e.sy);
        else
            ml_key(e.vk, e.ch);
        if (ml && ml->open_pending == 0 && ml->n == 0 && !ml->bar)
            ml->ending = 1;
    }
}

static void ml_event(int type, int kind, int button, int32_t sx, int32_t sy, uint32_t vk, uint32_t ch)
{
    if (ml->nev < ML_EVENTS) {
        struct mlev *e = &ml->ev[ml->nev++];
        e->type = type, e->kind = kind, e->button = button, e->sx = sx, e->sy = sy, e->vk = vk, e->ch = ch;
    }
    ml_go();
}

static struct mloop *ml_new(struct call *c, uint32_t owner, uint32_t m, uint64_t result_at)
{
    if (ml || !m)
        return 0;
    struct mloop *l = calloc(1, sizeof *l);
    if (!l)
        return 0;
    l->c = c;
    l->owner = owner;
    l->result_at = result_at;
    l->lv[0].m = m;
    l->lv[0].sel = -1;
    press.w = 0;                        /* (the pointer is the loop's now) */
    drag.w = 0;
    return l;
}

/* DefWindowProc's WM_NCLBUTTONDOWN on the bar: its item's popup */
static void ml_start_bar(struct call *c, uint32_t w, int32_t sx, int32_t sy, uint64_t result_at)
{
    uint32_t m = menu_of(A64(WND(w, IDMenu)));
    struct mloop *l = ml_new(c, w, m, result_at);
    if (!l) {
        uint64_t zero = 0;
        if (result_at)
            poke_lr(c->q.pid, result_at, &zero);
        done_value(c, 1);
        return;
    }
    ml = l;
    l->bar = 1, l->from_dwp = 1, l->n = 1;
    bar_layout(w);
    int k = ml_item_at(0, sx, sy);
    uint32_t it = menu_item(m, k);
    if (it && item_enabled(it) && !menu_sub(it))
        ml_choose(it);                  /* (a command on the bar itself) */
    else if (it && item_selectable(it))
        ml_select(0, k, 1);
    ml_go();
}

/* SC_KEYMENU: Alt and a letter, the bar's item with that mnemonic (0: the first, selected) */
static void ml_start_key(struct call *c, uint32_t w, uint32_t ch, uint64_t result_at)
{
    uint32_t m = menu_of(A64(WND(w, IDMenu)));
    struct mloop *l = ml_new(c, w, m, result_at);
    if (!l) {
        uint64_t zero = 0;
        if (result_at)
            poke_lr(c->q.pid, result_at, &zero);
        done_value(c, 1);
        return;
    }
    ml = l;
    l->bar = 1, l->from_dwp = 1, l->n = 1, l->kbd = 1;
    bar_layout(w);
    if (ch)
        ml_key(0, ch);
    if (!ml->ending && ml->lv[0].sel < 0)
        ml_step(0, 1, 0);
    ml_go();
}

/* ---- the system menu: one per window, made when first asked for (GetSystemMenu, Alt+Space, a right click on
   the caption); its items enabled as the window's state allows when it opens ---- */
static struct { uint32_t w; uint64_t h; } sysm[64];

static uint32_t sysmenu_of(uint32_t w, int make)
{
    int free_slot = -1;
    for (int i = 0; i < 64; i++) {
        if (sysm[i].w == w) {
            uint32_t m = menu_of(sysm[i].h);
            if (m)
                return m;
            sysm[i].w = 0;              /* (gone with its process's menus) */
        }
        if (!sysm[i].w && free_slot < 0)
            free_slot = i;
    }
    struct gthr *t = thread_of(w);
    if (!make || free_slot < 0 || !t || !(A32(WND(w, style)) & WS_SYSMENU))
        return 0;
    uint32_t m = menu_system_new(t->pid);
    if (m)
        sysm[free_slot].w = w, sysm[free_slot].h = menu_handle(m);
    return m;
}

static void sysmenu_gone(uint32_t w)
{
    for (int i = 0; i < 64; i++)
        if (sysm[i].w == w) {
            uint32_t m = menu_of(sysm[i].h);
            if (m)
                menu_system_free(m);
            sysm[i].w = 0;
        }
}

/* as win32k's MENU_InitSysMenuPopup: what the window's style and state allow */
static void sysmenu_states(uint32_t w, uint32_t m)
{
    uint32_t st = A32(WND(w, style));
    int mn = (st & WS_MINIMIZE) != 0, mx = (st & WS_MAXIMIZE) != 0;
    menu_system_enable(m, 0xF120, mn || mx);                            /* Restore */
    menu_system_enable(m, 0xF010, !mx);                                 /* Move */
    menu_system_enable(m, 0xF000, (st & WS_THICKFRAME) && !mn && !mx);  /* Size */
    menu_system_enable(m, 0xF020, (st & WS_MINIMIZEBOX) && !mn);        /* Minimize */
    menu_system_enable(m, 0xF030, (st & WS_MAXIMIZEBOX) && !mx);        /* Maximize */
    uint32_t cls = OFF(A64(WND(w, pcls)));
    menu_system_enable(m, 0xF060, !cls || !(A32(cls + W32K_CLS_style) & 0x200u /* CS_NOCLOSE */));
}

/* the system menu tracked at the screen point (sx, sy); kbd: from a key, its first item selected */
static void ml_start_sys(struct call *c, uint32_t w, int32_t sx, int32_t sy, int kbd, uint64_t result_at)
{
    uint32_t m = sysmenu_of(w, 1);
    struct mloop *l = m ? ml_new(c, w, m, result_at) : 0;
    if (!l) {
        uint64_t zero = 0;
        if (result_at)
            poke_lr(c->q.pid, result_at, &zero);
        done_value(c, 1);
        return;
    }
    sysmenu_states(w, m);
    ml = l;
    l->sys = 1, l->from_dwp = 1, l->kbd = kbd;
    l->flags = 0x0002 /* TPM_RIGHTBUTTON */;
    l->lv[0].x = sx, l->lv[0].y = sy;
    l->open_pending = 1;
    ml_go();
}

/* Alt+Space: the system menu under the caption's left end */
static void ml_start_sys_key(struct call *c, uint32_t w, uint64_t result_at)
{
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
    struct ncgeo g;
    nc_geometry(w, &g);
    int32_t x = rw[0] + (g.caption ? g.cap[0] : 0), y = rw[1] + (g.caption ? g.cap[3] : 0);
    ml_start_sys(c, w, x, y, 1, result_at);
}

/* NtUserTrackPopupMenuEx(hmenu, flags, x, y, hwnd, TPMPARAMS *) */
void nt_user_track_popup_menu_ex(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 4)), m = menu_of(arg(c, 0));
    struct mloop *l = w ? ml_new(c, w, m, 0) : 0;
    if (!l) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    ml = l;
    l->flags = (int)arg(c, 1);
    l->lv[0].x = (int32_t)arg(c, 2), l->lv[0].y = (int32_t)arg(c, 3);
    l->open_pending = 1;
    ml_go();
}

/* DefWindowProc's WM_PAINT: what BeginPaint and EndPaint would do for it (WM_NCPAINT's frame, WM_ERASEBKGND
   with a DC of the client area), then valid */
struct dwpaint { uint32_t w; uint64_t hdc, result_at; };

static void dwp_painted(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct dwpaint *s = state;
    cbwnd_clear(c);
    gdi_batch_flush(c);                 /* (what it drew, batched in its TEB, before its DC goes) */
    gdi_dc_free(c, s->hdc);
    display_flush();
    uint64_t zero = 0;
    if (s->result_at)
        poke_lr(c->q.pid, s->result_at, &zero);
    callback_finish(c, 1);              /* (frees s) */
}

static void dwp_paint(struct call *c, uint32_t w, uint64_t result_at)
{
    struct upd *u = upd_find(w);
    int erase = u && u->erase;
    if (u && u->frame)
        nc_paint(w);
    validate(w);
    struct dwpaint *s = erase ? calloc(1, sizeof *s) : 0;
    uint64_t hdc = s ? gdi_dc_make(c, w, 1) : 0;
    if (!hdc) {
        free(s);
        uint64_t zero = 0;
        if (result_at)
            poke_lr(c->q.pid, result_at, &zero);
        done_value(c, 1);
        return;
    }
    s->w = w, s->hdc = hdc, s->result_at = result_at;
    wnd_call(c, w, WM_ERASEBKGND, hdc, 0, 0, -1, dwp_painted, s);
}

/* a process gone: its menu loop with it */
static void ml_gone(int pid)
{
    if (!ml || ml->c->q.pid != pid)
        return;
    while (ml->n > 0) {
        ml->n--;
        popup_free(ml->lv[ml->n].p);
    }
    ml = 0;                             /* (itself: its callback's state, freed with the thread's callbacks) */
}

/* NtUserEndMenu(): the loop ended, nothing chosen */
void nt_user_end_menu(struct call *c)
{
    if (ml)
        ml->ending = 1;
    done_value(c, 1);
    if (ml)
        ml_go();
}

/* the model's news (nt_menu.c) */
void menu_changed(uint32_t m)
{
    for (int i = 0; ml && i < ml->n; i++)
        if (ml->lv[i].m == m)
            ml_redraw(i);
}

void menu_closing(uint32_t m)
{
    for (int i = 0; ml && i < ML_DEPTH; i++)
        if (ml->lv[i].m == m) {
            ml->ending = 1;
            ml_go();
            return;
        }
}

/* NtUserSetMenu(hwnd, hmenu, repaint): the bar's menu; the frame recalculated (SWP_FRAMECHANGED) */
void nt_user_set_menu(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    if (!w || (A32(WND(w, style)) & WS_CHILD) || (arg(c, 1) && !menu_of(arg(c, 1)))) {
        done_value(c, 0);
        return;
    }
    A64(WND(w, IDMenu)) = arg(c, 1);
    frame_changed(c, w);
}

/* SetWindowPos(SWP_FRAMECHANGED) in the caller's thread (WM_NCCALCSIZE: the client area anew); the call returns 1 */
static void frame_changed_v(struct call *c, uint32_t w, uint64_t value)
{
    struct winpos *p = calloc(1, sizeof *p);
    if (!p) {
        done_value(c, value);
        return;
    }
    p->w = w;
    p->flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
    p->value = value;
    winpos_run(c, p);
}

static void frame_changed(struct call *c, uint32_t w)
{
    frame_changed_v(c, w, 1);
}

/* NtUserGetMenuItemRect(hwnd, hmenu, item, RECT *): screen coordinates (the bar's, or an open popup's) */
void nt_user_get_menu_item_rect(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0)), m = menu_of(arg(c, 1));
    uint32_t it = menu_item(m, (int)arg(c, 2));
    if (!it) {
        done_value(c, 0);
        return;
    }
    int32_t ox = 0, oy = 0;
    if (w && menu_of(A64(WND(w, IDMenu))) == m) {
        bar_layout(w);
        ox = ((int32_t *)AREA(WND(w, rcWindow)))[0], oy = ((int32_t *)AREA(WND(w, rcWindow)))[1];
    } else
        for (int i = 0; ml && i < ml->n; i++)
            if (ml->lv[i].m == m && ml->lv[i].p)
                ox = ((int32_t *)AREA(WND(ml->lv[i].p, rcWindow)))[0], oy = ((int32_t *)AREA(WND(ml->lv[i].p, rcWindow)))[1];
    int32_t r[4] = { ox + (int32_t)IT32(it, xItem), oy + (int32_t)IT32(it, yItem), 0, 0 };
    r[2] = r[0] + (int32_t)IT32(it, cxItem), r[3] = r[1] + (int32_t)IT32(it, cyItem);
    done_value(c, poke(c->q.pid, arg(c, 3), r, 16) ? 0 : 1);
}

/* NtUserGetMenuBarInfo(hwnd, idObject, idItem, MENUBARINFO *): the menu bar's (OBJID_MENU, -3) rectangle in screen
   coordinates, or with idItem (1-based) that item's; its menu; neither focused. OBJID_SYSMENU and OBJID_CLIENT
   (a popup's): FALSE, ERROR_INVALID_MENU_HANDLE (NOT's system menu and popups are its own) */
void nt_user_get_menu_bar_info(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int32_t id = (int32_t)arg(c, 1), item = (int32_t)arg(c, 2);
    uint32_t cb = 0;
    if (!w || peek(c->q.pid, arg(c, 3), &cb, 4) || cb != 48) {
        set_last_error(c, w ? 87 : 1400);   /* ERROR_INVALID_PARAMETER, ERROR_INVALID_WINDOW_HANDLE */
        done_value(c, 0);
        return;
    }
    uint64_t hm = A64(WND(w, IDMenu));
    uint32_t m = id == -3 && !(A32(WND(w, style)) & WS_CHILD) ? menu_of(hm) : 0;
    if (!m || item < 0) {
        set_last_error(c, 1401);            /* ERROR_INVALID_MENU_HANDLE */
        done_value(c, 0);
        return;
    }
    bar_layout(w);
    uint8_t mbi[48] = { 0 };
    int32_t *r = (int32_t *)(mbi + 4);
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), *rc = (int32_t *)AREA(WND(w, rcClient));
    if (item) {
        uint32_t it = menu_item(m, item - 1);
        if (!it) {
            set_last_error(c, 87);
            done_value(c, 0);
            return;
        }
        r[0] = rw[0] + (int32_t)IT32(it, xItem), r[1] = rw[1] + (int32_t)IT32(it, yItem);
        r[2] = r[0] + (int32_t)IT32(it, cxItem), r[3] = r[1] + (int32_t)IT32(it, cyItem);
    } else {                            /* (the bar: the client area's width, just above it) */
        r[0] = rc[0], r[2] = rc[2], r[3] = rc[1], r[1] = rc[1] - bar_height();
    }
    *(uint32_t *)mbi = cb;
    memcpy(mbi + 24, &hm, 8);
    done_value(c, poke(c->q.pid, arg(c, 3), mbi, sizeof mbi) ? 0 : 1);
}

/* NtUserHiliteMenuItem(hwnd, hmenu, item, flags): MF_HILITE 0x80, MF_BYPOSITION 0x400 */
void nt_user_hilite_menu_item(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0)), m = menu_of(arg(c, 1)), f = (uint32_t)arg(c, 3);
    int k = m ? menu_find(&m, (uint32_t)arg(c, 2), (f & 0x400u) != 0) : -1;
    if (!w || k < 0) {
        done_value(c, 0);
        return;
    }
    uint32_t it = menu_item(m, k);
    IT32(it, fState) = (IT32(it, fState) & ~MFS_HILITE) | (f & MFS_HILITE);
    if (menu_of(A64(WND(w, IDMenu))) == m)
        nc_paint(w);
    done_value(c, 1);
}

/* NtUserGetSystemMenu(hwnd, revert): its system menu (made now if it had none); revert: back to the
   standard one, 0 returned */
void nt_user_get_system_menu(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    if (w && arg(c, 1)) {
        sysmenu_gone(w);
        done_value(c, 0);
        return;
    }
    uint32_t m = w ? sysmenu_of(w, 1) : 0;
    done_value(c, menu_handle(m));
}

static int ll_take_pointer(uint64_t hwnd, int kind, int button, const int32_t a[4], uint32_t when);

/* ---- TrackMouseEvent: the window the pointer is over (its client or not), as win32k's spwndTrack; the one
   tracked (TME_LEAVE: WM_MOUSELEAVE, or WM_NCMOUSELEAVE with TME_NONCLIENT, when the pointer leaves it or that
   part; TME_HOVER: WM_MOUSEHOVER / WM_NCMOUSEHOVER once it rests in the hover rectangle the hover time, then
   hover tracking over) ---- */
#define TME_HOVER 0x1u
#define TME_LEAVE 0x2u
#define TME_NONCLIENT 0x10u
#define TME_QUERY 0x40000000u
#define TME_CANCEL 0x80000000u
static uint32_t ptr_w;                  /* (the pointer's window, 0 none) */
static int ptr_nc, ptr_hit;
static struct { uint32_t w, flags, hover_ms; uint64_t since; int32_t r[4]; } tme;

static void tme_hover_from_here(void)
{
    tme.since = now_ms();
    tme.r[0] = last_sx - 2, tme.r[1] = last_sy - 2, tme.r[2] = last_sx + 2, tme.r[3] = last_sy + 2;  /* (SM_CXMOUSEHOVER 4) */
}

static void tme_leave(void)
{
    if (tme.w && (tme.flags & TME_LEAVE) && live_wnd(hwnd_of(tme.w)))
        post(tme.w, tme.flags & TME_NONCLIENT ? 0x02A2 /* WM_NCMOUSELEAVE */ : 0x02A3 /* WM_MOUSELEAVE */, 0, 0);
    tme.w = 0, tme.flags = 0;
}

/* the pointer now over w (0: nothing), hit its part */
static void tme_moved(uint32_t w, int hit)
{
    int nc = w && hit != HTCLIENT;
    ptr_w = w, ptr_nc = nc, ptr_hit = hit;
    if (tme.w && (tme.w != w || nc != !!(tme.flags & TME_NONCLIENT))) {
        tme_leave();
        return;
    }
    if (tme.w && (tme.flags & TME_HOVER) &&
        (last_sx < tme.r[0] || last_sx > tme.r[2] || last_sy < tme.r[1] || last_sy > tme.r[3]))
        tme_hover_from_here();
}

static void tme_tick(uint64_t now)
{
    if (!tme.w || !(tme.flags & TME_HOVER) || now - tme.since < tme.hover_ms)
        return;
    if (!live_wnd(hwnd_of(tme.w))) {
        tme.w = 0, tme.flags = 0;
        return;
    }
    tme.flags &= ~TME_HOVER;
    if (tme.flags & TME_NONCLIENT)
        post(tme.w, 0x02A0 /* WM_NCMOUSEHOVER */, (uint64_t)ptr_hit, (uint64_t)(uint16_t)last_sx | (uint64_t)(uint16_t)last_sy << 16);
    else {
        int32_t *rcl = (int32_t *)AREA(WND(tme.w, rcClient));
        post(tme.w, 0x02A1 /* WM_MOUSEHOVER */, (uint64_t)mk_state(),
             (uint64_t)(uint16_t)(last_sx - rcl[0]) | (uint64_t)(uint16_t)(last_sy - rcl[1]) << 16);
    }
    if (!(tme.flags & TME_LEAVE))
        tme.w = 0, tme.flags = 0;
}

/* NtUserTrackMouseEvent(TRACKMOUSEEVENT *: cbSize, dwFlags, hwndTrack, dwHoverTime) */
void nt_user_track_mouse_event(struct call *c)
{
    struct { uint32_t size, flags; uint64_t hwnd; uint32_t time, pad; } t;
    if (peek(c->q.pid, arg(c, 0), &t, sizeof t) || t.size != 24) {
        set_last_error(c, 87);          /* ERROR_INVALID_PARAMETER */
        done_value(c, 0);
        return;
    }
    if (t.flags & TME_QUERY) {
        int live = tme.w && live_wnd(hwnd_of(tme.w));
        t.flags = live ? tme.flags : 0;
        t.hwnd = live ? hwnd_of(tme.w) : 0;
        t.time = live ? tme.hover_ms : 0;
        done_value(c, !poke(c->q.pid, arg(c, 0), &t, 24));
        return;
    }
    uint32_t w = live_wnd(t.hwnd);
    if (!w) {
        set_last_error(c, 1400);        /* ERROR_INVALID_WINDOW_HANDLE */
        done_value(c, 0);
        return;
    }
    uint32_t nc = t.flags & TME_NONCLIENT;
    if (t.flags & TME_CANCEL) {
        if (tme.w == w && nc == (tme.flags & TME_NONCLIENT)) {
            tme.flags &= ~(t.flags & (TME_HOVER | TME_LEAVE));
            if (!(tme.flags & (TME_HOVER | TME_LEAVE)))
                tme.w = 0, tme.flags = 0;
        }
        done_value(c, 1);
        return;
    }
    if (w != ptr_w || !!nc != ptr_nc) { /* (not over it, that part: left already) */
        if (t.flags & TME_LEAVE)
            post(w, nc ? 0x02A2 : 0x02A3, 0, 0);
        done_value(c, 1);
        return;
    }
    if (tme.w != w || (tme.flags & TME_NONCLIENT) != nc)
        tme.flags = 0;
    tme.w = w;
    tme.flags |= (t.flags & (TME_HOVER | TME_LEAVE)) | nc;
    if (t.flags & TME_HOVER) {
        tme.hover_ms = t.time == 0xFFFFFFFFu /* HOVER_DEFAULT */ ? 400 : t.time;
        tme_hover_from_here();
    }
    done_value(c, 1);
}
static int ll_take_key(uint64_t hwnd, int down, uint32_t vk, uint32_t scan, uint32_t ch);

static void pointer_in(uint64_t hwnd, int kind, int button, const int32_t a[4], uint32_t when);

void win_pointer(uint64_t hwnd, int kind, int button, const int32_t a[4], uint32_t when)
{
    posting_input++;
    pointer_in(hwnd, kind, button, a, when);
    posting_input--;
}

static void pointer_in(uint64_t hwnd, int kind, int button, const int32_t a[4], uint32_t when)
{
    uint32_t top = live_wnd(hwnd);
    if (!top || ll_take_pointer(hwnd, kind, button, a, when))
        return;
    int32_t *tr = (int32_t *)AREA(WND(top, rcWindow));
    int32_t sx = tr[0] + a[0], sy = tr[1] + a[1];      /* (the screen point, as NOT places the window) */
    last_sx = sx, last_sy = sy;
    last_hx = a[2], last_hy = a[3];
    memcpy(AREA(OFF_SI + W32K_SERVERINFO_ptCursor), &last_sx, 4);     /* (the shared ptCursor: user32 reads it) */
    memcpy(AREA(OFF_SI + W32K_SERVERINFO_ptCursor) + 4, &last_sy, 4);
    display_pointer_in(top);            /* (the cursor shown there) */
    int bit = button == 1 ? 1 : button == 2 ? 2 : button == 3 ? 0x10 : 0;
    if (kind == BK_PTR_DOWN)
        buttons |= bit;
    else if (kind == BK_PTR_UP)
        buttons &= ~bit;
    if (kind == BK_PTR_WHEEL || kind == BK_PTR_HWHEEL) {   /* (to the focus; user32's DefWindowProc: on to the parent) */
        uint32_t f = focus_wnd && live_wnd(hwnd_of(focus_wnd)) ? focus_wnd : top;
        if (!ml)
            post(f, kind == BK_PTR_WHEEL ? 0x020A /* WM_MOUSEWHEEL */ : 0x020E /* WM_MOUSEHWHEEL */,
                 (uint64_t)(uint16_t)mk_state() | (uint64_t)(uint16_t)(int16_t)button << 16,
                 (uint64_t)(uint16_t)sx | (uint64_t)(uint16_t)sy << 16);
        return;
    }
    if (ml) {                           /* (the menu loop's, all of it) */
        ml_event(EV_PTR, kind, button, sx, sy, 0, 0);
        return;
    }
    if (tracking && tracking->kbd) {    /* (the keyboard loop's: the pointer moves it, a button ends it) */
        tracking->px = sx, tracking->py = sy, tracking->have = 1;
        if (kind == BK_PTR_DOWN || kind == BK_PTR_UP)
            tracking->up = 1;
        track_go();
        return;
    }
    if (press.w) {                      /* a button went down on a frame: dragging, or a caption button's */
        if (kind == BK_PTR_UP && !buttons && !capture_set)
            capture_wnd = 0;            /* (a client press the program called its frame's: NOT's hold dropped) */
        if (!live_wnd(hwnd_of(press.w)))
            press.w = 0;
        else if (press.hit == HTCAPTION || (press.hit >= HTLEFT && press.hit <= HTBOTTOMRIGHT)) {
            /* the move/size loop's (DefWindowProc's WM_NCLBUTTONDOWN: track_start) */
            drag.px = a[2], drag.py = a[3];
            if (kind == BK_PTR_UP && bit == 1) {
                drag.up = 1;
                press.w = 0;
            }
            if (tracking) {
                tracking->px = drag.px, tracking->py = drag.py, tracking->have = 1;
                tracking->up = drag.up;
                track_go();
            }
        } else if (kind == BK_PTR_UP && bit == 1) {
            uint32_t w = press.w;
            int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
            int hit = nc_hit(w, sx - rw[0], sy - rw[1]);
            post(w, WM_NCLBUTTONDOWN + 1, (uint64_t)hit, (uint64_t)(uint16_t)sx | (uint64_t)(uint16_t)sy << 16);
            if (hit == press.hit && (hit == HTCLOSE || hit == HTMINBUTTON || hit == HTMAXBUTTON)) {
                uint32_t st = A32(WND(w, style));
                uint64_t sc = hit == HTCLOSE ? SC_CLOSE : hit == HTMINBUTTON ? SC_MINIMIZE
                            : (st & WS_MAXIMIZE) ? SC_RESTORE : SC_MAXIMIZE;
                post(w, WM_SYSCOMMAND, sc, (uint64_t)(uint16_t)sx | (uint64_t)(uint16_t)sy << 16);
            }
            press.w = 0;
        }
        return;
    }
    int aimed = !(capture_wnd && live_wnd(hwnd_of(capture_wnd)));
    uint32_t w = aimed ? window_at(top, sx, sy) : capture_wnd;
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), *rcl = (int32_t *)AREA(WND(w, rcClient));
    int hit = capture_wnd ? HTCLIENT : nc_hit(w, sx - rw[0], sy - rw[1]);
    tme_moved(hit == HTNOWHERE ? 0 : w, hit);
    if (kind == BK_PTR_DOWN && getenv("NOT_VERBOSE_AT")) {     /* (debugging: every call logged from the Nth press on) */
        static int presses;
        if (++presses == atoi(getenv("NOT_VERBOSE_AT")) && !verbose)
            verbose = 1, fprintf(stderr, "not: verbose from press %d\n", presses);
    }
    if (hit == HTNOWHERE)
        return;
    /* (a button down activates when its thread takes it: WM_MOUSEACTIVATE's answer, as win32k's
       co_IntProcessMouseMessage; a shell menu's popup answers MA_NOACTIVATE) */
    int which = button == 2 ? 3 : button == 3 ? 6 : 0;          /* (L, R, M: their messages 3 apart) */
    /* a double click: the same button on the same window soon again, near the first (SM_CXDOUBLECLK's box);
       in the client only for a class with CS_DBLCLKS; the third down a plain one again */
    static struct { uint32_t w, t; int button, nc; int32_t x, y; } first;
    int dbl = 0;
    if (kind == BK_PTR_DOWN) {
        uint32_t t = when ? when : now_ms();    /* (the helper's time when it tells one: see backend_proto.h) */
        dbl = first.w == w && first.button == button && first.nc == (hit != HTCLIENT) && t - first.t <= 500 &&
              abs(sx - first.x) <= 2 && abs(sy - first.y) <= 2 &&
              (hit != HTCLIENT || (A32(OFF(A64(WND(w, pcls))) + W32K_CLS_style) & 0x0008 /* CS_DBLCLKS */));
        if (dbl)
            first.w = 0;
        else
            first.w = w, first.t = t, first.button = button, first.nc = hit != HTCLIENT, first.x = sx, first.y = sy;
    }
    if (hit == HTCLIENT) {
        uint32_t msg = kind == BK_PTR_MOVE ? WM_MOUSEMOVE : WM_LBUTTONDOWN + (uint32_t)which + (kind == BK_PTR_UP) + 2u * dbl;
        uint64_t lp = (uint64_t)(uint16_t)(sx - rcl[0]) | (uint64_t)(uint16_t)(sy - rcl[1]) << 16;
        struct qmsg *q = aimed ? post_hit(w, msg, (uint64_t)mk_state(), lp, sx, sy) : post(w, msg, (uint64_t)mk_state(), lp);
        if (q && kind == BK_PTR_DOWN)
            q->mact = 1;
        if (kind == BK_PTR_DOWN && !capture_wnd)
            capture_wnd = w;            /* (a button held: its moves and its release are this window's) */
        if (!buttons && !capture_set)
            capture_wnd = 0;
        return;
    }
    uint32_t msg = kind == BK_PTR_MOVE ? WM_NCMOUSEMOVE : WM_NCLBUTTONDOWN + (uint32_t)which + (kind == BK_PTR_UP) + 2u * dbl;
    struct qmsg *q = post_hit(w, msg, (uint64_t)hit, (uint64_t)(uint16_t)sx | (uint64_t)(uint16_t)sy << 16, sx, sy);
    if (q && kind == BK_PTR_DOWN)
        q->mact = 1;
    if (kind == BK_PTR_DOWN && bit == 1 && hit != HTMENU && hit != 6 && hit != 7 && !dbl) {   /* (bars: user32's loop) */
        press.w = w;
        press.hit = hit;
        press.sx = a[2], press.sy = a[3];
        press.wx = rw[0], press.wy = rw[1];
        if (hit == HTCAPTION || (hit >= HTLEFT && hit <= HTBOTTOMRIGHT)) {
            drag.w = w, drag.hit = hit, drag.up = 0;
            drag.sx = drag.px = a[2], drag.sy = drag.py = a[3];
        }
    }
}

static int track_start(struct call *c, uint32_t w, int hit, uint64_t result_at)
{
    if (tracking || drag.w != w || drag.hit != hit)
        return 0;
    uint32_t st = A32(WND(w, style));
    if ((st & (WS_MINIMIZE | WS_MAXIMIZE)) || (hit != HTCAPTION && !(st & WS_THICKFRAME))) {
        drag.w = 0;
        return 0;
    }
    if (display_movesize(top_level(w), hit)) {  /* (the host's move or resize: Wayland's, positions its own) */
        drag.w = 0;
        return 0;
    }
    struct track *t = calloc(1, sizeof *t);
    if (!t)
        return 0;
    t->c = c;
    t->hit = hit;
    t->sx = drag.sx, t->sy = drag.sy;
    t->px = drag.px, t->py = drag.py;
    t->have = t->px != t->sx || t->py != t->sy;
    t->up = drag.up;
    t->result_at = result_at;
    memcpy(t->r0, AREA(WND(w, rcWindow)), 16);
    t->p.w = w;
    drag.w = 0;
    tracking = t;
    track_go();
    return 1;
}

/* SC_MOVE (hit HTCAPTION), SC_SIZE (its bottom right corner): the loop from where the pointer is; the
   pointer's moves or the arrow keys move it, a click or Enter ends it, Escape puts the window back */
static int track_kbd(struct call *c, uint32_t w, int hit, uint64_t result_at)
{
    uint32_t st = A32(WND(w, style));
    if (tracking || (st & (WS_MINIMIZE | WS_MAXIMIZE)) || (hit != HTCAPTION && !(st & WS_THICKFRAME)))
        return 0;
    struct track *t = calloc(1, sizeof *t);
    if (!t)
        return 0;
    t->c = c;
    t->hit = hit;
    t->kbd = 1;
    t->sx = t->px = last_sx, t->sy = t->py = last_sy;
    t->result_at = result_at;
    memcpy(t->r0, AREA(WND(w, rcWindow)), 16);
    t->p.w = w;
    press.w = 0;
    drag.w = 0;
    tracking = t;
    track_go();
    return 1;
}

/* a key in the keyboard loop: 1 taken */
static int track_key(uint32_t vk)
{
    struct track *t = tracking;
    if (!t || !t->kbd)
        return 0;
    if (vk == 0x25) t->px -= 8;         /* (left, up, right, down: 8 pixels) */
    else if (vk == 0x26) t->py -= 8;
    else if (vk == 0x27) t->px += 8;
    else if (vk == 0x28) t->py += 8;
    else if (vk == 0x0D) t->up = 1;     /* Enter: where it is */
    else if (vk == 0x1B) t->px = t->sx, t->py = t->sy, t->up = 1;   /* Escape: back */
    else
        return 1;
    t->have = 1;
    track_go();
    return 1;
}

/* ---- hot keys: the process's own (the host's desktop keeps its own keys: a hot key works while NOT's windows
   have the keyboard) ---- */

#define NHOTKEY 64
#define WM_HOTKEY 0x0312
static struct hotkey {
    struct gthr *t;                     /* (0: free) */
    uint64_t hwnd;
    int32_t id;
    uint32_t mods, vk;
} hotkeys[NHOTKEY];

static uint32_t mods_down(void)
{
    return ((keys[VK_MENU] & 0x80) ? 1u : 0) | ((keys[VK_CONTROL] & 0x80) ? 2u : 0) |
           ((keys[VK_SHIFT] & 0x80) ? 4u : 0) | (((keys[0x5B] | keys[0x5C]) & 0x80) ? 8u : 0);
}

/* NtUserRegisterHotKey(hwnd, id, MOD_ flags, vk): the window the caller's (or 0: the thread's queue); the
   keystroke anyone's already: ERROR_HOTKEY_ALREADY_REGISTERED */
void nt_user_register_hot_key(struct call *c)
{
    struct gthr *me = gui_thread(c);
    uint64_t h = arg(c, 0);
    uint32_t w = h ? live_wnd(h) : 0, mods = (uint32_t)arg(c, 2) & 0xF, vk = (uint32_t)arg(c, 3) & 0xFF;
    if (!me || (h && !w)) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    if (w && thread_of(w) != me) {
        set_last_error(c, 1408);        /* ERROR_WINDOW_OF_OTHER_THREAD */
        done_value(c, 0);
        return;
    }
    struct hotkey *f = 0;
    for (int i = 0; i < NHOTKEY; i++) {
        struct hotkey *k = &hotkeys[i];
        if (k->t && k->mods == mods && k->vk == vk) {
            set_last_error(c, 1409);    /* ERROR_HOTKEY_ALREADY_REGISTERED */
            done_value(c, 0);
            return;
        }
        if (k->t && k->t == me && k->hwnd == h && k->id == (int32_t)arg(c, 1))
            f = k;                      /* (the window's id again: its keystroke changed) */
    }
    for (int i = 0; i < NHOTKEY && !f; i++)
        if (!hotkeys[i].t)
            f = &hotkeys[i];
    if (!f) {
        set_last_error(c, 8);           /* ERROR_NOT_ENOUGH_MEMORY */
        done_value(c, 0);
        return;
    }
    *f = (struct hotkey){ me, h, (int32_t)arg(c, 1), mods, vk };
    done_value(c, 1);
}

/* NtUserUnregisterHotKey(hwnd, id): the caller's; none: ERROR_HOTKEY_NOT_REGISTERED */
void nt_user_unregister_hot_key(struct call *c)
{
    struct gthr *me = gui_thread(c);
    for (int i = 0; i < NHOTKEY; i++) {
        struct hotkey *k = &hotkeys[i];
        if (me && k->t == me && k->hwnd == arg(c, 0) && k->id == (int32_t)arg(c, 1)) {
            k->t = 0;
            done_value(c, 1);
            return;
        }
    }
    set_last_error(c, 1419);            /* ERROR_HOTKEY_NOT_REGISTERED */
    done_value(c, 0);
}

/* a window or thread going: its hot keys */
static void hotkeys_drop(struct gthr *t, uint64_t hwnd)
{
    for (int i = 0; i < NHOTKEY; i++)
        if (hotkeys[i].t && (hwnd ? hotkeys[i].hwnd == hwnd : hotkeys[i].t == t))
            hotkeys[i].t = 0;
}

/* a key down that is a hot key: WM_HOTKEY (id, MAKELPARAM(mods, vk)) to its window or thread, the key no one's */
static int hotkey_take(uint32_t vk)
{
    uint32_t mods = mods_down();
    for (int i = 0; i < NHOTKEY; i++) {
        struct hotkey *k = &hotkeys[i];
        if (!k->t || k->vk != vk || k->mods != mods)
            continue;
        uint32_t w = k->hwnd ? live_wnd(k->hwnd) : 0;
        uint64_t lp = (uint64_t)mods | (uint64_t)vk << 16;
        if (w)
            post(w, WM_HOTKEY, (uint64_t)(int64_t)k->id, lp);
        else if (!k->hwnd) {
            struct qmsg *m = calloc(1, sizeof *m);
            if (!m)
                return 0;
            m->msg = WM_HOTKEY, m->wp = (uint64_t)(int64_t)k->id, m->lp = lp, m->time = now_ms();
            *k->t->posted_end = m;
            k->t->posted_end = &m->next;
            wake(k->t);
        } else
            continue;
        return 1;
    }
    return 0;
}

static void key_in(uint64_t hwnd, int down, uint32_t vk, uint32_t scan, uint32_t ch);

void win_key(uint64_t hwnd, int down, uint32_t vk, uint32_t scan, uint32_t ch)
{
    posting_input++;
    key_in(hwnd, down, vk, scan, ch);
    posting_input--;
}

static void key_in(uint64_t hwnd, int down, uint32_t vk, uint32_t scan, uint32_t ch)
{
    if (ll_take_key(hwnd, down, vk, scan, ch))
        return;
    vk &= 0xFF;
    int was = (keys[vk] & 0x80) != 0;
    if (down) {
        if (!was)
            keys[vk] ^= 1;
        keys[vk] |= 0x80;
        if (ch && (keys[VK_CONTROL] & 0x80) && ((ch | 0x20) >= 'a' && (ch | 0x20) <= 'z'))
            ch &= 0x1F;                 /* (Ctrl+letter: its control character) */
        key_char[scan & 0x1FF] = ch;
    } else
        keys[vk] &= (uint8_t)~0x80;
    if (down && !ml && !(tracking && tracking->kbd) && hotkey_take(vk))
        return;
    if (ml) {
        if (down)
            ml_event(EV_KEY, 0, 0, 0, 0, vk, ch);
        return;
    }
    if (tracking && tracking->kbd) {
        if (down)
            track_key(vk);
        return;
    }
    uint32_t top = live_wnd(hwnd);
    uint32_t w = focus_wnd && live_wnd(hwnd_of(focus_wnd)) ? focus_wnd : active_wnd ? active_wnd : top;
    if (!w)
        return;
    int alt = (keys[VK_MENU] & 0x80) && !(keys[VK_CONTROL] & 0x80);
    uint32_t msg = alt || vk == VK_MENU || vk == 0x79 /* VK_F10: a system key, as Windows' */ ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP)
                                                                                         : (down ? WM_KEYDOWN : WM_KEYUP);
    uint64_t lp = 1 | (uint64_t)(scan & 0xFF) << 16 | ((scan & 0x100) ? 1ull << 24 : 0) | (alt ? 1ull << 29 : 0) |
                  (was ? 1ull << 30 : 0) | (down ? 0 : 1ull << 31);
    post(w, msg, vk, lp);
}

void win_close(uint64_t hwnd)
{
    uint32_t w = live_wnd(hwnd);
    if (w)
        post(w, WM_SYSCOMMAND, SC_CLOSE, 0);
}

/* the host's window manager minimized, maximized or restored it: as the user would in Windows (WM_SYSCOMMAND) */
void win_state(uint64_t hwnd, int state)
{
    uint32_t w = live_wnd(hwnd);
    if (!w)
        return;
    uint32_t st = A32(WND(w, style));
    int now = (st & WS_MINIMIZE) ? 1 : (st & WS_MAXIMIZE) ? 2 : 0;
    if (state != now)
        post(w, WM_SYSCOMMAND, state == 1 ? SC_MINIMIZE : state == 2 ? SC_MAXIMIZE : SC_RESTORE, 0);
}

/* NtUserTranslateMessage(MSG *, flags): a key down's character posted (WM_CHAR, WM_SYSCHAR) */
void nt_user_translate_message(struct call *c)
{
    struct { uint64_t hwnd; uint32_t msg, pad; uint64_t wp, lp; } m;
    uint32_t w;
    if (peek(c->q.pid, arg(c, 0), &m, sizeof m) || (m.msg != WM_KEYDOWN && m.msg != WM_SYSKEYDOWN) ||
        !(w = live_wnd(m.hwnd))) {
        done_value(c, 0);
        return;
    }
    uint32_t ch = key_char[(m.lp >> 16) & 0x1FF];
    if (ch)
        post(w, m.msg == WM_KEYDOWN ? WM_CHAR : WM_SYSCHAR, ch, m.lp);
    done_value(c, ch != 0);
}

/* ---- the host's keyboard layouts (BKM_LAYOUT, XKB's names): each a Windows HKL (its language twice: the
   language's own layout; variants not told apart), the active one (XKB's group). The host switches them (no
   kbswitch, the owner's choice 2026-12-07); a switch: each thread's CLIENTINFO hKL, WM_INPUTLANGCHANGE to the
   top-level windows (charset, HKL: DefWindowProc hands it to children) ---- */

static const struct xkbl { char n[6]; uint16_t lang; uint8_t charset; } xkbls[] = {
    { "us", 0x0409, 0 }, { "gb", 0x0809, 0 }, { "ie", 0x1809, 0 }, { "de", 0x0407, 0 }, { "at", 0x0C07, 0 },
    { "ch", 0x0807, 0 }, { "fr", 0x040C, 0 }, { "be", 0x080C, 0 }, { "ca", 0x0C0C, 0 }, { "nl", 0x0413, 0 },
    { "es", 0x0C0A, 0 }, { "latam", 0x080A, 0 }, { "it", 0x0410, 0 }, { "pt", 0x0816, 0 }, { "br", 0x0416, 0 },
    { "se", 0x041D, 0 }, { "no", 0x0414, 0 }, { "dk", 0x0406, 0 }, { "fi", 0x040B, 0 }, { "is", 0x040F, 0 },
    { "ee", 0x0425, 186 }, { "lv", 0x0426, 186 }, { "lt", 0x0427, 186 }, { "pl", 0x0415, 238 },
    { "cz", 0x0405, 238 }, { "sk", 0x041B, 238 }, { "hu", 0x040E, 238 }, { "si", 0x0424, 238 },
    { "hr", 0x041A, 238 }, { "ro", 0x0418, 238 }, { "ru", 0x0419, 204 }, { "ua", 0x0422, 204 },
    { "by", 0x0423, 204 }, { "bg", 0x0402, 204 }, { "rs", 0x281A, 204 }, { "mk", 0x042F, 204 },
    { "kz", 0x043F, 204 }, { "gr", 0x0408, 161 }, { "tr", 0x041F, 162 }, { "il", 0x040D, 177 },
    { "ara", 0x0401, 178 }, { "ir", 0x0429, 178 }, { "jp", 0x0411, 128 }, { "kr", 0x0412, 129 },
    { "cn", 0x0804, 134 }, { "tw", 0x0404, 136 }, { "th", 0x041E, 222 }, { "vn", 0x042A, 163 },
    { "in", 0x0439, 0 },
};

void win_layout(int group, const char *b, uint32_t len)
{
    uint64_t was = kl_hkl[kl_cur];
    const char *e = memchr(b, '\n', len);
    size_t ln = e ? (size_t)(e - b) : len;
    int n = 0;
    for (size_t i = 0; i < ln && n < 4; i++) {
        size_t j = i;
        while (j < ln && b[j] != ',')
            j++;
        uint16_t lang = 0x0409;         /* (one not known: US English's) */
        uint8_t cs = 0;
        for (size_t k = 0; k < sizeof xkbls / sizeof xkbls[0]; k++)
            if (strlen(xkbls[k].n) == j - i && !memcmp(xkbls[k].n, b + i, j - i))
                lang = xkbls[k].lang, cs = xkbls[k].charset;
        kl_hkl[n] = (uint64_t)lang << 16 | lang;
        kl_cs[n++] = cs;
        i = j;
    }
    if (!n)
        kl_hkl[0] = 0x04090409, kl_cs[0] = 0, n = 1;
    kl_n = n;
    kl_cur = group >= 0 && group < n ? group : 0;
    uint64_t now = kl_hkl[kl_cur];
    if (verbose)
        fprintf(stderr, "not: keyboard layouts %.*s: %d of them, active %d, HKL %#llx\n", (int)ln, b, n, kl_cur,
                (unsigned long long)now);
    if (now == was)
        return;
    for (int i = 0; i < NGTHR; i++)
        if (gthr[i].pid && gthr[i].teb)
            ci_poke(gthr[i].pid, gthr[i].teb, W32K_CLIENTINFO_hKL, &now, 8);
    for (uint64_t ch = desk_wnd ? A64(WND(desk_wnd, spwndChild)) : 0; ch; ch = A64(WND(OFF(ch), spwndNext)))
        if (A32(WND(OFF(ch), style)) & WS_VISIBLE)
            post(OFF(ch), 0x0051 /* WM_INPUTLANGCHANGE */, kl_cs[kl_cur], now);
}

/* ---- the keyboard layout: the host's keymap (BKM_KEYMAP: its typing keys) first, else US English (0x04090409) (the host's own layout
   types the characters; this answers programs that ask the layout itself: MapVirtualKey, ToUnicode, VkKeyScan) ---- */

/* vk, scan code (set 1; 0x100: extended), the character unshifted and shifted (0: none) */
static const struct uskey { uint8_t vk; uint16_t sc; uint16_t ch, sh; } uskeys[] = {
    { 0x41, 0x1E, 'a', 'A' }, { 0x42, 0x30, 'b', 'B' }, { 0x43, 0x2E, 'c', 'C' }, { 0x44, 0x20, 'd', 'D' },
    { 0x45, 0x12, 'e', 'E' }, { 0x46, 0x21, 'f', 'F' }, { 0x47, 0x22, 'g', 'G' }, { 0x48, 0x23, 'h', 'H' },
    { 0x49, 0x17, 'i', 'I' }, { 0x4A, 0x24, 'j', 'J' }, { 0x4B, 0x25, 'k', 'K' }, { 0x4C, 0x26, 'l', 'L' },
    { 0x4D, 0x32, 'm', 'M' }, { 0x4E, 0x31, 'n', 'N' }, { 0x4F, 0x18, 'o', 'O' }, { 0x50, 0x19, 'p', 'P' },
    { 0x51, 0x10, 'q', 'Q' }, { 0x52, 0x13, 'r', 'R' }, { 0x53, 0x1F, 's', 'S' }, { 0x54, 0x14, 't', 'T' },
    { 0x55, 0x16, 'u', 'U' }, { 0x56, 0x2F, 'v', 'V' }, { 0x57, 0x11, 'w', 'W' }, { 0x58, 0x2D, 'x', 'X' },
    { 0x59, 0x15, 'y', 'Y' }, { 0x5A, 0x2C, 'z', 'Z' },
    { 0x31, 0x02, '1', '!' }, { 0x32, 0x03, '2', '@' }, { 0x33, 0x04, '3', '#' }, { 0x34, 0x05, '4', '$' },
    { 0x35, 0x06, '5', '%' }, { 0x36, 0x07, '6', '^' }, { 0x37, 0x08, '7', '&' }, { 0x38, 0x09, '8', '*' },
    { 0x39, 0x0A, '9', '(' }, { 0x30, 0x0B, '0', ')' },
    { 0xBA, 0x27, ';', ':' }, { 0xBB, 0x0D, '=', '+' }, { 0xBC, 0x33, ',', '<' }, { 0xBD, 0x0C, '-', '_' },
    { 0xBE, 0x34, '.', '>' }, { 0xBF, 0x35, '/', '?' }, { 0xC0, 0x29, '`', '~' }, { 0xDB, 0x1A, '[', '{' },
    { 0xDC, 0x2B, '\\', '|' }, { 0xDD, 0x1B, ']', '}' }, { 0xDE, 0x28, '\'', '"' },
    { 0x20, 0x39, ' ', ' ' }, { 0x0D, 0x1C, '\r', '\r' }, { 0x08, 0x0E, '\b', '\b' }, { 0x09, 0x0F, '\t', '\t' },
    { 0x1B, 0x01, 0x1B, 0x1B },
    { 0x60, 0x52, '0', 0 }, { 0x61, 0x4F, '1', 0 }, { 0x62, 0x50, '2', 0 }, { 0x63, 0x51, '3', 0 },
    { 0x64, 0x4B, '4', 0 }, { 0x65, 0x4C, '5', 0 }, { 0x66, 0x4D, '6', 0 }, { 0x67, 0x47, '7', 0 },
    { 0x68, 0x48, '8', 0 }, { 0x69, 0x49, '9', 0 }, { 0x6A, 0x37, '*', '*' }, { 0x6B, 0x4E, '+', '+' },
    { 0x6D, 0x4A, '-', '-' }, { 0x6E, 0x53, '.', 0 }, { 0x6F, 0x135, '/', '/' },
    { 0x10, 0x2A, 0, 0 }, { 0xA0, 0x2A, 0, 0 }, { 0xA1, 0x36, 0, 0 }, { 0x11, 0x1D, 0, 0 }, { 0xA2, 0x1D, 0, 0 },
    { 0xA3, 0x11D, 0, 0 }, { 0x12, 0x38, 0, 0 }, { 0xA4, 0x38, 0, 0 }, { 0xA5, 0x138, 0, 0 }, { 0x14, 0x3A, 0, 0 },
    { 0x90, 0x45, 0, 0 }, { 0x91, 0x46, 0, 0 }, { 0x13, 0x45, 0, 0 },    /* (Num Lock found first by 0x45) */ { 0x2C, 0x137, 0, 0 },
    { 0x70, 0x3B, 0, 0 }, { 0x71, 0x3C, 0, 0 }, { 0x72, 0x3D, 0, 0 }, { 0x73, 0x3E, 0, 0 }, { 0x74, 0x3F, 0, 0 },
    { 0x75, 0x40, 0, 0 }, { 0x76, 0x41, 0, 0 }, { 0x77, 0x42, 0, 0 }, { 0x78, 0x43, 0, 0 }, { 0x79, 0x44, 0, 0 },
    { 0x7A, 0x57, 0, 0 }, { 0x7B, 0x58, 0, 0 },
    { 0x25, 0x14B, 0, 0 }, { 0x26, 0x148, 0, 0 }, { 0x27, 0x14D, 0, 0 }, { 0x28, 0x150, 0, 0 }, { 0x24, 0x147, 0, 0 },
    { 0x23, 0x14F, 0, 0 }, { 0x21, 0x149, 0, 0 }, { 0x22, 0x151, 0, 0 }, { 0x2D, 0x152, 0, 0 }, { 0x2E, 0x153, 0, 0 },
    { 0x5B, 0x15B, 0, 0 }, { 0x5C, 0x15C, 0, 0 }, { 0x5D, 0x15D, 0, 0 },
};
#define NUSKEYS (sizeof uskeys / sizeof uskeys[0])

static const struct uskey *uskey_vk(uint32_t vk)
{
    for (size_t i = 0; i < NUSKEYS; i++)
        if (uskeys[i].vk == vk)
            return &uskeys[i];
    return 0;
}

/* (by scan code: the first in the table, the generic VK_SHIFT/CONTROL/MENU before the sided ones; ext: whether
   the scan code's extended form is meant) */
static const struct uskey *uskey_sc(uint32_t sc, int sided)
{
    for (size_t i = 0; i < NUSKEYS; i++) {
        if ((uskeys[i].sc & 0xFF) != (sc & 0xFF) || ((uskeys[i].sc >> 8) != 0) != ((sc & 0xE000) != 0 || (sc & 0x100) != 0))
            continue;
        uint8_t v = uskeys[i].vk;
        if (sided && (v == 0x10 || v == 0x11 || v == 0x12))
            continue;
        if (!sided && v >= 0xA0 && v <= 0xA5)
            continue;
        return &uskeys[i];
    }
    return 0;
}

/* the host's keymap (BKM_KEYMAP: the active layout's typing keys): by scan code, its VK and characters at the four
   levels (none, Shift, AltGr, Shift+AltGr; 0: none); asked before US English's table, which stays for the rest */
static struct hkey { uint8_t sc, vk; uint32_t ch[4]; } hkeys[128];
static int nhkeys;

void win_keymap(const uint8_t *b, uint32_t len)
{
    nhkeys = 0;
    for (uint32_t at = 0; at + 20 <= len && nhkeys < 128; at += 20) {
        struct hkey *k = &hkeys[nhkeys];
        k->sc = b[at], k->vk = b[at + 1];
        memcpy(k->ch, b + at + 4, 16);
        if (k->sc && k->vk)
            nhkeys++;
    }
    if (verbose)
        fprintf(stderr, "not: the host's keymap: %d keys\n", nhkeys);
}

static const struct hkey *hkey_vk(uint32_t vk)
{
    for (int i = 0; i < nhkeys; i++)
        if (hkeys[i].vk == vk)
            return &hkeys[i];
    return 0;
}

static const struct hkey *hkey_sc(uint32_t sc)
{
    if (sc & 0xE100)                    /* (extended keys: not typing ones) */
        return 0;
    for (int i = 0; i < nhkeys; i++)
        if (hkeys[i].sc == (sc & 0xFF))
            return &hkeys[i];
    return 0;
}

/* the host's key and level typing ch (level 0-3); 0: none */
static const struct hkey *hkey_char(uint32_t ch, int *level)
{
    for (int l = 0; l < 4; l++)
        for (int i = 0; i < nhkeys; i++)
            if (hkeys[i].ch[l] == ch) {
                *level = l;
                return &hkeys[i];
            }
    return 0;
}

static int lower_letter(uint32_t c0, uint32_t c1)  /* (Caps Lock turns it: a letter with another case) */
{
    return c1 && c0 != c1 && ((c0 >= 'a' && c0 <= 'z') || (c0 >= 0xDF && c0 <= 0x24F && c0 != 0xF7) ||
                              (c0 >= 0x3AC && c0 <= 0x3CE) || (c0 >= 0x430 && c0 <= 0x45F) || (c0 >= 0x491 && c0 <= 0x4FF));
}

/* the US English key typing ch (its virtual key, scan code; *shift 1: with shift); 0: none (the console's input,
   nt_con.c: a terminal's characters as key events) */
int w32k_char_key(uint32_t ch, uint16_t *vk, uint16_t *sc, int *shift)
{
    int l;
    const struct hkey *h = hkey_char(ch, &l);
    if (h && l < 2) {                   /* (the host's layout's, without AltGr: a terminal has none to tell) */
        *vk = h->vk, *sc = h->sc, *shift = l;
        return 1;
    }
    for (size_t i = 0; i < NUSKEYS; i++)
        if (uskeys[i].ch == ch || uskeys[i].sh == ch) {
            if (uskeys[i].vk >= 0x60 && uskeys[i].vk <= 0x6F)
                continue;               /* (the keypad's: the main keys' first) */
            *vk = uskeys[i].vk, *sc = uskeys[i].sc & 0xFF, *shift = uskeys[i].ch != ch;
            return 1;
        }
    return 0;
}

/* a virtual key's scan code (US English's; 0: none) */
uint16_t w32k_vk_scan(uint32_t vk)
{
    const struct hkey *h = hkey_vk(vk);
    if (h)
        return h->sc;
    const struct uskey *k = uskey_vk(vk);
    return k ? k->sc & 0xFF : 0;
}

/* NtUserMapVirtualKeyEx(code, type, keyboard id, hkl): MAPVK_VK_TO_VSC 0, VSC_TO_VK 1, VK_TO_CHAR 2, VSC_TO_VK_EX 3 */
void nt_user_map_virtual_key_ex(struct call *c)
{
    uint32_t code = (uint32_t)arg(c, 0), type = (uint32_t)arg(c, 1);
    const struct uskey *k;
    uint64_t r = 0;
    const struct hkey *h = 0;
    switch (type) {
    case 0: case 4:                     /* (4: MAPVK_VK_TO_VSC_EX, the extended prefix kept) */
        if ((h = hkey_vk(code)))
            r = h->sc;
        else if ((k = uskey_vk(code)))
            r = type == 4 && (k->sc & 0x100) ? 0xE000u | (k->sc & 0xFF) : k->sc & 0xFF;
        break;
    case 1: case 3:
        if ((h = hkey_sc(code)))
            r = h->vk;
        else if ((k = uskey_sc(code, type == 3)))
            r = k->vk;
        break;
    case 2:                             /* (letters as capitals, as Windows; a host's letter: its Shift level) */
        if ((h = hkey_vk(code)) && h->ch[0])
            r = lower_letter(h->ch[0], h->ch[1]) ? h->ch[1] : h->ch[0];
        else if ((k = uskey_vk(code)) && k->ch)
            r = k->ch >= 'a' && k->ch <= 'z' ? k->ch - 32 : k->ch;
        break;
    }
    done_value(c, r);
}

/* NtUserPaintDesktop(hdc) */
void nt_user_paint_desktop(struct call *c)
{
    done_value(c, gdi_paint_desktop(arg(c, 0)));
}

/* NtUserSetShellWindowEx(shell window, its list view): the desktop's shell (GetShellWindow, as user32 reads it
   from DESKTOPINFO); refused while another lives */
void nt_user_set_shell_window_ex(struct call *c)
{
    uint64_t h = arg(c, 0), old = A64(desk_info + W32K_DESKTOPINFO_hShellWindow);
    uint32_t w = h ? wnd_of(h) : 0;
    if (!w || (old && old != h && live_wnd(old))) {
        done_value(c, 0);
        return;
    }
    A64(desk_info + W32K_DESKTOPINFO_hShellWindow) = h;
    A64(desk_info + W32K_DESKTOPINFO_spwndShell) = SP(w);
    A64(desk_info + W32K_DESKTOPINFO_hProgmanWindow) = h;
    done_value(c, 1);
}

/* ---- window regions (SetWindowRgn): the window's shape, kept in window coordinates; WND.hrgnClip a region of
   the window's process, the same ---- */

#define NSHAPE 64
static struct shape {
    uint32_t w;                         /* (0: free) */
    struct rset *rs;
} shapes[NSHAPE];

static struct shape *shape_of(uint32_t w)
{
    for (int i = 0; i < NSHAPE; i++)
        if (shapes[i].w == w)
            return &shapes[i];
    return 0;
}

int win_shape(uint32_t w, const int32_t (**r)[4])
{
    struct shape *s = shape_of(w);
    if (!s)
        return -1;
    *r = (const int32_t (*)[4])s->rs->r;
    return s->rs->n;
}

/* the point (screen) in the window's shape (none: its rectangle) */
static int in_window(uint32_t w, int32_t sx, int32_t sy)
{
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
    if (!in_rect(rw, sx, sy))
        return 0;
    struct shape *s = shape_of(w);
    return !s || rs_has(s->rs, sx - rw[0], sy - rw[1]);
}

/* WND.hrgnClip made the shape (window coordinates, as ReactOS keeps it: user32's GetWindowRgn copies it as is) */
static void shape_sync(uint32_t w)
{
    struct shape *s = shape_of(w);
    uint64_t h = A64(WND(w, hrgnClip));
    if (!s) {
        if (h)
            gdi_region_drop(h);
        A64(WND(w, hrgnClip)) = 0;
        return;
    }
    struct rset *on = rs_copy(s->rs);
    if (!on)
        return;
    if (h) {                            /* (replaced; the set taken either way) */
        if (!gdi_region_replace(h, on))
            A64(WND(w, hrgnClip)) = 0;
        return;
    }
    struct gthr *t = thread_of(w);
    if (t)
        A64(WND(w, hrgnClip)) = gdi_region_new(t->pid, on);
    else
        rs_free(on);
}

static void shape_gone(uint32_t w)
{
    struct shape *s = shape_of(w);
    if (s) {
        rs_free(s->rs);
        s->w = 0;
    }
    if (A64(WND(w, hrgnClip)))
        gdi_region_drop(A64(WND(w, hrgnClip)));
    A64(WND(w, hrgnClip)) = 0;
}

/* NtUserWindowFromPoint(x, y): the deepest visible window at the screen point (shapes kept to; Z order) */
void nt_user_window_from_point(struct call *c)
{
    int32_t x = (int32_t)arg(c, 0), y = (int32_t)arg(c, 1);
    uint32_t f = 0;
    for (uint64_t ch = A64(WND(desk_wnd, spwndChild)); ch && !f; ch = A64(WND(OFF(ch), spwndNext))) {
        uint32_t t = OFF(ch);
        if ((A32(WND(t, style)) & WS_VISIBLE) && in_window(t, x, y))
            f = window_at(t, x, y);
    }
    done_value(c, f ? hwnd_of(f) : 0);
}

/* NtUserChildWindowFromPointEx(parent, x, y, CWP_ flags): the child at the point (the parent's client
   coordinates; skipping invisible 1, disabled 2, WS_EX_TRANSPARENT 4 ones), else the parent; outside it 0 */
void nt_user_child_window_from_point_ex(struct call *c)
{
    uint32_t p = arg(c, 0) ? wnd_of(arg(c, 0)) : 0;
    uint32_t fl = (uint32_t)arg(c, 3);
    if (!p) {
        done_value(c, 0);
        return;
    }
    int32_t *rcl = (int32_t *)AREA(WND(p, rcClient));
    int32_t sx = rcl[0] + (int32_t)arg(c, 1), sy = rcl[1] + (int32_t)arg(c, 2);
    if (p != desk_wnd && !in_rect(rcl, sx, sy)) {
        done_value(c, 0);
        return;
    }
    for (uint64_t ch = A64(WND(p, spwndChild)); ch; ch = A64(WND(OFF(ch), spwndNext))) {
        uint32_t w = OFF(ch), st = A32(WND(w, style));
        if (((fl & 1) && !(st & WS_VISIBLE)) || ((fl & 2) && (st & 0x08000000u /* WS_DISABLED */)) ||
            ((fl & 4) && (A32(WND(w, ExStyle)) & 0x20 /* WS_EX_TRANSPARENT */)))
            continue;
        if (in_window(w, sx, sy)) {
            done_value(c, hwnd_of(w));
            return;
        }
    }
    done_value(c, hwnd_of(p));
}

/* NtUserSetWindowRgn(hwnd, hrgn, redraw): the window's shape that region (window coordinates; 0: none); the
   region the system's then (user32 deletes the caller's handle) */
void nt_user_set_window_rgn(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    uint64_t h = arg(c, 1);
    struct rset *rs = w && h ? gdi_region_rects(h) : 0;
    if (!w || (h && !rs)) {
        set_last_error(c, w ? 87 : ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    struct shape *s = shape_of(w);
    for (int i = 0; i < NSHAPE && rs && !s; i++)
        if (!shapes[i].w)
            s = &shapes[i];
    if (rs && !s) {
        rs_free(rs);
        set_last_error(c, 8);           /* ERROR_NOT_ENOUGH_MEMORY */
        done_value(c, 0);
        return;
    }
    if (rs) {
        if (s->w)
            rs_free(s->rs);
        s->w = w, s->rs = rs;           /* (the caller's region: user32 deletes it once this succeeds) */
    } else if (s) {
        rs_free(s->rs);
        s->w = 0;
    }
    shape_sync(w);
    if (top_level(w) == w)
        display_shape(w);
    if (arg(c, 2) && visible(w)) {
        invalidate_tree(w, 0);
        frames_dirty(w, 0);
    }
    done_value(c, 1);
}

/* NtUserGetKeyNameText(lParam (scan code bits 16-23, extended 24, "don't care" 25), buffer, chars): the US
   layout's key names (kbdus's), else the key's character, capital; its length */
static const struct { uint16_t sc; const char *name; } key_names[] = {
    { 0x01, "Esc" }, { 0x0e, "Backspace" }, { 0x0f, "Tab" }, { 0x1c, "Enter" }, { 0x1d, "Ctrl" }, { 0x2a, "Shift" },
    { 0x36, "Right Shift" }, { 0x37, "Num *" }, { 0x38, "Alt" }, { 0x39, "Space" }, { 0x3a, "Caps Lock" },
    { 0x3b, "F1" }, { 0x3c, "F2" }, { 0x3d, "F3" }, { 0x3e, "F4" }, { 0x3f, "F5" }, { 0x40, "F6" }, { 0x41, "F7" },
    { 0x42, "F8" }, { 0x43, "F9" }, { 0x44, "F10" }, { 0x45, "Pause" }, { 0x46, "Scroll Lock" }, { 0x47, "Num 7" },
    { 0x48, "Num 8" }, { 0x49, "Num 9" }, { 0x4a, "Num -" }, { 0x4b, "Num 4" }, { 0x4c, "Num 5" }, { 0x4d, "Num 6" },
    { 0x4e, "Num +" }, { 0x4f, "Num 1" }, { 0x50, "Num 2" }, { 0x51, "Num 3" }, { 0x52, "Num 0" }, { 0x53, "Num Del" },
    { 0x54, "Sys Req" }, { 0x57, "F11" }, { 0x58, "F12" }, { 0x7c, "F13" },
    { 0x11c, "Num Enter" }, { 0x11d, "Right Ctrl" }, { 0x135, "Num /" }, { 0x137, "Prnt Scrn" }, { 0x138, "Right Alt" },
    { 0x145, "Num Lock" }, { 0x146, "Break" }, { 0x147, "Home" }, { 0x148, "Up" }, { 0x149, "Page Up" },
    { 0x14b, "Left" }, { 0x14c, "Center" }, { 0x14d, "Right" }, { 0x14f, "End" }, { 0x150, "Down" },
    { 0x151, "Page Down" }, { 0x152, "Insert" }, { 0x153, "Delete" }, { 0x154, "Windows" }, { 0x156, "Help" },
    { 0x15b, "Left Windows" }, { 0x15c, "Right Windows" }, { 0x15d, "Application" },
};

void nt_user_get_key_name_text(struct call *c)
{
    uint32_t lp = (uint32_t)arg(c, 0), sc = (lp >> 16) & 0xFF, ext = (lp >> 24) & 1;
    int n = (int)arg(c, 2);
    if (n < 1 || !arg(c, 1)) {
        done_value(c, 0);
        return;
    }
    if (lp & (1u << 25)) {              /* (don't care: no left or right) */
        if (sc == 0x36 && !ext)
            sc = 0x2A;
        else if (sc == 0x1D || sc == 0x38)
            ext = 0;
    }
    uint32_t key = sc | ext << 8;
    const char *name = 0;
    char one[2] = { 0, 0 };
    for (size_t i = 0; i < sizeof key_names / sizeof key_names[0] && !name; i++)
        if (key_names[i].sc == key)
            name = key_names[i].name;
    if (!name) {
        const struct uskey *k = uskey_sc(key, 0);
        if (k && k->ch && k->ch >= 0x20) {
            one[0] = (char)(k->ch >= 'a' && k->ch <= 'z' ? k->ch - 32 : k->ch);
            name = one;
        }
    }
    if (!name) {
        done_value(c, 0);
        return;
    }
    uint16_t w[64];
    int len = (int)strlen(name);
    if (len > n - 1)
        len = n - 1;
    for (int i = 0; i < len; i++)
        w[i] = (uint8_t)name[i];
    w[len] = 0;
    done_value(c, poke(c->q.pid, arg(c, 1), w, (size_t)(len + 1) * 2) ? 0 : len);
}

/* NtUserEnumDisplayDevices(device (0: the adapters), number, DISPLAY_DEVICEW *, flags): one adapter, the
   primary, with one monitor */
void nt_user_enum_display_devices(struct call *c)
{
    uint8_t dd[840];
    uint32_t cb = 0;
    if (peek(c->q.pid, arg(c, 2), &cb, 4)) {
        done_value(c, 0);
        return;
    }
    struct { uint16_t len, max; uint32_t pad; uint64_t buf; } us = { 0 };
    if (arg(c, 0))
        peek(c->q.pid, arg(c, 0), &us, sizeof us);
    uint32_t num = (uint32_t)arg(c, 1);
    if (num) {
        done_value(c, 0);
        return;
    }
    const char *name, *str, *id;
    uint32_t flags;
    if (!us.len) {
        name = "\\\\.\\DISPLAY1", str = "NOT display", id = "NOT\\DISPLAY", flags = 1 | 4;   /* ATTACHED_TO_DESKTOP, PRIMARY */
    } else {
        uint16_t d[32] = { 0 };
        int l = us.len / 2 < 31 ? us.len / 2 : 31;
        char a[32];
        peek(c->q.pid, us.buf, d, (size_t)l * 2);
        for (int i = 0; i < l; i++)
            a[i] = (char)d[i];
        a[l] = 0;
        if (strcasecmp(a, "\\\\.\\DISPLAY1")) {
            done_value(c, 0);
            return;
        }
        name = "\\\\.\\DISPLAY1\\Monitor0", str = "Default Monitor", id = "MONITOR\\Default_Monitor", flags = 1 | 2;
    }
    memset(dd, 0, sizeof dd);
    *(uint32_t *)dd = sizeof dd;
    for (int i = 0; name[i] && i < 31; i++)
        ((uint16_t *)(dd + 4))[i] = (uint8_t)name[i];
    for (int i = 0; str[i] && i < 127; i++)
        ((uint16_t *)(dd + 68))[i] = (uint8_t)str[i];
    *(uint32_t *)(dd + 324) = flags;
    for (int i = 0; id[i] && i < 127; i++)
        ((uint16_t *)(dd + 328))[i] = (uint8_t)id[i];
    if (cb > sizeof dd)
        cb = sizeof dd;
    if (cb)
        *(uint32_t *)dd = cb;
    done_value(c, !cb || !poke(c->q.pid, arg(c, 2), dd, cb));
}

/* the character vk types with this key state (0: none) */
static uint32_t us_char(uint32_t vk, const uint8_t *ks);

/* the character a key types (the host's keymap first): Shift, Caps Lock, AltGr (Ctrl+Alt), Ctrl's control
   characters as US English's */
static uint32_t typed_char(uint32_t vk, const uint8_t *ks)
{
    const struct hkey *h = hkey_vk(vk);
    if (!h)
        return us_char(vk, ks);
    int shift = (ks[0x10] & 0x80) != 0, caps = ks[0x14] & 1, ctrl = (ks[0x11] & 0x80) != 0, alt = (ks[0x12] & 0x80) != 0;
    if (ctrl && !alt) {                 /* (Ctrl+letter: its control character, by the VK as Windows) */
        if (vk >= 'A' && vk <= 'Z')
            return vk - 'A' + 1;
        return us_char(vk, ks);
    }
    if (alt && !ctrl)
        return 0;
    int base = ctrl && alt ? 2 : 0;
    uint32_t c0 = h->ch[base], c1 = h->ch[base + 1];
    int up = shift;
    if (caps && lower_letter(c0, c1))
        up = !up;
    return up && c1 ? c1 : c0;
}

static uint32_t us_char(uint32_t vk, const uint8_t *ks)
{
    const struct uskey *k = uskey_vk(vk);
    if (!k || !k->ch)
        return 0;
    int shift = (ks[0x10] & 0x80) != 0, caps = ks[0x14] & 1, ctrl = (ks[0x11] & 0x80) != 0, alt = (ks[0x12] & 0x80) != 0;
    if (ctrl && alt)                    /* (AltGr: nothing on this layout) */
        return 0;
    if (vk >= 0x60 && vk <= 0x69 && !(ks[0x90] & 1))
        return 0;                       /* (the keypad's digits only with Num Lock) */
    if (ctrl) {
        if (k->ch >= 'a' && k->ch <= 'z')
            return k->ch - 'a' + 1;
        switch (k->ch) {
        case '[': return 0x1B;
        case '\\': return 0x1C;
        case ']': return 0x1D;
        case ' ': return ' ';
        case '\r': return '\n';
        case '\b': return 0x7F;
        case 0x1B: return 0x1B;
        }
        return 0;
    }
    int up = shift;
    if (k->ch >= 'a' && k->ch <= 'z' && caps)
        up = !up;
    return up && k->sh ? k->sh : k->ch;
}

/* NtUserToUnicodeEx(vk, scan, BYTE state[256], buffer, chars, flags, hkl): the characters typed (1), 0 none;
   a key going up (scan's 0x8000) types none */
void nt_user_to_unicode_ex(struct call *c)
{
    uint8_t ks[256];
    if (!arg(c, 2) || peek(c->q.pid, arg(c, 2), ks, 256)) {
        done_value(c, 0);
        return;
    }
    uint32_t ch = ((uint32_t)arg(c, 1) & 0x8000) ? 0 : typed_char((uint32_t)arg(c, 0) & 0xFF, ks);
    int n = (int)arg(c, 4);
    if (!ch || n < 1) {
        done_value(c, 0);
        return;
    }
    uint16_t out[2] = { (uint16_t)ch, 0 };
    done_value(c, poke(c->q.pid, arg(c, 3), out, n >= 2 ? 4 : 2) ? 0 : 1);
}

/* NtUserVkKeyScanEx(char, hkl, use hkl): vk and the shift state (1 shift, 2 ctrl) that type it; -1 none */
void nt_user_vk_key_scan_ex(struct call *c)
{
    uint32_t ch = (uint32_t)arg(c, 0) & 0xFFFF;
    int l;
    const struct hkey *h = hkey_char(ch, &l);
    if (h) {                            /* (the host's: Shift 1, AltGr as Ctrl+Alt 6) */
        static const uint16_t lv[4] = { 0, 0x100, 0x600, 0x700 };
        done_value(c, lv[l] | h->vk);
        return;
    }
    for (size_t i = 0; i < NUSKEYS; i++) {
        if (uskeys[i].ch == ch) {
            done_value(c, uskeys[i].vk);
            return;
        }
        if (uskeys[i].sh == ch && uskeys[i].sh != uskeys[i].ch) {
            done_value(c, 0x100u | uskeys[i].vk);
            return;
        }
    }
    if (ch >= 1 && ch <= 26) {          /* (control characters: ctrl and the letter) */
        done_value(c, 0x200u | (0x40 + ch));
        return;
    }
    done_value(c, (uint64_t)(int64_t)(int16_t)-1);
}

/* NtUserActivateKeyboardLayout(hkl, flags): the one before; not switched (the host switches: its own way, the
   owner's choice, 2026-12-07), so the one now; 0 for a layout the host has not */
void nt_user_activate_keyboard_layout(struct call *c)
{
    uint64_t h = arg(c, 0);
    int known = h == 0 || h == 1;       /* (HKL_PREV, HKL_NEXT) */
    for (int i = 0; i < kl_n; i++)
        known |= (kl_hkl[i] & 0xFFFFFFFF) == (h & 0xFFFFFFFF) || (h <= 0xFFFF && (kl_hkl[i] & 0xFFFF) == h);
    done_value(c, known ? kl_hkl[kl_cur] : 0);
}

/* NtUserGetKeyboardLayoutList(count, HKL *): the host's layouts (count 0: how many) */
void nt_user_get_keyboard_layout_list(struct call *c)
{
    uint32_t n = (uint32_t)arg(c, 0);
    if (!n || !arg(c, 1)) {
        done_value(c, (uint64_t)kl_n);
        return;
    }
    if (n > (uint32_t)kl_n)
        n = (uint32_t)kl_n;
    done_value(c, poke(c->q.pid, arg(c, 1), kl_hkl, n * 8) ? 0 : n);
}

/* NtUserGetKeyboardLayoutName(UNICODE_STRING *): the active one's KLID ("00000407"), 8 hex digits and a 0 */
void nt_user_get_keyboard_layout_name(struct call *c)
{
    struct { uint16_t len, max; uint32_t pad; uint64_t buf; } u;
    if (peek(c->q.pid, arg(c, 0), &u, sizeof u) || u.max < 18 || !u.buf) {
        done_value(c, 0);
        return;
    }
    char a[16];
    uint16_t w[9];
    snprintf(a, sizeof a, "%08X", (unsigned)(kl_hkl[kl_cur] & 0xFFFF));
    for (int i = 0; i < 9; i++)
        w[i] = (uint8_t)a[i];
    u.len = 16;
    done_value(c, !poke(c->q.pid, u.buf, w, sizeof w) && !poke(c->q.pid, arg(c, 0), &u, 4));
}

/* NtUserGetKeyState(vk), NtUserGetAsyncKeyState(vk): SHORT, the top bit down (and the low, toggled) */
void nt_user_get_key_state(struct call *c)
{
    uint8_t k = keys[(uint32_t)arg(c, 0) & 0xFF];
    done_value(c, (uint64_t)(int64_t)(int16_t)(((k & 0x80) ? 0xFF80 : 0) | (k & 1)));
}

/* NtUserGetKeyboardState(BYTE[256]), NtUserSetKeyboardState(BYTE[256]): all of them (one state for NOT's input, not
   yet the thread's own as messages are taken) */
void nt_user_get_keyboard_state(struct call *c)
{
    done_value(c, arg(c, 0) && !poke(c->q.pid, arg(c, 0), keys, 256));
}

void nt_user_set_keyboard_state(struct call *c)
{
    uint8_t k[256];
    if (!arg(c, 0) || peek(c->q.pid, arg(c, 0), k, 256)) {
        done_value(c, 0);
        return;
    }
    memcpy(keys, k, 256);
    done_value(c, 1);
}

void nt_user_get_async_key_state(struct call *c)
{
    uint8_t k = keys[(uint32_t)arg(c, 0) & 0xFF];
    done_value(c, (uint64_t)(int64_t)(int16_t)((k & 0x80) ? 0x8000 : 0));
}

/* NtUserSetCapture(hwnd): the pointer's, the old one returned */
/* the mouse messages still queued in w's thread made w's (client ones, its coordinates): as if routed when
   taken, as Windows routes them; a loop that captures after a button went down gets the moves since */
static void capture_requeue(uint32_t w)
{
    struct gthr *t = thread_of(w);
    if (!t)
        return;
    int32_t *rcl = (int32_t *)AREA(WND(w, rcClient));
    for (struct qmsg *m = t->posted; m; m = m->next) {
        int nc = m->msg >= 0x00A0 && m->msg <= 0x00A9, cl = m->msg >= 0x0200 && m->msg <= 0x0209;
        uint32_t from = (nc || cl) ? live_wnd(m->hwnd) : 0;
        if (!from || (from == w && cl))
            continue;
        int32_t x = (int16_t)(m->lp & 0xFFFF), y = (int16_t)(m->lp >> 16 & 0xFFFF);
        if (cl) {                       /* (client coordinates of the window it was for: the screen's) */
            int32_t *fc = (int32_t *)AREA(WND(from, rcClient));
            x += fc[0], y += fc[1];
        }
        m->hwnd = hwnd_of(w);
        if (nc) {
            m->msg += 0x0160;           /* WM_NCMOUSEMOVE..WM_NCMBUTTONDBLCLK -> WM_MOUSEMOVE..WM_MBUTTONDBLCLK */
            m->wp = (uint64_t)mk_state();
        }
        m->lp = (uint64_t)(uint16_t)(x - rcl[0]) | (uint64_t)(uint16_t)(y - rcl[1]) << 16;
    }
}

void nt_user_set_capture(struct call *c)
{
    uint64_t old = capture_wnd ? hwnd_of(capture_wnd) : 0;
    capture_wnd = live_wnd(arg(c, 0));
    capture_set = capture_wnd != 0;
    if (capture_wnd)
        capture_requeue(capture_wnd);
    done_value(c, old);
}

/* WH_CBT before a change the hook may refuse (nonzero: not done, the call's refusal value): HCBT_SETFOCUS then
   HCBT_ACTIVATE (SetFocus into another top-level window), HCBT_ACTIVATE (SetActiveWindow,
   SetForegroundWindow), HCBT_MINMAX (ShowWindow's minimize, maximize, restore) */
struct cbtgo {
    int kind, stage;
    uint32_t w, cmd;
    int dwp;
    uint64_t result_at, value;
};

static void cbt_back(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct cbtgo *g = state;
    if (!status && hook_result(res, len)) {     /* (refused) */
        callback_finish(c, g->kind == CBT_MINMAX ? g->value : 0);
        return;
    }
    cbt_go(c, g);
}

/* g's next hook, or (all passed) the change itself; g freed */
static void cbt_go(struct call *c, struct cbtgo *g)
{
    uint32_t w = g->w && live_wnd(hwnd_of(g->w)) ? g->w : 0;
    if (g->w && !w) {                   /* (gone meanwhile) */
        callback_finish(c, 0);
        return;
    }
    if (g->stage == 0) {
        g->stage = 1;
        if (g->kind == CBT_FOCUS && w != focus_wnd &&
            hook_first(c, WH_CBT, HCBT_SETFOCUS, w ? hwnd_of(w) : 0, focus_wnd ? hwnd_of(focus_wnd) : 0, 0, 0, 0, cbt_back, g))
            return;
        if (g->kind == CBT_MINMAX && hook_first(c, WH_CBT, HCBT_MINMAX, hwnd_of(w), g->cmd, 0, 0, 0, cbt_back, g))
            return;
    }
    if (g->stage == 1) {
        g->stage = 2;
        uint32_t tl = w ? top_level(w) : 0;
        int act = g->kind == CBT_FOCUS ? w && tl != active_wnd && (A32(WND(tl, style)) & WS_CAPTION) == WS_CAPTION
                : g->kind == CBT_ACTIVE || g->kind == CBT_FOREGROUND ? w && tl != active_wnd : 0;
        uint64_t cas[2] = { 0, active_wnd ? hwnd_of(active_wnd) : 0 };     /* CBTACTIVATESTRUCT: fMouse, hWndActive */
        if (act && hook_first(c, WH_CBT, HCBT_ACTIVATE, hwnd_of(tl), 0, 1, cas, sizeof cas, cbt_back, g))
            return;
    }
    struct cbtgo x = *g;
    if (callback_running(c) && callback_state(c) == g)
        callback_state_drop(c);
    else
        free(g);
    switch (x.kind) {
    case CBT_FOCUS:
        focus_begin(c, w, x.dwp, x.result_at);
        break;
    case CBT_ACTIVE:
        if (w)
            activate(top_level(w));
        callback_finish(c, x.value);
        break;
    case CBT_FOREGROUND:
        activate(top_level(w));
        callback_finish(c, 1);
        break;
    default:
        show_cmd_go(c, w, x.cmd, x.value);
    }
}

static void cbt_begin(struct call *c, int kind, uint32_t w, uint32_t cmd, int dwp, uint64_t result_at, uint64_t value)
{
    struct cbtgo *g = calloc(1, sizeof *g);
    if (!g) {
        callback_finish(c, 0);
        return;
    }
    g->kind = kind, g->w = w, g->cmd = cmd, g->dwp = dwp, g->result_at = result_at, g->value = value;
    cbt_go(c, g);
}

/* NtUserSetFocus(hwnd): the keyboard's (WM_KILLFOCUS to the old one, WM_SETFOCUS to it, when the caller's), the old one */
struct focusing { uint32_t old, w; uint64_t old_h, result_at; int step, called, dwp; };

static void focus_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status);

static void focus_step(struct call *c, struct focusing *s)
{
    struct gthr *t = gui_thread(c);
    for (;;) {
        int step = s->step++;
        if (step == 0 && s->old && live_wnd(hwnd_of(s->old)) && thread_of(s->old) == t) {
            s->called = 1;
            wnd_call(c, s->old, 0x0008 /* WM_KILLFOCUS */, s->w ? hwnd_of(s->w) : 0, 0, 0, -1, focus_next, s);
            return;
        }
        if (step == 1 && s->w && live_wnd(hwnd_of(s->w)) && thread_of(s->w) == t) {
            s->called = 1;
            wnd_call(c, s->w, 0x0007 /* WM_SETFOCUS */, s->old_h, 0, 0, -1, focus_next, s);
            return;
        }
        if (step >= 1)
            break;
    }
    uint64_t r = s->old_h;
    if (s->dwp) {                       /* (DefWindowProc's: its result 0, the call's 1) */
        uint64_t zero = 0;
        if (s->result_at)
            poke_lr(c->q.pid, s->result_at, &zero);
        r = 1;
    }
    if (!s->called)                     /* (else within a callback chain: s freed with its end) */
        free(s);
    callback_finish(c, r);
}

static void focus_next(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    cbwnd_clear(c);
    focus_step(c, state);
}

static void focus_begin(struct call *c, uint32_t w, int dwp, uint64_t result_at)
{
    struct focusing *s = calloc(1, sizeof *s);
    if (!s) {
        callback_finish(c, 0);
        return;
    }
    s->dwp = dwp;
    s->result_at = result_at;
    if (w && focus_wnd == w) {          /* (has it: nothing sent, it the old one; as win32k's co_UserSetFocus: a
                                           WM_SETFOCUS handler setting the focus to itself again, explorer's) */
        s->old_h = hwnd_of(w);
        focus_step(c, s);
        return;
    }
    s->old = focus_wnd;
    s->old_h = focus_wnd ? hwnd_of(focus_wnd) : 0;
    s->w = w;
    focus_wnd = w;
    if (w && top_level(w) != active_wnd && (A32(WND(top_level(w), style)) & WS_CAPTION) == WS_CAPTION)
        activate(top_level(w));
    focus_step(c, s);
}

void nt_user_set_focus(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    if (arg(c, 0) && !w) {
        done_value(c, 0);
        return;
    }
    cbt_begin(c, CBT_FOCUS, w, 0, 0, 0, 0);
}

/* NtUserSetActiveWindow(hwnd): the old one (the caller's thread's) */
void nt_user_set_active_window(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    uint64_t old = thread_wnd(gui_thread(c), active_wnd);
    cbt_begin(c, CBT_ACTIVE, w, 0, 0, 0, old);
}

/* NtUserGetForegroundWindow: the active one, whoever's */
void nt_user_get_foreground_window(struct call *c)
{
    done_value(c, active_wnd ? hwnd_of(active_wnd) : 0);
}

/* the window state for NtUserGetThreadState: focus, active, capture (the caller's thread's, else 0) */
static uint64_t thread_wnd(struct gthr *t, uint32_t w)
{
    return w && live_wnd(hwnd_of(w)) && thread_of(w) == t ? hwnd_of(w) : 0;
}

/* NtUserGetGUIThreadInfo(thread id (0: the foreground thread), GUITHREADINFO *): its active, focus, capture
   windows, its caret (GUI_CARETBLINKING shown). Menu and move-size modes: not told (0). */
void nt_user_get_gui_thread_info(struct call *c)
{
    uint8_t g[72];
    uint32_t id = (uint32_t)arg(c, 0);
    if (peek(c->q.pid, arg(c, 1), g, 4) || *(uint32_t *)g != sizeof g) {
        set_last_error(c, 87);          /* ERROR_INVALID_PARAMETER */
        done_value(c, 0);
        return;
    }
    struct gthr *t = 0;
    if (id) {
        for (int i = 0; i < NGTHR && !t; i++)
            if (gthr[i].pid && NT_ID(gthr[i].tid) == id)
                t = &gthr[i];
    } else
        t = active_wnd ? thread_of(active_wnd) : 0;
    if (!t) {
        set_last_error(c, 5);           /* ERROR_ACCESS_DENIED, as win32k */
        done_value(c, 0);
        return;
    }
    memset(g + 4, 0, sizeof g - 4);
    uint64_t caret = t->caret.hwnd && live_wnd(t->caret.hwnd) ? t->caret.hwnd : 0;
    *(uint32_t *)(g + 4) = caret && !t->caret.hidden ? 1u /* GUI_CARETBLINKING */ : 0;
    *(uint64_t *)(g + 8) = thread_wnd(t, active_wnd);
    *(uint64_t *)(g + 16) = thread_wnd(t, focus_wnd);
    *(uint64_t *)(g + 24) = capture_set ? thread_wnd(t, capture_wnd) : 0;
    *(uint64_t *)(g + 48) = caret;
    if (caret)
        memcpy(g + 56, t->caret.r, 16);
    done_value(c, !poke(c->q.pid, arg(c, 1), g, sizeof g));
}

/* NtUserGetCursorInfo(CURSORINFO *): shown, the cursor, the pointer's screen point */
void nt_user_get_cursor_info(struct call *c)
{
    uint8_t ci[24];
    if (peek(c->q.pid, arg(c, 0), ci, 4)) {
        done_value(c, 0);
        return;
    }
    *(uint32_t *)(ci + 4) = 1;          /* CURSOR_SHOWING */
    *(uint64_t *)(ci + 8) = cursor_current();
    memcpy(ci + 16, AREA(OFF_SI + W32K_SERVERINFO_ptCursor), 8);
    done_value(c, !poke(c->q.pid, arg(c, 0), ci, sizeof ci));
}

/* NtUserClipCursor(rect or 0), NtUserGetClipCursor(rect): the rectangle kept, cut to the screen (0: the whole
   screen), and given back. Kept only: the host's pointer is the host desktop's, not confined (0152: SDL asks) */
static int32_t clip_r[4];
static int clip_set;

void nt_user_clip_cursor(struct call *c)
{
    int32_t r[4];
    if (!arg(c, 0)) {
        clip_set = 0;
        done_value(c, 1);
        return;
    }
    if (peek(c->q.pid, arg(c, 0), r, sizeof r)) {
        set_last_error(c, 998);   /* ERROR_NOACCESS */
        done_value(c, 0);
        return;
    }
    clip_r[0] = r[0] > 0 ? r[0] : 0, clip_r[1] = r[1] > 0 ? r[1] : 0;
    clip_r[2] = r[2] < met(0) ? r[2] : met(0), clip_r[3] = r[3] < met(1) ? r[3] : met(1);
    clip_set = clip_r[2] > clip_r[0] && clip_r[3] > clip_r[1];
    done_value(c, 1);
}

void nt_user_get_clip_cursor(struct call *c)
{
    int32_t r[4] = { 0, 0, met(0), met(1) };
    if (clip_set)
        memcpy(r, clip_r, sizeof r);
    if (!arg(c, 0) || poke(c->q.pid, arg(c, 0), r, sizeof r)) {
        set_last_error(c, 998);   /* ERROR_NOACCESS */
        done_value(c, 0);
        return;
    }
    done_value(c, 1);
}

/* NtUserGetDoubleClickTime(): the 500 ms clicks pair within */
void nt_user_get_double_click_time(struct call *c)
{
    done_value(c, 500);
}

/* NtUserCallNoParam(routine): GetMessagePos (the pointer's last screen point), ReleaseCapture */

void nt_user_call_no_param(struct call *c)
{
    uint32_t r = (uint32_t)arg(c, 0);
    if (r == W32K_NOPARAM_ROUTINE_CREATEMENU || r == W32K_NOPARAM_ROUTINE_CREATEMENUPOPUP) {
        nt_user_create_menu(c, r == W32K_NOPARAM_ROUTINE_CREATEMENUPOPUP);
        return;
    }
    if (r == 9) {                       /* NOPARAM_ROUTINE_GETMSESSAGEPOS */
        done_value(c, (uint64_t)(uint16_t)last_sx | (uint64_t)(uint16_t)last_sy << 16);
        return;
    }
    if (r == W32K_NOPARAM_ROUTINE_DESTROY_CARET) {
        done_value(c, caret_destroy(c));
        return;
    }
    if (r == 3) {                       /* NOPARAM_ROUTINE_MSQCLEARWAKEMASK: MsgWaitForMultipleObjects done waiting */
        struct gthr *t = gui_thread(c);
        if (t && t->wake_o) {
            t->wake_mask = 0;
            wake_check(t);
        }
        done_value(c, 0);
        return;
    }
    if (r == 13) {                      /* NOPARAM_ROUTINE_RELEASECAPTURE (WM_CAPTURECHANGED: later) */
        capture_wnd = 0;
        capture_set = 0;
        done_value(c, 1);
        return;
    }
    fprintf(stderr, "not: NtUserCallNoParam: %u not implemented\n", r);
    done_value(c, 0);
}

/* ---- the screen's work area (the display helper's: EWMH's _NET_WORKAREA), the pointer's position,
   SystemParametersInfo ---- */

static int32_t workarea[4];             /* l t r b; empty: the whole screen */

static void work_area(int32_t r[4])
{
    if (workarea[2] > workarea[0] && workarea[3] > workarea[1])
        memcpy(r, workarea, 16);
    else
        r[0] = r[1] = 0, r[2] = met(0), r[3] = met(1);
}

void win_workarea(const int32_t r[4])
{
    memcpy(workarea, r, 16);
}

/* NtUserCallTwoParam(a, b, routine) */
void nt_user_call_two_param(struct call *c)
{
    uint32_t routine = (uint32_t)arg(c, 2);
    if (routine == W32K_TWOPARAM_ROUTINE_ENABLEWINDOW) {
        uint32_t w = live_wnd(arg(c, 0));
        if (!w)
            done_value(c, 0);
        else
            enable_window(c, w, arg(c, 1) != 0);
        return;
    }
    if (routine == W32K_TWOPARAM_ROUTINE_SETCARETPOS) {
        done_value(c, caret_pos(c, (int32_t)arg(c, 0), (int32_t)arg(c, 1)));
        return;
    }
    if (routine == W32K_TWOPARAM_ROUTINE_SETCURSORPOS) {    /* (the helper moves the host's pointer) */
        last_sx = (int32_t)arg(c, 0), last_sy = (int32_t)arg(c, 1);
        memcpy(AREA(OFF_SI + W32K_SERVERINFO_ptCursor), &last_sx, 4);
        memcpy(AREA(OFF_SI + W32K_SERVERINFO_ptCursor) + 4, &last_sy, 4);
        display_warp(last_sx, last_sy);
        display_flush();
        done_value(c, 1);
        return;
    }
    fprintf(stderr, "not: NtUserCallTwoParam: routine %u not implemented\n", routine);
    done_value(c, 0);
}

/* a LOGFONTW of the system's face (NOT's UI face draws it: nt_font.c) */
static void spi_logfont(uint8_t lf[92], int32_t height, int32_t weight)
{
    memset(lf, 0, 92);
    *(int32_t *)lf = dpi_px(height);   /* (at 96 dpi: scaled to the host's) */
    *(int32_t *)(lf + 16) = weight;
    lf[23] = 1;                         /* DEFAULT_CHARSET */
    static const char face[] = "Tahoma";
    for (int i = 0; face[i]; i++)
        ((uint16_t *)(lf + 28))[i] = (uint16_t)face[i];
}

/* NtUserSystemParametersInfo(action, uiParam, pvParam, fWinIni): the SPI_GET*s programs ask, the SET*s taken
   (and not kept) */
void nt_user_system_parameters_info(struct call *c)
{
    uint32_t act = (uint32_t)arg(c, 0), ui = (uint32_t)arg(c, 1);
    uint64_t pv = arg(c, 2);
    static const struct { uint32_t act, value; } u32[] = {
        { 0x0001, 1 },    /* SPI_GETBEEP */
        { 0x0005, 1 },    /* SPI_GETBORDER */
        { 0x000A, 31 },   /* SPI_GETKEYBOARDSPEED */
        { 0x000E, 900 },  /* SPI_GETSCREENSAVETIMEOUT */
        { 0x0010, 0 },    /* SPI_GETSCREENSAVEACTIVE */
        { 0x0016, 1 },    /* SPI_GETKEYBOARDDELAY */
        { 0x0019, 1 },    /* SPI_GETICONTITLEWRAP */
        { 0x001B, 0 },    /* SPI_GETMENUDROPALIGNMENT */
        { 0x0026, 1 },    /* SPI_GETDRAGFULLWINDOWS */
        { 0x0038, 0 },    /* SPI_GETSHOWSOUNDS */
        { 0x0046, 0 },    /* SPI_GETSCREENREADER */
        { 0x004A, 1 },    /* SPI_GETFONTSMOOTHING */
        { 0x005F, 0 },    /* SPI_GETSNAPTODEFBUTTON */
        { 0x0062, 4 },    /* SPI_GETMOUSEHOVERWIDTH */
        { 0x0064, 4 },    /* SPI_GETMOUSEHOVERHEIGHT */
        { 0x0066, 400 },  /* SPI_GETMOUSEHOVERTIME */
        { 0x0068, 3 },    /* SPI_GETWHEELSCROLLLINES */
        { 0x006A, 400 },  /* SPI_GETMENUSHOWDELAY */
        { 0x006C, 3 },    /* SPI_GETWHEELSCROLLCHARS */
        { 0x005E, 0 },    /* SPI_GETMOUSETRAILS */
        { 0x0070, 10 },   /* SPI_GETMOUSESPEED */
        { 0x1000, 0 },    /* SPI_GETACTIVEWINDOWTRACKING */
        { 0x1002, 0 },    /* SPI_GETMENUANIMATION */
        { 0x1004, 0 },    /* SPI_GETCOMBOBOXANIMATION */
        { 0x1006, 0 },    /* SPI_GETLISTBOXSMOOTHSCROLLING */
        { 0x1008, 1 },    /* SPI_GETGRADIENTCAPTIONS */
        { 0x100A, 1 },    /* SPI_GETKEYBOARDCUES (mnemonics always underlined, as NOT's menus) */
        { 0x100E, 1 },    /* SPI_GETHOTTRACKING */
        { 0x1012, 0 },    /* SPI_GETMENUFADE */
        { 0x1014, 0 },    /* SPI_GETSELECTIONFADE */
        { 0x1016, 0 },    /* SPI_GETTOOLTIPANIMATION */
        { 0x1018, 0 },    /* SPI_GETTOOLTIPFADE */
        { 0x101A, 0 },    /* SPI_GETCURSORSHADOW */
        { 0x101C, 0 },    /* SPI_GETMOUSESONAR */
        { 0x101E, 0 },    /* SPI_GETMOUSECLICKLOCK */
        { 0x1020, 0 },    /* SPI_GETMOUSEVANISH */
        { 0x1022, 0 },    /* SPI_GETFLATMENU */
        { 0x1024, 0 },    /* SPI_GETDROPSHADOW */
        { 0x103E, 0 },    /* SPI_GETUIEFFECTS */
        { 0x1042, 0 },    /* SPI_GETCLIENTAREAANIMATION */
        { 0x2000, 200000 }, /* SPI_GETFOREGROUNDLOCKTIMEOUT */
        { 0x2006, 1 },    /* SPI_GETCARETWIDTH */
        { 0x200E, 1 },    /* SPI_GETFOCUSBORDERWIDTH */
        { 0x2010, 1 },    /* SPI_GETFOCUSBORDERHEIGHT */
        { 0x2016, 5 },    /* SPI_GETMESSAGEDURATION */
        { 0x2022, 5000 }, /* SPI_GETCARETTIMEOUT (Windows' default: 5 s; Firefox's) */
    };
    for (size_t i = 0; i < sizeof u32 / sizeof u32[0]; i++)
        if (u32[i].act == act) {
            done_value(c, pv && !poke(c->q.pid, pv, &u32[i].value, 4));
            return;
        }
    switch (act) {
    case 0x0059: {                      /* SPI_GETDEFAULTINPUTLANG: the first of the host's layouts (an HKL: pointer-sized,
                                           4 bytes for a 32-bit program; Far's) */
        uint64_t hkl = kl_hkl[0];
        done_value(c, pv && !poke(c->q.pid, pv, &hkl, c->wow ? 4 : 8));
        return;
    }
    case 0x0003: {                      /* SPI_GETMOUSE: Windows' defaults (thresholds 6 and 10, acceleration 1) */
        int32_t m[3] = { 6, 10, 1 };
        done_value(c, pv && !poke(c->q.pid, pv, m, sizeof m));
        return;
    }
    case 0x0030: {                      /* SPI_GETWORKAREA */
        int32_t r[4];
        work_area(r);
        done_value(c, pv && !poke(c->q.pid, pv, r, 16));
        return;
    }
    case 0x000D: case 0x0018: {         /* SPI_ICONHORIZONTALSPACING, SPI_ICONVERTICALSPACING: with a buffer, the
                                           spacing (SM_CX/CYICONSPACING); without, setting it: taken, unchanged */
        uint32_t v = A32(OFF_SI + W32K_SERVERINFO_aiSysMet + 4 * (act == 0x000D ? 38u : 39u));
        done_value(c, !pv || !poke(c->q.pid, pv, &v, 4));
        return;
    }
    case 0x002B: {                      /* SPI_GETMINIMIZEDMETRICS: Windows' defaults (160 wide, no gaps, ARW_HIDE) */
        uint32_t mm[5] = { 20, 160, 0, 0, 8 };
        done_value(c, pv && !poke(c->q.pid, pv, mm, sizeof mm));
        return;
    }
    case 0x0029: {                      /* SPI_GETNONCLIENTMETRICS (cbSize: the program's, Vista's 504 or 500) */
        uint32_t cb = 0;
        if (!pv || peek(c->q.pid, pv, &cb, 4) || cb < W32K_NONCLIENTMETRICSW_SIZE || cb > 512) {
            done_value(c, 0);
            return;
        }
        uint8_t m[512];
        memset(m, 0, sizeof m);
        *(uint32_t *)m = cb;
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iBorderWidth) = 1;
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iScrollWidth) = met(2);
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iScrollHeight) = met(3);
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iCaptionWidth) = met(30);
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iCaptionHeight) = met(4) - 1;
        spi_logfont(m + W32K_NONCLIENTMETRICSW_lfCaptionFont, -11, 700);
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iSmCaptionWidth) = met(52);
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iSmCaptionHeight) = met(51) - 1;
        spi_logfont(m + W32K_NONCLIENTMETRICSW_lfSmCaptionFont, -11, 700);
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iMenuWidth) = met(54);
        *(int32_t *)(m + W32K_NONCLIENTMETRICSW_iMenuHeight) = bar_height() - 1;
        spi_logfont(m + W32K_NONCLIENTMETRICSW_lfMenuFont, -11, 400);
        spi_logfont(m + W32K_NONCLIENTMETRICSW_lfStatusFont, -11, 400);
        spi_logfont(m + W32K_NONCLIENTMETRICSW_lfMessageFont, -11, 400);
        done_value(c, !poke(c->q.pid, pv, m, cb));
        return;
    }
    case 0x001F: {                      /* SPI_GETICONTITLELOGFONT */
        uint8_t lf[92];
        spi_logfont(lf, -11, 400);
        done_value(c, pv && !poke(c->q.pid, pv, lf, 92));
        return;
    }
    case 0x002D: {                      /* SPI_GETICONMETRICS: cbSize, spacing, wrap, its font */
        uint8_t im[108];
        uint32_t cb = 0;
        if (!pv || peek(c->q.pid, pv, &cb, 4) || cb != sizeof im) {
            done_value(c, 0);
            return;
        }
        memset(im, 0, sizeof im);
        *(uint32_t *)im = cb;
        *(int32_t *)(im + 4) = met(38), *(int32_t *)(im + 8) = met(39), *(int32_t *)(im + 12) = 1;
        spi_logfont(im + 16, -11, 400);
        done_value(c, !poke(c->q.pid, pv, im, sizeof im));
        return;
    }
    case 0x0042: {                      /* SPI_GETHIGHCONTRAST: off */
        uint32_t cb = 0, fl = 0;
        done_value(c, pv && !peek(c->q.pid, pv, &cb, 4) && cb >= 16 && !poke(c->q.pid, pv + 4, &fl, 4));
        return;
    }
    case 0x200A: case 0x200C: {         /* SPI_GETFONTSMOOTHINGTYPE: FE_FONTSMOOTHINGSTANDARD (NOT's glyphs are grey,
                                           no ClearType); SPI_GETFONTSMOOTHINGCONTRAST: Windows' default 1400 */
        uint32_t v = act == 0x200A ? 1 : 1400;
        done_value(c, pv && !poke(c->q.pid, pv, &v, 4));
        return;
    }
    case 0x0073: {                      /* SPI_GETDESKWALLPAPER: none */
        uint16_t z = 0;
        done_value(c, pv && ui && !poke(c->q.pid, pv, &z, 2));
        return;
    }
    }
    int set = act < 0x1000 ? (act & 1) == 0 || act == 0x002F /* SPI_SETWORKAREA */ : (act & 1) == 1;
    if (set) {                          /* (the SETs: below 0x1000 even, above odd; taken, not kept) */
        if (verbose)
            fprintf(stderr, "not: SystemParametersInfo %#x set: taken, not kept\n", act);
        done_value(c, 1);
        return;
    }
    fprintf(stderr, "not: SystemParametersInfo %#x not implemented\n", act);
    done_value(c, 0);
}

/* ---- the host's moves and sizes (a window manager's: the helper's BKM_CONFIGURE) ---- */

/* queued for the window's thread (a newer one replaces one still queued) */
void win_host_pos(uint64_t hwnd, const int32_t a[4])
{
    uint32_t w = live_wnd(hwnd);
    struct gthr *t = w ? thread_of(w) : 0;
    if (!t || a[2] <= 0 || a[3] <= 0)
        return;
    uint64_t wp = (uint64_t)(uint32_t)a[0] | (uint64_t)(uint32_t)a[1] << 32;
    uint64_t lp = (uint64_t)(uint32_t)a[2] | (uint64_t)(uint32_t)a[3] << 32;
    for (struct qmsg *m = t->posted; m; m = m->next)
        if (m->msg == NOT_MSG_HOSTPOS && m->hwnd == hwnd) {
            m->wp = wp, m->lp = lp;
            return;
        }
    post(w, NOT_MSG_HOSTPOS, wp, lp);
}

struct hostpos {
    struct winpos p;                    /* (first) */
    struct rq rq;
    uint64_t hwnd;
};

/* afterwards GetMessage/PeekMessage returns WM_NULL (nothing for the program to do) */
static void host_pos_done(struct call *c, struct winpos *p)
{
    struct hostpos *h = (struct hostpos *)p;
    restart(c, &h->rq, h);
}

/* SetWindowPos's sequence for it, in the thread (1: begun, the call held; 0: nothing to do, m freed either way) */
static int host_pos(struct call *c, struct qmsg *m, const struct rq *r)
{
    uint32_t w = m->msg == NOT_MSG_HOSTPOS ? live_wnd(m->hwnd) : 0;
    int32_t x = (int32_t)m->wp, y = (int32_t)(m->wp >> 32), cx = (int32_t)m->lp, cy = (int32_t)(m->lp >> 32);
    uint64_t hwnd = m->hwnd;
    free(m);
    if (!w || tracking || (A32(WND(w, style)) & WS_MINIMIZE))
        return 0;
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
    if (rw[0] == x && rw[1] == y && rw[2] - rw[0] == cx && rw[3] - rw[1] == cy)
        return 0;
    struct hostpos *h = calloc(1, sizeof *h);
    if (!h)
        return 0;
    h->p.w = w;
    h->p.x = x, h->p.y = y, h->p.cx = cx, h->p.cy = cy;   /* (a top-level window: screen coordinates) */
    h->p.flags = SWP_NOZORDER | SWP_NOACTIVATE;
    h->p.done = host_pos_done;
    h->rq = *r;
    h->hwnd = hwnd;
    winpos_run(c, &h->p);
    return 1;
}

/* ---- WM_SETCURSOR: sent before each mouse message (not under SetCapture's capture) in the thread that
   takes it; DefWindowProc's: a child's parent first, then the class's cursor in the client, the sizes on the
   borders, the arrow elsewhere ---- */

struct setcur { struct qmsg *m; struct rq rq; int moved; };   /* (moved: passed on by an HTTRANSPARENT) */

static void getmsg_done(struct call *c, uint64_t at, int bad, uint64_t ok_v, uint64_t bad_v, int removed);

/* the mouse message given at last (s freed with the callback's end) */
static void setcursor_give(struct call *c, struct setcur *s)
{
    int bad = msg_out(c, s->rq.at, s->m);
    free(s->m);
    s->m = 0;
    struct gthr *t = gui_thread(c);
    if (t)
        queue_bits(t);
    struct rq r = s->rq;
    if (callback_running(c) && callback_state(c) == s)
        callback_state_set(c, 0);       /* (frees s: what follows has its own state) */
    else
        free(s);
    getmsg_done(c, r.at, bad, 1, r.peek ? 0 : (uint64_t)-1, 1);
}

static void setcursor_sent(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct setcur *s = state;
    cbwnd_clear(c);
    setcursor_give(c, s);
}

static void setcursor_send(struct call *c, struct setcur *s);

/* WM_MOUSEACTIVATE's answer: MA_ACTIVATE 1 (0 too), MA_ACTIVATEANDEAT 2, MA_NOACTIVATE 3, MA_NOACTIVATEANDEAT 4;
   the top-level window activated (WA_CLICKACTIVE) unless WS_EX_NOACTIVATE; eaten: the button down dropped */
static void mact_sent(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct setcur *s = state;
    uint64_t ma = status ? 1 : cb_result(res, len);
    cbwnd_clear(c);
    uint32_t w = s->m ? live_wnd(s->m->hwnd) : 0, top = w ? top_level(w) : 0;
    int eat = ma == 2 || ma == 4;
    if (top && ma != 3 && ma != 4 && !(A32(WND(top, ExStyle)) & 0x08000000u /* WS_EX_NOACTIVATE */))
        activate_how(top, 2 /* WA_CLICKACTIVE */);
    if (!w || eat) {
        free(s->m);
        s->m = 0;
        restart(c, &s->rq, s);
        return;
    }
    setcursor_send(c, s);
}

static void setcursor_send(struct call *c, struct setcur *s)
{
    struct qmsg *m = s->m;
    int client = m->msg >= WM_MOUSEMOVE && m->msg <= 0x0209;
    uint32_t w = live_wnd(m->hwnd);
    uint64_t hit = client ? HTCLIENT : (uint16_t)m->wp;
    if (m->mact) {                      /* (a button down: WM_MOUSEACTIVATE first, the window not the active one) */
        m->mact = 0;
        uint32_t top = top_level(w);
        if (w != active_wnd && top && top != desk_wnd) {
            wnd_call(c, w, 0x0021 /* WM_MOUSEACTIVATE */, hwnd_of(top), hit | (uint64_t)(m->msg & 0xFFFF) << 16, 0, -1,
                     mact_sent, s);
            return;
        }
    }
    wnd_call(c, w, 0x0020, m->hwnd, hit | (uint64_t)(m->msg & 0xFFFF) << 16, 0, -1, setcursor_sent, s);
}

/* the window under w at a screen point, w itself left out (its siblings below it, else its parent): an
   HTTRANSPARENT's next (0: none) */
static uint32_t window_beneath(uint32_t w, int32_t sx, int32_t sy)
{
    uint64_t p = A64(WND(w, spwndParent));
    for (uint64_t ch = A64(WND(w, spwndNext)); ch; ch = A64(WND(OFF(ch), spwndNext))) {
        uint32_t o = OFF(ch);
        if ((A32(WND(o, style)) & WS_VISIBLE) && in_window(o, sx, sy))
            return window_at(o, sx, sy);
    }
    return p && OFF(p) != desk_wnd ? OFF(p) : 0;
}

/* a mouse message's form for a hit code: the client's (client coordinates) or the frame's (the code, the
   screen point); the button and kind kept */
static void mouse_retarget(struct qmsg *m, uint32_t w, int hit)
{
    int client = m->msg >= WM_MOUSEMOVE && m->msg <= 0x0209;
    uint32_t base = client ? m->msg - WM_MOUSEMOVE : m->msg - WM_NCMOUSEMOVE;   /* (the two ranges line up) */
    int32_t *rcl = (int32_t *)AREA(WND(w, rcClient));
    m->hwnd = hwnd_of(w);
    if (hit == HTCLIENT) {
        if (!client)
            m->wp = (uint64_t)mk_state();
        m->msg = WM_MOUSEMOVE + base;
        m->lp = (uint64_t)(uint16_t)(m->sx - rcl[0]) | (uint64_t)(uint16_t)(m->sy - rcl[1]) << 16;
    } else {
        m->msg = WM_NCMOUSEMOVE + base;
        m->wp = (uint64_t)(uint16_t)hit;
        m->lp = (uint64_t)(uint16_t)m->sx | (uint64_t)(uint16_t)m->sy << 16;
    }
}

static void hittest_sent(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct setcur *s = state;
    struct qmsg *m = s->m;
    int hit = status ? HTCLIENT : (int)(int16_t)cb_result(res, len);
    cbwnd_clear(c);
    uint32_t w = live_wnd(m->hwnd);
    for (int n = 0; w && hit == -1 /* HTTRANSPARENT */ && n < 32; n++) {
        uint32_t b = window_beneath(w, m->sx, m->sy);
        if (b && thread_of(b) != gui_thread(c)) {   /* (another thread's: it asks there) */
            struct qmsg *f = post(b, m->msg, m->wp, m->lp);
            if (f)
                f->input = m->input, f->mact = m->mact, f->hittest = f->has_pt = 1, f->sx = m->sx, f->sy = m->sy, f->hx = m->hx, f->hy = m->hy;
            b = 0;
        }
        if (!b) {                       /* (nothing of this thread's beneath: on to the next message) */
            free(m);
            s->m = 0;
            restart(c, &s->rq, s);
            return;
        }
        m->hwnd = hwnd_of(b);           /* (this thread's: asked in turn) */
        s->moved = 1;
        wnd_call(c, b, 0x0084 /* WM_NCHITTEST */, 0, (uint64_t)(uint16_t)m->sx | (uint64_t)(uint16_t)m->sy << 16, 0, -1,
                 hittest_sent, s);
        return;
    }
    if (w && hit != HTNOWHERE) {
        int client = m->msg >= WM_MOUSEMOVE && m->msg <= 0x0209;
        if (s->moved || (hit == HTCLIENT) != client || (!client && (int)(int16_t)m->wp != hit)) {
            if (hit == HTCLIENT && press.w == w)    /* (a frame press that the program calls its client's) */
                press.w = 0, drag.w = 0;
            mouse_retarget(m, w, hit);
            /* a frame's button pressed where NOT took it otherwise (a program's own HTCAPTION, say): what the
               move/size loop and the caption buttons look for; the button let go already: the drag's end */
            if (m->msg == WM_NCLBUTTONDOWN) {
                int32_t *rw = (int32_t *)AREA(WND(w, rcWindow));
                int held = (buttons & 1) != 0;
                press.w = held ? w : 0, press.hit = hit, press.wx = rw[0], press.wy = rw[1];
                press.sx = m->hx, press.sy = m->hy;
                if (hit == HTCAPTION || (hit >= HTLEFT && hit <= HTBOTTOMRIGHT)) {
                    drag.w = w, drag.hit = hit, drag.up = !held;
                    drag.sx = m->hx, drag.sy = m->hy;
                    drag.px = last_hx, drag.py = last_hy;
                }
            }
        }
    }
    if (!w || capture_set) {            /* (gone, or captured meanwhile: as it is) */
        setcursor_give(c, s);
        return;
    }
    setcursor_send(c, s);
}

static int setcursor_first(struct call *c, struct qmsg *m, const struct rq *r)
{
    int client = m->msg >= WM_MOUSEMOVE && m->msg <= 0x0209, nc = m->msg >= WM_NCMOUSEMOVE && m->msg <= 0x00A9;
    uint32_t w = (client || nc) && !capture_set ? live_wnd(m->hwnd) : 0;
    struct setcur *s = w ? calloc(1, sizeof *s) : 0;
    if (!s) {
        uint32_t cw = m->mact ? live_wnd(m->hwnd) : 0;  /* (captured: activated as it is, nothing asked) */
        m->mact = 0;
        if (cw && top_level(cw) != active_wnd && !(A32(WND(top_level(cw), ExStyle)) & 0x08000000u))
            activate_how(top_level(cw), 2);
        return 0;
    }
    s->m = m;
    s->rq = *r;
    if (m->hittest) {                   /* (the window's own answer first, in its thread: Windows' order) */
        m->hittest = 0;
        wnd_call(c, w, 0x0084 /* WM_NCHITTEST */, 0, (uint64_t)(uint16_t)m->sx | (uint64_t)(uint16_t)m->sy << 16, 0, -1,
                 hittest_sent, s);
        return 1;
    }
    setcursor_send(c, s);
    return 1;
}

struct dwpcur { uint32_t w; uint64_t wp, lp, result_at; };

static uint64_t dwp_cursor_pick(uint32_t w, uint64_t lp)
{
    int hit = (int16_t)(lp & 0xFFFF);
    switch (hit) {
    case HTCLIENT: {
        uint64_t cur = cursor_handle(A64(OFF(A64(WND(w, pcls))) + W32K_CLS_spcur));
        if (!cur)
            return 0;                   /* (no class cursor: the program sets its own) */
        cursor_set(cur);
        return 1;
    }
    case HTLEFT: case HTRIGHT:
        cursor_set(cursor_system(32644));   /* OCR_SIZEWE */
        return 1;
    case HTTOP: case HTBOTTOM:
        cursor_set(cursor_system(32645));   /* OCR_SIZENS */
        return 1;
    case HTTOPLEFT: case HTBOTTOMRIGHT:
        cursor_set(cursor_system(32642));   /* OCR_SIZENWSE */
        return 1;
    case HTTOPRIGHT: case HTBOTTOMLEFT:
        cursor_set(cursor_system(32643));   /* OCR_SIZENESW */
        return 1;
    case -2:                            /* HTERROR */
        return 0;
    default:
        cursor_set(cursor_system(32512));   /* OCR_NORMAL */
        return 1;
    }
}

static void dwp_cursor_done(struct call *c, struct dwpcur *d, uint64_t r, int called)
{
    if (d->result_at)
        poke_lr(c->q.pid, d->result_at, &r);
    display_flush();
    if (called)
        callback_finish(c, 1);
    else {
        free(d);
        done_value(c, 1);
    }
}

static void dwp_cursor_parent(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct dwpcur *d = state;
    cbwnd_clear(c);
    uint64_t r = !status ? cb_result(res, len) : 0;
    if (!r && live_wnd(hwnd_of(d->w)))
        r = dwp_cursor_pick(d->w, d->lp);
    dwp_cursor_done(c, d, r, 1);
}

static void dwp_setcursor(struct call *c, uint32_t w, uint64_t wp, uint64_t lp, uint64_t result_at)
{
    struct dwpcur *d = calloc(1, sizeof *d);
    if (!d) {
        done_value(c, 0);
        return;
    }
    d->w = w, d->wp = wp, d->lp = lp, d->result_at = result_at;
    uint64_t pp = A64(WND(w, spwndParent));
    if ((A32(WND(w, style)) & WS_CHILD) && pp && OFF(pp) != desk_wnd) {
        wnd_call(c, OFF(pp), 0x0020, wp, lp, 0, -1, dwp_cursor_parent, d);
        return;
    }
    dwp_cursor_done(c, d, dwp_cursor_pick(w, lp), 0);
}

/* ---- timers (SetTimer, SetSystemTimer): WM_TIMER (WM_SYSTIMER) when a thread's queue has nothing else, each
   due one once, then due again elapse later (the main loop's tick, win_timers: a waiting GetMessage woken) ---- */

#define NTIMER 512
static struct utimer {
    struct gthr *t;
    uint32_t w;                         /* (0: the thread's own, hwnd 0) */
    uint64_t hwnd, id, proc;
    uint32_t elapse;
    uint64_t due;                       /* ms */
    int sys, used;
} timers[NTIMER];
static int timers_hi;                   /* (no timer at or past this index: win_timers looks no further) */

static struct utimer *timer_find(struct gthr *t, uint64_t hwnd, uint64_t id, int sys)
{
    for (int i = 0; i < NTIMER; i++)
        if (timers[i].used && timers[i].hwnd == hwnd && timers[i].id == id && timers[i].sys == sys &&
            (hwnd || timers[i].t == t))
            return &timers[i];
    return 0;
}

static void timer_set(struct call *c, int sys)
{
    uint64_t hwnd = arg(c, 0), id = arg(c, 1), proc = arg(c, 3);
    uint32_t elapse = (uint32_t)arg(c, 2);
    uint32_t w = hwnd ? live_wnd(hwnd) : 0;
    struct gthr *t = w ? thread_of(w) : gui_thread(c);
    if ((hwnd && !w) || !t || (w && thread_of(w) != gui_thread(c))) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    if (!hwnd) {                        /* (no window: an ID of its own, unless the caller's is one of its) */
        if (!id || !timer_find(t, 0, id, sys)) {
            static uint64_t next = 0x7FFF;
            for (int k = 0; k < 0x7000 && (!id || timer_find(t, 0, id, sys)); k++)
                id = next = next > 0x100 ? next - 1 : 0x7FFF;
        }
    }
    if (elapse < 10)
        elapse = 10;                    /* USER_TIMER_MINIMUM */
    if (elapse > 0x7FFFFFFF)
        elapse = 0x7FFFFFFF;
    struct utimer *u = timer_find(t, hwnd, id, sys);
    for (int i = 0; i < NTIMER && !u; i++)
        if (!timers[i].used)
            u = &timers[i];
    if (!u) {
        done_value(c, 0);
        return;
    }
    u->used = 1, u->t = t, u->w = w, u->hwnd = hwnd, u->id = id, u->proc = proc, u->elapse = elapse, u->sys = sys;
    if (u - timers >= timers_hi)
        timers_hi = (int)(u - timers) + 1;
    u->due = now_ms() + elapse;
    done_value(c, id ? id : 1);
}

/* NtUserSetTimer(hwnd, id, elapse, proc): the ID */
void nt_user_set_timer(struct call *c)
{
    timer_set(c, 0);
}

/* NtUserSetSystemTimer(hwnd, id, elapse, proc): WM_SYSTIMER's (the caret's blink) */
void nt_user_set_system_timer(struct call *c)
{
    timer_set(c, 1);
}

/* NtUserKillTimer(hwnd, id) */
void nt_user_kill_timer(struct call *c)
{
    struct utimer *u = timer_find(gui_thread(c), arg(c, 0), arg(c, 1), 0);
    if (u)
        memset(u, 0, sizeof *u);
    done_value(c, u != 0);
}

/* NtUserValidateTimerCallback(lParam): DispatchMessage asks before calling a WM_TIMER's procedure */
void nt_user_validate_timer_callback(struct call *c)
{
    for (int i = 0; i < NTIMER; i++)
        if (timers[i].used && timers[i].proc && timers[i].proc == arg(c, 0)) {
            done_value(c, 1);
            return;
        }
    done_value(c, 0);
}

static int timer_take(struct gthr *t, uint64_t hwnd, uint32_t lo, uint32_t hi, int remove, struct qmsg *out)
{
    uint64_t now = now_ms();
    for (int i = 0; i < NTIMER; i++) {
        struct utimer *u = &timers[i];
        uint32_t msg = u->sys ? 0x0118 /* WM_SYSTIMER */ : 0x0113 /* WM_TIMER */;
        if (!u->used || u->t != t || u->due > now || (hwnd && u->hwnd != hwnd) || !in_range(msg, lo, hi))
            continue;
        memset(out, 0, sizeof *out);
        out->hwnd = u->hwnd, out->msg = msg, out->wp = u->id, out->lp = u->proc, out->time = (uint32_t)now;
        if (remove)
            u->due = now + u->elapse;   /* (not caught up: one WM_TIMER however late) */
        return 1;
    }
    return 0;
}

static void timers_forget(struct gthr *t, uint32_t w)
{
    for (int i = 0; i < NTIMER; i++)
        if (timers[i].used && ((t && timers[i].t == t) || (w && timers[i].w == w)))
            memset(&timers[i], 0, sizeof timers[i]);
}

/* the main loop's tick: threads waiting in GetMessage with a timer due woken; carets blink */
void win_timers(void)
{
    uint64_t now = now_ms();
    caret_tick(now);
    ll_tick((uint32_t)now);
    tme_tick(now);
    for (int i = 0; i < NGTHR; i++) {   /* SendMessageTimeout's out of time: 0, ERROR_TIMEOUT (answered later: dropped) */
        struct waiter *wt = gthr[i].pid ? gthr[i].waiting : 0;
        if (!wt || !wt->deadline || wt->deadline > now || wt->busy || wt->replied || !wt->c)
            continue;
        gthr[i].waiting = wt->prev;
        set_last_error(wt->c, 1460);
        callback_finish(wt->c, 0);
        wt->c = 0, wt->dead = 1;
        sent_deliver(&gthr[i]);         /* (the send beneath it may be answered already) */
    }
    while (timers_hi > 0 && !timers[timers_hi - 1].used)
        timers_hi--;                    /* (the last ones killed: not looked at again) */
    for (int i = 0; i < timers_hi; i++) {
        struct utimer *u = &timers[i];
        if (u->used && u->due <= now && u->t && u->t->getting)
            wake(u->t);
    }
}

/* ---- atoms: one table (0xC000 up: class names, RegisterWindowMessage's, GlobalAddAtom's NtAddAtom; "#N" and
   below 0xC000: integer atoms) ---- */

/* NtUserRegisterWindowMessage(UNICODE_STRING *): its message (0xC000 up), the same for the same name */
void nt_user_register_window_message(struct call *c)
{
    char name[256];
    done_value(c, class_atom(c, arg(c, 0), 1, name, sizeof name));
}

static uint16_t atom_named(struct call *c, uint64_t at, uint32_t bytes, int add, uint32_t *st)
{
    char name[256];
    *st = 0;
    if (!at || !bytes || bytes > 510 || read_wstr(c, at, bytes, name, sizeof name)) {
        *st = STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (name[0] == '#') {               /* (an integer atom: "#123") */
        unsigned long v = strtoul(name + 1, 0, 10);
        if (v && v < 0xC000)
            return (uint16_t)v;
        *st = STATUS_INVALID_PARAMETER;
        return 0;
    }
    uint16_t a = atom_find(name, add);
    if (!a)
        *st = add ? 0xC0000017u /* STATUS_NO_MEMORY */ : STATUS_OBJECT_NAME_NOT_FOUND;
    return a;
}

/* NtAddAtom(name, length in bytes, ATOM *), NtFindAtom(same) */
static void add_find_atom(struct call *c, int add)
{
    uint32_t st;
    uint16_t a = atom_named(c, arg(c, 0), (uint32_t)arg(c, 1), add, &st);
    if (!st && arg(c, 2) && poke(c->q.pid, arg(c, 2), &a, 2))
        st = 0xC0000005u;
    done(c, st);
}

void nt_add_atom(struct call *c)
{
    add_find_atom(c, 1);
}

void nt_find_atom(struct call *c)
{
    add_find_atom(c, 0);
}

/* NtDeleteAtom(atom): (atoms stay; no counts kept) */
void nt_delete_atom(struct call *c)
{
    done(c, 0);
}

/* NtQueryInformationAtom(atom, class (0: basic), buffer, length, return length): its count, flags, name */
void nt_query_information_atom(struct call *c)
{
    uint16_t a = (uint16_t)arg(c, 0);
    uint32_t len = (uint32_t)arg(c, 3);
    char name[256];
    if (arg(c, 1) != 0) {
        done(c, 0xC0000003u /* STATUS_INVALID_INFO_CLASS */);
        return;
    }
    if (a >= 0xC000 && a - 0xC000 < NATOM && atoms[a - 0xC000])
        snprintf(name, sizeof name, "%s", atoms[a - 0xC000]);
    else if (a && a < 0xC000)
        snprintf(name, sizeof name, "#%u", a);
    else {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint8_t b[6 + 2 * 256];
    size_t n = strlen(name);
    *(uint16_t *)b = 1, *(uint16_t *)(b + 2) = a < 0xC000, *(uint16_t *)(b + 4) = (uint16_t)(2 * n);
    for (size_t i = 0; i <= n; i++)
        ((uint16_t *)(b + 6))[i] = (uint8_t)name[i];
    uint32_t need = (uint32_t)(6 + 2 * (n + 1));
    if (arg(c, 4))
        poke(c->q.pid, arg(c, 4), &need, 4);
    if (len < need) {
        done(c, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    done(c, poke(c->q.pid, arg(c, 2), b, need) ? 0xC0000005u : 0);
}

/* ---- the caret: one a thread, drawn by inverting its rectangle, blinking (530 ms, GetCaretBlinkTime's) ---- */

#define CARET_BLINK 530

/* NtUserGetCaretBlinkTime(): the caret's half period (PuTTY's terminal blinks its own with it) */
void nt_user_get_caret_blink_time(struct call *c)
{
    done_value(c, CARET_BLINK);
}

static void caret_flip(struct caret *k)
{
    uint32_t w = wnd_of(k->hwnd);
    if (w)
        gdi_xor(w, k->r, k->mask);
    k->on = !k->on;
}

static void caret_clear(struct caret *k)
{
    free(k->mask);
    memset(k, 0, sizeof *k);
}

static void caret_show_now(struct caret *k)
{
    if (k->hwnd && !k->hidden && !k->on)
        caret_flip(k);
    k->next = now_ms() + CARET_BLINK;
    display_flush();
}

static void caret_hide_now(struct caret *k)
{
    if (k->on) {
        caret_flip(k);
        display_flush();
    }
}

/* ScrollWindowEx's: a caret in the scrolled rectangle a moves with it (as ReactOS's co_IntFixCaret) */
static void caret_scrolled(uint32_t w, const int32_t a[4], int32_t dx, int32_t dy)
{
    for (int i = 0; i < NGTHR; i++) {
        struct caret *k = &gthr[i].caret;
        if (!gthr[i].pid || !k->hwnd || wnd_of(k->hwnd) != w)
            continue;
        if (k->r[0] < a[2] && k->r[2] > a[0] && k->r[1] < a[3] && k->r[3] > a[1])
            k->r[0] += dx, k->r[2] += dx, k->r[1] += dy, k->r[3] += dy;
    }
}

static void caret_off_in(uint32_t w)
{
    for (int i = 0; i < NGTHR; i++)
        if (gthr[i].pid && gthr[i].caret.on && wnd_of(gthr[i].caret.hwnd) == w) {
            caret_flip(&gthr[i].caret);
            gthr[i].caret.next = now_ms() + CARET_BLINK;
        }
}

static void caret_tick(uint64_t now)
{
    int any = 0;
    for (int i = 0; i < NGTHR; i++) {
        struct caret *k = &gthr[i].caret;
        if (!gthr[i].pid || !k->hwnd || k->hidden || k->next > now)
            continue;
        if (!wnd_of(k->hwnd)) {         /* (its window gone) */
            caret_clear(k);
            continue;
        }
        caret_flip(k);
        k->next = now + CARET_BLINK;
        any = 1;
    }
    if (any)
        display_flush();
}

/* NtUserCreateCaret(hwnd, bitmap, width, height): hidden until ShowCaret. A bitmap: the caret its size, XORing
   its pixels (PuTTY's, all black: a caret not seen, as on Windows); bitmap 1: gray; none: inverting */
void nt_user_create_caret(struct call *c)
{
    struct gthr *t = gui_thread(c);
    uint32_t w = wnd_of(arg(c, 0));
    if (!t || !w) {
        done_value(c, 0);
        return;
    }
    caret_hide_now(&t->caret);
    int32_t cx = (int32_t)arg(c, 2), cy = (int32_t)arg(c, 3);
    uint64_t bm = arg(c, 1);
    uint32_t *mask = 0;
    if (bm > 1) {                       /* (a bitmap: its pixels, its size) */
        uint32_t n = 0;
        uint8_t *dib = gdi_bitmap_dib(bm, &n);
        int32_t bw = 0, bh = 0;
        mask = dib ? gdi_dib_pixels(dib, n, &bw, &bh) : 0;
        free(dib);
        if (mask)
            cx = bw, cy = bh;
    }
    caret_clear(&t->caret);
    t->caret.hwnd = hwnd_of(w);
    t->caret.r[2] = cx > 0 ? cx : 1;    /* (0: the border's width, height) */
    t->caret.r[3] = cy > 0 ? cy : 1;
    if (bm == 1 && (mask = malloc((size_t)t->caret.r[2] * (size_t)t->caret.r[3] * 4)))
        for (size_t i = 0; i < (size_t)t->caret.r[2] * (size_t)t->caret.r[3]; i++)
            mask[i] = 0x808080;         /* (gray: half the bits) */
    t->caret.mask = mask;
    t->caret.hidden = 1;
    done_value(c, 1);
}

static struct caret *caret_of(struct call *c, uint64_t hwnd)
{
    struct gthr *t = gui_thread(c);
    if (!t || !t->caret.hwnd || (hwnd && wnd_of(hwnd) != wnd_of(t->caret.hwnd)))
        return 0;
    return &t->caret;
}

/* NtUserShowCaret(hwnd), NtUserHideCaret(hwnd): counted, as Windows */
void nt_user_show_caret(struct call *c)
{
    struct caret *k = caret_of(c, arg(c, 0));
    if (!k) {
        done_value(c, 0);
        return;
    }
    if (k->hidden > 0 && !--k->hidden)
        caret_show_now(k);
    done_value(c, 1);
}

void nt_user_hide_caret(struct call *c)
{
    struct caret *k = caret_of(c, arg(c, 0));
    if (!k) {
        done_value(c, 0);
        return;
    }
    if (!k->hidden++)
        caret_hide_now(k);
    done_value(c, 1);
}

/* SetCaretPos (TWOPARAM_ROUTINE_SETCARETPOS), DestroyCaret (NOPARAM_ROUTINE_DESTROY_CARET) */
static int caret_pos(struct call *c, int32_t x, int32_t y)
{
    struct caret *k = caret_of(c, 0);
    if (!k)
        return 0;
    int was = k->on;
    caret_hide_now(k);
    k->r[2] += x - k->r[0], k->r[3] += y - k->r[1];
    k->r[0] = x, k->r[1] = y;
    if (was || !k->hidden)
        caret_show_now(k);
    return 1;
}

static int caret_destroy(struct call *c)
{
    struct caret *k = caret_of(c, 0);
    if (!k)
        return 0;
    caret_hide_now(k);
    caret_clear(k);
    return 1;
}

/* ---- window placement: GetWindowPlacement, SetWindowPlacement (top-level windows: workspace coordinates, the
   work area's origin 0 0) ---- */

struct wplace { uint32_t length, flags, show; int32_t minpos[2], maxpos[2], normal[4]; };

/* NtUserGetWindowPlacement(hwnd, WINDOWPLACEMENT *) */
void nt_user_get_window_placement(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    struct wplace p;
    if (!w || peek(c->q.pid, arg(c, 1), &p, sizeof p) || p.length != sizeof p) {
        set_last_error(c, w ? 87 /* ERROR_INVALID_PARAMETER */ : ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    uint32_t st = A32(WND(w, style));
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), wa[4] = { 0, 0, 0, 0 };
    p.flags = (st & WS_MINIMIZE) && RESTORE_MAX(w) ? 2 /* WPF_RESTORETOMAXIMIZED */ : 0;
    p.show = st & WS_MINIMIZE ? 2 : st & WS_MAXIMIZE ? 3 : 1;
    p.minpos[0] = p.minpos[1] = p.maxpos[0] = p.maxpos[1] = -1;
    memcpy(p.normal, st & (WS_MINIMIZE | WS_MAXIMIZE) ? NORMALRECT(w) : rw, 16);
    if (top_level(w) == w && !(A32(WND(w, ExStyle)) & 0x80 /* WS_EX_TOOLWINDOW */))
        work_area(wa);
    p.normal[0] -= wa[0], p.normal[2] -= wa[0], p.normal[1] -= wa[1], p.normal[3] -= wa[1];
    done_value(c, poke(c->q.pid, arg(c, 1), &p, sizeof p) ? 0 : 1);
}

struct placing { struct winpos p; uint32_t show; };    /* (the winpos first: its callbacks' state) */

static void placed(struct call *c, struct winpos *p)
{
    uint32_t w = p->w, cmd = ((struct placing *)p)->show;
    callback_state_drop(c);             /* (p freed: the show's own state follows) */
    show_cmd(c, w, cmd, 1);
}

/* NtUserSetWindowPlacement(hwnd, WINDOWPLACEMENT *): the normal rectangle (where it is now, if normal), then
   ShowWindow(showCmd) */
void nt_user_set_window_placement(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    struct wplace p;
    if (!w || peek(c->q.pid, arg(c, 1), &p, sizeof p) || p.length != sizeof p) {
        set_last_error(c, w ? 87 : ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    int32_t wa[4] = { 0, 0, 0, 0 };
    if (top_level(w) == w && !(A32(WND(w, ExStyle)) & 0x80))
        work_area(wa);
    p.normal[0] += wa[0], p.normal[2] += wa[0], p.normal[1] += wa[1], p.normal[3] += wa[1];
    uint32_t st = A32(WND(w, style));
    if (st & (WS_MINIMIZE | WS_MAXIMIZE)) {
        memcpy(NORMALRECT(w), p.normal, 16);
        if (st & WS_MINIMIZE)
            RESTORE_MAX(w) = (p.flags & 2) != 0;
        show_cmd(c, w, p.show, 1);
        return;
    }
    struct placing *s = calloc(1, sizeof *s);
    if (!s) {
        done_value(c, 0);
        return;
    }
    s->p.w = w;
    s->p.x = p.normal[0], s->p.y = p.normal[1];
    s->p.cx = p.normal[2] - p.normal[0], s->p.cy = p.normal[3] - p.normal[1];
    s->p.flags = SWP_NOZORDER | SWP_NOACTIVATE;
    s->p.value = 1;
    s->p.done = placed;
    s->show = p.show;
    winpos_run(c, &s->p);
}

/* ---- accelerator tables (ACCEL: fVirt, key, cmd; 6 bytes): TranslateAccelerator's WM_COMMAND ---- */

#define NACCEL 64
static struct accel { int pid, n; uint8_t *e; } accels[NACCEL];
#define ACCEL_HANDLE(i) (0x00A60000u + (uint32_t)(i))

static struct accel *accel_of(uint64_t h)
{
    uint64_t i = h - ACCEL_HANDLE(0);
    return h >= ACCEL_HANDLE(0) && i < NACCEL && accels[i].e ? &accels[i] : 0;
}

/* NtUserCreateAcceleratorTable(entries, count) */
void nt_user_create_accelerator_table(struct call *c)
{
    uint32_t n = (uint32_t)arg(c, 1);
    for (int i = 0; i < NACCEL; i++)
        if (!accels[i].e) {
            uint8_t *e = n && n <= 4096 ? malloc(6 * (size_t)n) : 0;
            if (!e || peek(c->q.pid, arg(c, 0), e, 6 * (size_t)n)) {
                free(e);
                break;
            }
            accels[i].e = e, accels[i].n = (int)n, accels[i].pid = c->q.pid;
            done_value(c, ACCEL_HANDLE(i));
            return;
        }
    set_last_error(c, 87);
    done_value(c, 0);
}

/* NtUserCopyAcceleratorTable(table, entries, count): its entries (count 0 or no buffer: how many) */
void nt_user_copy_accelerator_table(struct call *c)
{
    struct accel *a = accel_of(arg(c, 0));
    uint32_t n = (uint32_t)arg(c, 2);
    if (!a) {
        done_value(c, 0);
        return;
    }
    if (!arg(c, 1) || !n) {
        done_value(c, (uint64_t)a->n);
        return;
    }
    if (n > (uint32_t)a->n)
        n = (uint32_t)a->n;
    done_value(c, poke(c->q.pid, arg(c, 1), a->e, 6 * (size_t)n) ? 0 : n);
}

/* NtUserDestroyAcceleratorTable(table) */
void nt_user_destroy_accelerator_table(struct call *c)
{
    struct accel *a = accel_of(arg(c, 0));
    if (a) {
        free(a->e);
        memset(a, 0, sizeof *a);
    }
    done_value(c, a != 0);
}

static void accel_sent(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)state, (void)res, (void)len, (void)status;
    cbwnd_clear(c);
    callback_finish(c, 1);
}

/* NtUserTranslateAccelerator(hwnd, table, MSG *): a key down (virtual keys, the modifiers exactly) or a
   character matching an entry: WM_COMMAND (its command, 1) sent to hwnd; did one */
void nt_user_translate_accelerator(struct call *c)
{
    struct { uint64_t hwnd; uint32_t msg, pad; uint64_t wp, lp; } m;
    struct accel *a = accel_of(arg(c, 1));
    uint32_t w = wnd_of(arg(c, 0));
    if (!a || !w || peek(c->q.pid, arg(c, 2), &m, sizeof m) ||
        (m.msg != 0x100 && m.msg != 0x104 && m.msg != 0x102 && m.msg != 0x106)) {
        done_value(c, 0);
        return;
    }
    int down = m.msg == 0x100 || m.msg == 0x104;
    uint8_t mods = (keys[0x10] & 0x80 ? 0x04 : 0) | (keys[0x11] & 0x80 ? 0x08 : 0) | (keys[0x12] & 0x80 ? 0x10 : 0);
    for (int i = 0; i < a->n; i++) {
        const uint8_t *e = a->e + 6 * i;
        uint8_t fv = e[0];
        uint16_t key = (uint16_t)(e[2] | e[3] << 8), cmd = (uint16_t)(e[4] | e[5] << 8);
        int hit;
        if (fv & 0x01)                  /* FVIRTKEY: the key, the modifiers as given */
            hit = down && key == (uint16_t)m.wp && (fv & 0x1C) == mods;
        else                            /* a character: Alt as given (WM_SYSCHAR) */
            hit = !down && key == (uint16_t)m.wp && ((fv & 0x10) != 0) == (m.msg == 0x106);
        if (hit) {
            wnd_call(c, w, 0x0111 /* WM_COMMAND */, (uint64_t)cmd | 1u << 16, 0, 0, -1, accel_sent, 0);
            return;
        }
    }
    done_value(c, 0);
}

static void accel_process_gone(int pid)
{
    for (int i = 0; i < NACCEL; i++)
        if (accels[i].e && accels[i].pid == pid) {
            free(accels[i].e);
            memset(&accels[i], 0, sizeof accels[i]);
        }
}

/* ---- monitors: one, the screen (the work area: the host's) ---- */

#define MONITOR_HANDLE 0x00A70001u

/* NtUserMonitorFromWindow(hwnd, flags), NtUserMonitorFromRect(RECT *, flags), NtUserMonitorFromPoint(POINT,
   flags): the one (MONITOR_DEFAULTTONULL and outside the screen: 0) */
static int on_screen(int32_t l, int32_t t, int32_t r, int32_t b)
{
    return r > 0 && b > 0 && l < met(0) && t < met(1);
}

void nt_user_monitor_from_window(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int32_t *rw = w ? (int32_t *)AREA(WND(w, rcWindow)) : 0;
    int in = !rw || on_screen(rw[0], rw[1], rw[2], rw[3]);
    done_value(c, in || arg(c, 1) ? MONITOR_HANDLE : 0);
}

void nt_user_monitor_from_rect(struct call *c)
{
    int32_t r[4];
    int in = !peek(c->q.pid, arg(c, 0), r, 16) && on_screen(r[0], r[1], r[2], r[3]);
    done_value(c, in || arg(c, 1) ? MONITOR_HANDLE : 0);
}

void nt_user_monitor_from_point(struct call *c)
{
    int32_t x = (int32_t)arg(c, 0), y = (int32_t)(arg(c, 0) >> 32);
    int in = on_screen(x, y, x + 1, y + 1);
    done_value(c, in || arg(c, 1) ? MONITOR_HANDLE : 0);
}

/* NtUserEnumDisplayMonitors(hdc, RECT *, HMONITOR list, RECT list, list size): the monitors meeting the area (the
   rectangle, in the DC's coordinates with one; the DC's area alone; neither: everything), each with that part of
   it: the one; its count (user32 asks for the count first) */
void nt_user_enum_display_monitors(struct call *c)
{
    int32_t rc[4], scr[4] = { 0, 0, met(0), met(1) }, *area = scr;
    uint32_t w = arg(c, 0) ? gdi_dc_window(arg(c, 0)) : 0;
    int32_t dcr[4] = { 0, 0, met(0), met(1) };
    if (w) {
        int32_t *cr = (int32_t *)AREA(WND(w, rcClient));
        memcpy(dcr, cr, 16);
    }
    if (arg(c, 1)) {
        if (peek(c->q.pid, arg(c, 1), rc, 16)) {
            done_value(c, (uint64_t)-1);
            return;
        }
        if (arg(c, 0))
            rc[0] += dcr[0], rc[2] += dcr[0], rc[1] += dcr[1], rc[3] += dcr[1];
        area = rc;
    } else if (arg(c, 0))
        area = dcr;
    int32_t is[4] = { area[0] > 0 ? area[0] : 0, area[1] > 0 ? area[1] : 0,
                      area[2] < scr[2] ? area[2] : scr[2], area[3] < scr[3] ? area[3] : scr[3] };
    if (is[0] >= is[2] || is[1] >= is[3]) {
        done_value(c, 0);
        return;
    }
    uint32_t n = (uint32_t)arg(c, 4);
    if (n) {
        uint64_t hm = MONITOR_HANDLE;
        if ((arg(c, 2) && poke(c->q.pid, arg(c, 2), &hm, 8)) || (arg(c, 3) && poke(c->q.pid, arg(c, 3), is, 16))) {
            done_value(c, (uint64_t)-1);
            return;
        }
    }
    done_value(c, 1);
}

/* NtUserCallHwndOpt(hwnd, routine): SETPROGMANWINDOW 74, SETTASKMANWINDOW 75 (DESKTOPINFO's); the window back */
void nt_user_call_hwnd_opt(struct call *c)
{
    uint64_t h = arg(c, 0);
    uint32_t r = (uint32_t)arg(c, 1);
    if (r == 74)
        A64(desk_info + W32K_DESKTOPINFO_hProgmanWindow) = h;
    else if (r == 75)
        A64(desk_info + W32K_DESKTOPINFO_hTaskManWindow) = h;
    done_value(c, h);
}

/* NtUserGetMonitorInfo(monitor, MONITORINFO(EX) *): the screen, the work area, primary */
void nt_user_get_monitor_info(struct call *c)
{
    uint8_t b[104];
    if (arg(c, 0) != MONITOR_HANDLE || peek(c->q.pid, arg(c, 1), b, 4) ||
        (*(uint32_t *)b != 40 && *(uint32_t *)b != 104)) {
        set_last_error(c, 87);
        done_value(c, 0);
        return;
    }
    uint32_t n = *(uint32_t *)b;
    memset(b + 4, 0, sizeof b - 4);
    int32_t *r = (int32_t *)(b + 4);
    r[2] = met(0), r[3] = met(1);
    work_area(r + 4);
    *(uint32_t *)(b + 36) = 1;          /* MONITORINFOF_PRIMARY */
    const char *dev = "\\\\.\\DISPLAY1";
    for (int i = 0; n == 104 && dev[i]; i++)
        ((uint16_t *)(b + 40))[i] = (uint8_t)dev[i];
    done_value(c, poke(c->q.pid, arg(c, 1), b, n) ? 0 : 1);
}

/* NtUserGetAncestor(hwnd, GA_PARENT 1, GA_ROOT 2, GA_ROOTOWNER 3) */
void nt_user_get_ancestor(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0)), how = (uint32_t)arg(c, 1);
    if (!w || w == desk_wnd || how < 1 || how > 3) {
        done_value(c, 0);
        return;
    }
    if (how == 1) {
        uint64_t p = A64(WND(w, spwndParent));
        done_value(c, p ? hwnd_of(OFF(p)) : 0);
        return;
    }
    w = top_level(w);
    for (int n = 0; how == 3 && n < 64; n++) {
        uint64_t o = A64(WND(w, spwndOwner));
        if (!o)
            break;
        w = OFF(o);
    }
    done_value(c, hwnd_of(w));
}

/* NtUserGetAtomName(atom, UNICODE_STRING *): its name into the string's buffer; its length in characters */
static void atom_reply(struct call *c, uint16_t a, uint64_t ustr);

void nt_user_get_atom_name(struct call *c) { atom_reply(c, (uint16_t)arg(c, 0), arg(c, 1)); }

/* NtUserGetClassName(hwnd, real, UNICODE_STRING*): its class's name (the one without a version, as Windows) */
void nt_user_get_class_name(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    if (!w || !A64(WND(w, pcls))) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    atom_reply(c, *(uint16_t *)AREA(OFF(A64(WND(w, pcls))) + W32K_CLS_atomNVClassName), arg(c, 2));
}

/* NtUserSetWindowsHookEx(module, name*, thread, id, proc, ansi): kept (a handle given), not called yet (0084:
   hooks run with cross-thread messages); NtUserUnhookWindowsHookEx(hook): dropped */
/* ---- hooks (SetWindowsHookEx): HOOK objects in the desktop heap under USER handles, user32 walks their phkNext
   (CallNextHookEx); a thread's own hooks first, then the global ones, the newest first. Called (USER32_CALLBACK_HOOKPROC)
   in the thread the event is in: WH_CBT (HCBT_CREATEWND, HCBT_DESTROYWND), WH_CALLWNDPROC(RET) around sent
   messages, WH_GETMESSAGE, WH_MSGFILTER and WH_SYSMSGFILTER (CallMsgFilter). Another process's global hook: its
   module named, user32 loads it. Not yet: WH_KEYBOARD, WH_MOUSE, the low-level ones, journal hooks ---- */

static struct hook {
    uint64_t h;                         /* (0: free) */
    uint32_t obj, seq;
    int pid, id, ansi;
    uint64_t ntid, proc, hmod;          /* (ntid 0: global) */
    struct gthr *owner;                 /* (the thread that set it: low-level hooks run in it) */
    uint16_t mod[260];
    int modlen;
} hooks[NHOOK];
static uint32_t hook_seq;

static void hooks_flags(void)            /* DESKTOPINFO's fsHooks: user32 asks win32k only when hooked */
{
    uint32_t f = 0;
    for (int i = 0; i < NHOOK; i++)
        if (hooks[i].h)
            f |= 1u << (hooks[i].id + 1);
    if (desk_info)
        A32(desk_info + W32K_DESKTOPINFO_fsHooks) = f;
}

/* the chain for a thread and hook: indexes into hooks[], their phkNext linked so */
static int hook_chain(int pid, uint64_t ntid, int id, int *out)
{
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {
        int from = n;
        for (int i = 0; i < NHOOK; i++) {
            struct hook *k = &hooks[i];
            if (!k->h || k->id != id || (pass ? k->ntid != 0 : k->ntid != ntid || k->pid != pid))
                continue;
            int at = n++;
            while (at > from && hooks[out[at - 1]].seq < k->seq)    /* (newest first) */
                out[at] = out[at - 1], at--;
            out[at] = i;
        }
    }
    for (int i = 0; i < n; i++)
        A64(hooks[out[i]].obj + W32K_HOOK_phkNext) = i + 1 < n ? SP(hooks[out[i + 1]].obj) : 0;
    return n;
}

static int hook_live(int i)
{
    return hooks[i].h != 0;
}

static int hooked(struct call *c, int id)
{
    int ch[NHOOK];
    return c && hook_chain(c->q.pid, NT_ID(c->q.tid), id, ch) > 0;
}

struct hookcall { callback_k *k; void *state; uint64_t prev; };

static void hook_ran(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct hookcall *hc = state;
    callback_k *k = hc->k;
    void *st = hc->state;
    if (c->q.teb)
        ci_poke(c->q.pid, c->q.teb, W32K_CLIENTINFO_phkCurrent, &hc->prev, 8);
    callback_state_set(c, st);          /* (frees hc) */
    k(c, st, res, len, status);
}

static uint64_t hook_result(const void *res, uint32_t len)
{
    return len >= HA ? *(const uint64_t *)((const uint8_t *)res + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Result) : 0;
}

/* hook i called in c's thread: code, wParam, lParam (lp_off: lParam the offset of extra, which follows the
   arguments); k(state) with the callback's reply (the arguments, extra after them) */
static void hook_call(struct call *c, int i, int code, uint64_t wp, uint64_t lp, int lp_off, const void *extra,
                      uint32_t esize, callback_k *k, void *state)
{
    struct hook *hk = &hooks[i];
    uint8_t *a = calloc(1, HA + esize);
    struct hookcall *hc = a ? calloc(1, sizeof *hc) : 0;
    if (!hc) {
        free(a);
        k(c, state, 0, 0, STATUS_NO_MEMORY);
        return;
    }
    *(int32_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_HookId) = hk->id;
    *(int32_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Code) = code;
    *(uint64_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_wParam) = wp;
    *(uint64_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_lParam) = lp_off ? HA : lp;
    *(uint64_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Proc) = hk->proc;
    if (hk->pid != c->q.pid && hk->hmod) {  /* (another process's: by its module, loaded there) */
        *(int32_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Mod) = 1;
        *(uint64_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_offPfn) = hk->proc - hk->hmod;
        memcpy(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_ModuleName, hk->mod, (size_t)hk->modlen * 2);
    }
    *(uint8_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_Ansi) = (uint8_t)hk->ansi;
    *(uint32_t *)(a + W32K_HOOKPROC_CALLBACK_ARGUMENTS_lParamSize) =
        hk->id == WH_CALLWNDPROC || hk->id == WH_CALLWNDPROCRET ? (esize > 40 ? esize - (hk->id == WH_CALLWNDPROC ? 32 : 40) : 0) : 0;
    if (esize)
        memcpy(a + HA, extra, esize);
    hc->k = k, hc->state = state;
    uint64_t cur = SP(hk->obj);
    if (c->q.teb) {
        ci_peek(c->q.pid, c->q.teb, W32K_CLIENTINFO_phkCurrent, &hc->prev, 8);
        ci_poke(c->q.pid, c->q.teb, W32K_CLIENTINFO_phkCurrent, &cur, 8);
    }
    if (verbose)
        fprintf(stderr, "not:   hook %d code %d\n", hk->id, code);
    user_callback(c, 4 /* USER32_CALLBACK_HOOKPROC */, a, HA + esize, hook_ran, hc);
    free(a);
}

/* the first hook of a chain for c's thread (0: none, k not called) */
static int hook_first(struct call *c, int id, int code, uint64_t wp, uint64_t lp, int lp_off, const void *extra,
                      uint32_t esize, callback_k *k, void *state)
{
    int ch[NHOOK];
    if (!c || hook_chain(c->q.pid, NT_ID(c->q.tid), id, ch) == 0)
        return 0;
    hook_call(c, ch[0], code, wp, lp, lp_off, extra, esize, k, state);
    return 1;
}

/* NtUserSetWindowsHookEx(hmod, ModuleName, ThreadId, HookId, Proc, Ansi) */
void nt_user_set_windows_hook_ex(struct call *c)
{
    int id = (int)arg(c, 3);
    if (id < -1 || id > 14 || !arg(c, 4)) {
        set_last_error(c, 1426);        /* ERROR_INVALID_HOOK_FILTER */
        done_value(c, 0);
        return;
    }
    for (int i = 0; i < NHOOK; i++) {
        struct hook *k = &hooks[i];
        if (k->h)
            continue;
        uint32_t o = heap_alloc(W32K_HOOK_SIZE);
        uint64_t h = o ? handle_make(TYPE_HOOK, o, 0) : 0;
        if (!h) {
            if (o)
                heap_free(o);
            break;
        }
        memset(k, 0, sizeof *k);
        k->h = h, k->obj = o, k->seq = ++hook_seq, k->pid = c->q.pid, k->id = id;
        k->ntid = (uint32_t)arg(c, 2), k->proc = arg(c, 4), k->hmod = arg(c, 0), k->ansi = arg(c, 5) != 0;
        k->owner = gui_thread(c);
        struct { uint16_t len, max; uint32_t pad; uint64_t buf; } u;
        if (arg(c, 1) && !peek(c->q.pid, arg(c, 1), &u, sizeof u) && u.buf && u.len) {
            k->modlen = u.len / 2 < 259 ? u.len / 2 : 259;
            if (peek(c->q.pid, u.buf, k->mod, (size_t)k->modlen * 2))
                k->modlen = 0;
        }
        memset(AREA(o), 0, W32K_HOOK_SIZE);
        A64(o) = h;                     /* (head.h) */
        A32(o + W32K_HOOK_HookId) = (uint32_t)id;
        A64(o + W32K_HOOK_Proc) = k->proc;
        A64(o + W32K_HOOK_ihmod) = k->hmod;
        *AREA(o + W32K_HOOK_Ansi) = (uint8_t)k->ansi;
        struct gthr *t = gui_thread(c);
        if (t)
            A64(o + W32K_THRDESKHEAD_pti) = SP(t->ti);
        hooks_flags();
        done_value(c, h);
        return;
    }
    set_last_error(c, 8);               /* ERROR_NOT_ENOUGH_MEMORY */
    done_value(c, 0);
}

static void hook_drop(int i)
{
    handle_drop(hooks[i].h);
    heap_free(hooks[i].obj);
    memset(&hooks[i], 0, sizeof hooks[i]);
}

void nt_user_unhook_windows_hook_ex(struct call *c)
{
    for (int i = 0; i < NHOOK; i++)
        if (hooks[i].h && hooks[i].h == arg(c, 0) && hooks[i].pid == c->q.pid) {
            hook_drop(i);
            hooks_flags();
            done_value(c, 1);
            return;
        }
    set_last_error(c, 1404);            /* ERROR_INVALID_HOOK_HANDLE */
    done_value(c, 0);
}

static void hooks_process_gone(int pid)
{
    for (int i = 0; i < NHOOK; i++)
        if (hooks[i].h && hooks[i].pid == pid)
            hook_drop(i);
    hooks_flags();
}

/* what lParam points at, for a hook and code: its size (0: lParam a value) */
static uint32_t hook_lp_size(int id, int code)
{
    switch (id) {
    case WH_MSGFILTER: case WH_SYSMSGFILTER: case WH_GETMESSAGE: return 48;    /* MSG */
    case WH_MOUSE: return 40;           /* MOUSEHOOKSTRUCTEX */
    case 13: case 14: return 32;        /* KBDLLHOOKSTRUCT, MSLLHOOKSTRUCT */
    case WH_CALLWNDPROC: return 32;     /* CWPSTRUCT */
    case WH_CALLWNDPROCRET: return 40;  /* CWPRETSTRUCT */
    case WH_CBT:
        return code == HCBT_MOVESIZE || code == HCBT_ACTIVATE ? 16 : code == HCBT_CLICKSKIPPED ? 40
             : code == HCBT_CREATEWND ? CS_SIZE + 8 : 0;
    }
    return 0;
}

/* ---- low-level hooks (WH_KEYBOARD_LL, WH_MOUSE_LL): an input event, as it comes, first to each such hook in
   the thread that set it (as a message sent to it, the newest hook first); nonzero from one: thrown away. Events
   wait their turn behind one being asked; a hook not answering in LL_TIMEOUT ms: as if 0 ---- */

#define LL_TIMEOUT 500

struct llev {
    struct llev *next;
    int key;
    uint64_t hwnd;
    int down, kind, button;
    uint32_t vk, scan, ch, when;
    int32_t a[4];
    int hooks[NHOOK], n, at;
    uint64_t deadline;
    struct sentmsg *sm;                 /* (asking now) */
};
static struct llev *llq, **llq_end = &llq;
static int ll_replaying;

static void ll_next(struct llev *ev);

static int ll_chain(int id, int *out)
{
    int n = 0;
    for (int i = 0; i < NHOOK; i++) {
        if (!hooks[i].h || hooks[i].id != id || !hooks[i].owner || hooks[i].owner->pid != hooks[i].pid)
            continue;
        int at = n++;
        while (at > 0 && hooks[out[at - 1]].seq < hooks[i].seq)
            out[at] = out[at - 1], at--;
        out[at] = i;
    }
    return n;
}

static void ll_queue(struct llev *ev)
{
    ev->next = 0;
    *llq_end = ev;
    llq_end = &ev->next;
    if (llq == ev)
        ll_next(ev);
}

/* the head event done (kept: given to NOT's input as it came), the next one's turn */
static void ll_pop(int keep)
{
    struct llev *ev = llq;
    if (!ev)
        return;
    if (!(llq = ev->next))
        llq_end = &llq;
    if (keep) {
        ll_replaying = 1;
        if (ev->key)
            win_key(ev->hwnd, ev->down, ev->vk, ev->scan, ev->ch);
        else
            win_pointer(ev->hwnd, ev->kind, ev->button, ev->a, ev->when);
        ll_replaying = 0;
    }
    free(ev);
    if (llq)
        ll_next(llq);
}

/* the event's next hook asked (in its thread), or the event on its way */
static void ll_next(struct llev *ev)
{
    while (ev->at < ev->n) {
        int i = ev->hooks[ev->at];
        struct gthr *t = hooks[i].h ? hooks[i].owner : 0;
        struct sentmsg *sm = t && t->pid == hooks[i].pid ? calloc(1, sizeof *sm) : 0;
        if (!sm) {
            ev->at++;
            continue;
        }
        sm->hook1 = i + 1, sm->code = 0 /* HC_ACTION */, sm->ll = ev;
        uint32_t now = now_ms();
        if (ev->key) {
            int alt = (keys[VK_MENU] & 0x80) && !(keys[VK_CONTROL] & 0x80);
            uint32_t ll[4] = { ev->vk & 0xFF, ev->scan & 0xFF,
                               ((ev->scan & 0x100) ? 1u : 0) | (alt ? 0x20u : 0) | (ev->down ? 0 : 0x80u), now };
            sm->wp = alt || (ev->vk & 0xFF) == VK_MENU || (ev->vk & 0xFF) == 0x79 ? (ev->down ? WM_SYSKEYDOWN : WM_SYSKEYUP)
                                                                                 : (ev->down ? WM_KEYDOWN : WM_KEYUP);
            memcpy(sm->ext, ll, sizeof ll);             /* KBDLLHOOKSTRUCT (dwExtraInfo 0) */
        } else {
            uint32_t top = live_wnd(ev->hwnd);
            int32_t *tr = top ? (int32_t *)AREA(WND(top, rcWindow)) : 0;
            int32_t pt[2] = { (tr ? tr[0] : 0) + ev->a[0], (tr ? tr[1] : 0) + ev->a[1] };
            static const uint32_t down[4] = { 0, 0x0201, 0x0204, 0x0207 }, up[4] = { 0, 0x0202, 0x0205, 0x0208 };
            int b = ev->button >= 1 && ev->button <= 3 ? ev->button : 0;
            sm->wp = ev->kind == BK_PTR_DOWN ? down[b] : ev->kind == BK_PTR_UP ? up[b] : ev->kind == BK_PTR_WHEEL ? 0x020A
                   : ev->kind == BK_PTR_HWHEEL ? 0x020E : 0x0200;
            uint32_t data = ev->kind == BK_PTR_WHEEL || ev->kind == BK_PTR_HWHEEL ? (uint32_t)(uint16_t)(int16_t)ev->button << 16 : 0;
            uint32_t ms[5] = { (uint32_t)pt[0], (uint32_t)pt[1], data, 0, now };
            memcpy(sm->ext, ms, sizeof ms);             /* MSLLHOOKSTRUCT */
        }
        ev->sm = sm;
        ev->deadline = (uint64_t)now + LL_TIMEOUT;
        if (!t->sent)
            t->sent_end = &t->sent;
        *t->sent_end = sm;
        t->sent_end = &sm->next;
        queue_bits(t);
        sent_deliver(t);
        return;
    }
    ll_pop(1);
}

static void ll_result(struct llev *ev, uint64_t r)
{
    if (llq != ev)
        return;
    ev->sm = 0;
    if (r) {
        ll_pop(0);
        return;
    }
    ev->at++;
    ll_next(ev);
}

/* (win_timers': a hook too slow: its answer no longer waited for) */
static void ll_tick(uint32_t now)
{
    struct llev *ev = llq;
    if (ev && ev->sm && (int32_t)(now - (uint32_t)ev->deadline) >= 0) {
        ev->sm->ll = 0;
        ll_result(ev, 0);
    }
}

static int ll_take(struct llev *proto, int id)
{
    int ch[NHOOK], n = ll_replaying ? 0 : ll_chain(id, ch);
    if (ll_replaying || (!n && !llq))
        return 0;
    struct llev *ev = malloc(sizeof *ev);
    if (!ev)
        return 0;
    *ev = *proto;
    memcpy(ev->hooks, ch, sizeof ch);
    ev->n = n, ev->at = 0, ev->sm = 0;
    ll_queue(ev);
    return 1;
}

static int ll_take_pointer(uint64_t hwnd, int kind, int button, const int32_t a[4], uint32_t when)
{
    struct llev p = { .key = 0, .hwnd = hwnd, .kind = kind, .button = button, .when = when };
    memcpy(p.a, a, 16);
    return ll_take(&p, WH_MOUSE_LL);
}

static int ll_take_key(uint64_t hwnd, int down, uint32_t vk, uint32_t scan, uint32_t ch)
{
    struct llev p = { .key = 1, .hwnd = hwnd, .down = down, .vk = vk, .scan = scan, .ch = ch };
    return ll_take(&p, WH_KEYBOARD_LL);
}

/* NtUserCallNextHookEx(code, wParam, lParam, ansi): the hook after the one running (ClientInfo's phkCurrent) */
struct nexthook { int id, code; uint64_t lp, lpcs; uint32_t size; };

static void next_hook_done(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct nexthook *n = state;
    uint64_t r = status ? 0 : hook_result(res, len);
    if (!status && n->size && len >= HA + n->size) {   /* (what the hook changed: back where it came from) */
        const uint8_t *x = (const uint8_t *)res + HA;
        if (n->id == WH_CBT && n->code == HCBT_CREATEWND) {
            poke(c->q.pid, n->lpcs + 32, x + 32, 16);           /* (cy cx y x) */
            poke(c->q.pid, n->lp + 8, x + CS_SIZE, 8);          /* (hwndInsertAfter) */
        } else if (n->id != WH_CALLWNDPROC && n->id != WH_CALLWNDPROCRET)
            poke(c->q.pid, n->lp, x, n->size);
    }
    callback_finish(c, r);
}

void nt_user_call_next_hook_ex(struct call *c)
{
    uint64_t cur = 0;
    int at = -1;
    if (c->q.teb)
        ci_peek(c->q.pid, c->q.teb, W32K_CLIENTINFO_phkCurrent, &cur, 8);
    for (int i = 0; i < NHOOK && cur; i++)
        if (hooks[i].h && SP(hooks[i].obj) == cur)
            at = i;
    if (at >= 0 && (hooks[at].id == WH_KEYBOARD_LL || hooks[at].id == WH_MOUSE_LL)) {
        done_value(c, 0);               /* (low-level ones: NOT asks each in its own thread, in turn) */
        return;
    }
    int ch[NHOOK], n = at < 0 ? 0 : hook_chain(c->q.pid, NT_ID(c->q.tid), hooks[at].id, ch), next = -1;
    for (int i = 0; i + 1 < n; i++)
        if (ch[i] == at)
            next = ch[i + 1];
    struct nexthook *nh = next >= 0 ? calloc(1, sizeof *nh) : 0;
    if (!nh) {
        done_value(c, 0);
        return;
    }
    nh->id = hooks[at].id, nh->code = (int)arg(c, 0), nh->lp = arg(c, 2);
    nh->size = hook_lp_size(nh->id, nh->code);
    uint8_t x[CS_SIZE + 8 + 1024];
    memset(x, 0, sizeof x);
    if (nh->size && nh->id == WH_CBT && nh->code == HCBT_CREATEWND) {   /* (CBT_CREATEWND: lpcs, hwndInsertAfter) */
        uint64_t cw[2];
        if (peek(c->q.pid, nh->lp, cw, 16) || peek(c->q.pid, cw[0], x, CS_SIZE))
            nh->size = 0;
        else
            nh->lpcs = cw[0], memcpy(x + CS_SIZE, &cw[1], 8);
    } else if (nh->size && peek(c->q.pid, nh->lp, x, nh->size))
        nh->size = 0;
    hook_call(c, next, nh->code, arg(c, 1), nh->lp, nh->size != 0, x, nh->size, next_hook_done, nh);
}

/* CallNextHookEx in a WH_CALLWNDPROC(RET) hook, as user32 passes it: NtUserMessageCall(hwnd, msg, wParam, lParam,
   &result, FNID_CALLWNDPROC(RET)); the hook after the one running with the CWPSTRUCT (CWPRETSTRUCT: lResult
   ClientInfo's dwHookData) remade from them, its result to *result */
static void next_wndproc_done(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    uint64_t *at = state, r = status ? 0 : hook_result(res, len);
    if (*at)
        poke(c->q.pid, *at, &r, 8);
    free(at);
    callback_finish(c, r);
}

static void next_wndproc_hook(struct call *c, int ret)
{
    uint64_t cur = 0, zero = 0;
    int at = -1, id = ret ? WH_CALLWNDPROCRET : WH_CALLWNDPROC;
    if (c->q.teb)
        ci_peek(c->q.pid, c->q.teb, W32K_CLIENTINFO_phkCurrent, &cur, 8);
    for (int i = 0; i < NHOOK && cur; i++)
        if (hooks[i].h && SP(hooks[i].obj) == cur && hooks[i].id == id)
            at = i;
    int ch[NHOOK], n = at < 0 ? 0 : hook_chain(c->q.pid, NT_ID(c->q.tid), id, ch), next = -1;
    for (int i = 0; i + 1 < n; i++)
        if (ch[i] == at)
            next = ch[i + 1];
    uint64_t *st = next >= 0 ? malloc(sizeof *st) : 0;
    if (!st) {                          /* (the last hook: nothing more, 0) */
        if (arg(c, 4))
            poke_lr(c->q.pid, arg(c, 4), &zero);
        done_value(c, 0);
        return;
    }
    *st = arg(c, 4);
    uint64_t lres = 0, v[5];
    if (ret && c->q.teb)
        ci_peek(c->q.pid, c->q.teb, W32K_CLIENTINFO_dwHookData, &lres, 8);
    int k = 0;
    if (ret)
        v[k++] = lres;
    v[k++] = arg(c, 3), v[k++] = arg(c, 2), v[k++] = (uint32_t)arg(c, 1), v[k++] = arg(c, 0);
    hook_call(c, next, 0 /* HC_ACTION */, 1, 0, 1, v, (uint32_t)(8 * k), next_wndproc_done, st);
}

/* NtUserCallMsgFilter(MSG *, code): WH_SYSMSGFILTER, then WH_MSGFILTER (TRUE: a hook took it) */
struct msgfilter { uint64_t at; int code, step; uint8_t msg[48]; };

static void msg_filter_done(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct msgfilter *f = state;
    if (!status && hook_result(res, len)) {
        callback_finish(c, 1);
        return;
    }
    if (f->step++ == 0 && hooked(c, WH_MSGFILTER)) {
        hook_first(c, WH_MSGFILTER, f->code, 0, 0, 1, f->msg, 48, msg_filter_done, f);
        return;
    }
    callback_finish(c, 0);
}

void nt_user_call_msg_filter(struct call *c)
{
    struct msgfilter *f = calloc(1, sizeof *f);
    if (!f || peek(c->q.pid, arg(c, 0), f->msg, 48)) {
        free(f);
        done_value(c, 0);
        return;
    }
    f->at = arg(c, 0), f->code = (int)arg(c, 1);
    if (hook_first(c, WH_SYSMSGFILTER, f->code, 0, 0, 1, f->msg, 48, msg_filter_done, f))
        return;
    f->step = 1;
    if (hook_first(c, WH_MSGFILTER, f->code, 0, 0, 1, f->msg, 48, msg_filter_done, f))
        return;
    free(f);
    done_value(c, 0);
}

/* an atom's name into the caller's UNICODE_STRING (truncated to fit, terminated): its length in characters */
static void atom_reply(struct call *c, uint16_t a, uint64_t ustr)
{
    struct { uint16_t len, max; uint32_t pad; uint64_t buf; } u;
    char num[8];
    const char *name = a >= 0xC000 && a - 0xC000 < NATOM ? atoms[a - 0xC000] : 0;
    if (a && a < 0xC000)                /* (an integer atom: "#" and its number, #32770 the dialogs' class) */
        snprintf(num, sizeof num, "#%u", a), name = num;
    if (!name || peek(c->q.pid, ustr, &u, sizeof u) || !u.buf || u.max < 2) {
        done_value(c, 0);
        return;
    }
    size_t n = strlen(name), room = u.max / 2 - 1;
    if (n > room)
        n = room;
    uint16_t wb[256];
    for (size_t i = 0; i < n && i < 255; i++)
        wb[i] = (uint8_t)name[i];
    wb[n] = 0;
    u.len = (uint16_t)(2 * n);
    if (poke(c->q.pid, u.buf, wb, 2 * (n + 1)) || poke(c->q.pid, ustr, &u, 4)) {
        done_value(c, 0);
        return;
    }
    done_value(c, n);
}

/* ---- the clipboard (win32k's, one for all NOT's processes): formats and their data (a clipboard data object's
   handle, NtUserConvertMemHandle's, for global memory; a GDI handle or a number otherwise); synthesized text
   formats (user32 converts them) and CF_LOCALE added at closing when it changed; WM_DESTROYCLIPBOARD to the old
   owner at emptying, WM_DRAWCLIPBOARD to the viewer at a change (notifications, as for 32-bit programs);
   delayed rendering (WM_RENDERFORMAT) by the owner when it is the asking thread. (The host desktop's clipboard:
   through the display backend, later) ---- */

#define ERROR_CLIPBOARD_NOT_OPEN 1418
#define WM_DESTROYCLIPBOARD 0x0307
#define WM_DRAWCLIPBOARD 0x0308
#define WM_CHANGECBCHAIN 0x030D
#define WM_RENDERFORMAT 0x0305
#define CF_TEXT 1
#define CF_BITMAP 2
#define CF_OEMTEXT 7
#define CF_DIB 8
#define CF_UNICODETEXT 13
#define CF_LOCALE 16
#define CLIP_DELAYED 0                  /* (an element's data: rendered later, by the owner) */
#define CLIP_SYNTH 1                    /* (made from another format, in user32) */

static struct clipel { uint32_t fmt; uint64_t data; int global, made; } clip[64];   /* (made: NOT's own bitmap) */
static int nclip;
static uint32_t clip_open_w, clip_owner_w, clip_viewer_w;
static struct gthr *clip_open_t;
static int clip_changed;
static uint32_t clip_seq;

/* clipboard data objects: handle 0x3C000000 | generation << 10 | index */
#define NCDATA 1024
static struct cdata { uint8_t *bytes; uint32_t size; uint16_t gen; int used; } cdata[NCDATA];

static uint64_t cdata_new(const void *bytes, uint32_t size)
{
    for (int i = 1; i < NCDATA; i++)
        if (!cdata[i].used) {
            uint8_t *b = malloc(size ? size : 1);
            if (!b)
                return 0;
            if (bytes)
                memcpy(b, bytes, size);
            cdata[i].bytes = b, cdata[i].size = size, cdata[i].used = 1;
            cdata[i].gen = (uint16_t)((cdata[i].gen + 1) & 0x3FFF);
            return 0x3C000000u | (uint32_t)cdata[i].gen << 10 | (uint32_t)i;
        }
    return 0;
}

static struct cdata *cdata_get(uint64_t h)
{
    uint32_t i = (uint32_t)h & 0x3FF;
    if ((h & ~0x00FFFFFFull) != 0x3C000000u || !i || !cdata[i].used || ((h >> 10) & 0x3FFF) != cdata[i].gen)
        return 0;
    return &cdata[i];
}

static void cdata_free(uint64_t h)
{
    struct cdata *d = cdata_get(h);
    if (d) {
        free(d->bytes);
        d->bytes = 0, d->used = 0;
    }
}

static struct clipel *clip_find(uint32_t fmt)
{
    for (int i = 0; i < nclip; i++)
        if (clip[i].fmt == fmt)
            return &clip[i];
    return 0;
}

static int clip_mine(struct call *c)
{
    return clip_open_t && clip_open_t == gui_thread(c);
}

static void clip_put(uint32_t fmt, uint64_t data, int global)
{
    struct clipel *e = clip_find(fmt);
    if (e) {
        if (e->global && e->data != data)
            cdata_free(e->data);
        if (e->made && e->data != data)
            gdi_bitmap_drop(e->data);
    } else if (nclip < 64)
        e = &clip[nclip++];
    else
        return;
    e->fmt = fmt, e->data = data, e->global = global, e->made = 0;
}

static void clip_empty_data(void)
{
    for (int i = 0; i < nclip; i++)
        if (clip[i].global)
            cdata_free(clip[i].data);
        else if (clip[i].made)
            gdi_bitmap_drop(clip[i].data);
    nclip = 0;
}

/* a synthesized CF_DIB or CF_BITMAP made from the other (rendered by now): NOT's, kept; 0: could not */
static struct clipel *clip_make_bitmap(uint32_t fmt, uint32_t src)
{
    struct clipel *s = clip_find(src);
    if (!s || s->data == CLIP_DELAYED || s->data == CLIP_SYNTH)
        return 0;
    if (fmt == CF_DIB) {
        uint32_t n = 0;
        uint8_t *d = gdi_bitmap_dib(s->data, &n);
        uint64_t h = d ? cdata_new(d, n) : 0;
        free(d);
        if (!h)
            return 0;
        clip_put(CF_DIB, h, 1);
    } else {
        struct cdata *d = s->global ? cdata_get(s->data) : 0;
        uint64_t h = d ? gdi_dib_bitmap(d->bytes, d->size) : 0;
        if (!h)
            return 0;
        clip_put(CF_BITMAP, h, 0);
        clip_find(CF_BITMAP)->made = 1;
    }
    return clip_find(fmt);
}

static void clip_notify(uint32_t w, uint32_t msg, uint64_t wp, uint64_t lp)
{
    if (w)
        post(w, msg, wp, lp);
}

/* (a window gone: the clipboard's references to it dropped) */
static void clip_window_gone(uint32_t w)
{
    if (clip_owner_w == w)
        clip_owner_w = 0;
    if (clip_open_w == w)
        clip_open_w = 0, clip_open_t = 0;
    if (clip_viewer_w == w)
        clip_viewer_w = 0;
}

/* (a process gone: the clipboard open by one of its threads closed) */
static void clip_process_gone(int pid)
{
    if (clip_open_t && clip_open_t->pid == pid)
        clip_open_t = 0, clip_open_w = 0;
}

/* ---- the host desktop's clipboard (its text), through the display helper (BKM_CLIP) ---- */

static char *clip_host_pending;         /* (the host's text, come while a program had the clipboard open) */
static size_t clip_host_pending_n;
static uint8_t *clip_img_pending;       /* (its image (PNG), likewise; add: with that text, not instead) */
static size_t clip_img_pending_n;
static int clip_img_pending_add;

/* the clipboard's text as UTF-8 with \n lines (a Windows program's: CF_UNICODETEXT, else CF_TEXT as Latin-1);
   0: none, or not rendered yet (delayed) */
static char *clip_text_utf8(size_t *n)
{
    struct clipel *e = clip_find(CF_UNICODETEXT);
    struct cdata *d = e && e->global ? cdata_get(e->data) : 0;
    int wide = d != 0;
    if (!d) {
        e = clip_find(CF_TEXT);
        d = e && e->global ? cdata_get(e->data) : 0;
    }
    if (!d)
        return 0;
    size_t units = wide ? d->size / 2 : d->size;
    char *o = malloc(units * 3 + 1);
    if (!o)
        return 0;
    size_t k = 0;
    const uint16_t *w = (const uint16_t *)d->bytes;
    for (size_t i = 0; i < units; i++) {
        uint32_t ch = wide ? w[i] : d->bytes[i];
        if (!ch)
            break;
        if (wide && ch >= 0xD800 && ch < 0xDC00 && i + 1 < units && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000)
            ch = 0x10000 + ((ch - 0xD800) << 10) + (w[++i] - 0xDC00u);
        if (ch == '\r' && (wide ? (i + 1 < units && w[i + 1] == '\n') : (i + 1 < units && d->bytes[i + 1] == '\n')))
            continue;                   /* (CR LF: the host's \n) */
        k += utf8(ch, o + k);
    }
    o[k] = 0;
    *n = k;
    return o;
}

static void clip_host_apply(const char *u8, size_t n)
{
    uint16_t *w = malloc((2 * n + 1) * 2);
    if (!w)
        return;
    size_t k = 0;
    const unsigned char *p = (const unsigned char *)u8, *end = p + n;
    while (p < end) {                   /* (UTF-8 to UTF-16, \n to CR LF) */
        uint32_t ch = *p++;
        if (ch >= 0xC0) {
            int more = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1;
            ch &= 0x3Fu >> more;
            while (more-- && p < end && (*p & 0xC0) == 0x80)
                ch = ch << 6 | (*p++ & 0x3F);
        }
        if (!ch)
            break;
        if (ch == '\n' && !(k && w[k - 1] == '\r'))
            w[k++] = '\r';
        if (ch >= 0x10000) {
            ch -= 0x10000;
            w[k++] = (uint16_t)(0xD800 | ch >> 10);
            w[k++] = (uint16_t)(0xDC00 | (ch & 0x3FF));
        } else
            w[k++] = (uint16_t)ch;
    }
    w[k++] = 0;
    uint64_t h = cdata_new(w, (uint32_t)(k * 2));
    free(w);
    if (!h)
        return;
    if (clip_owner_w)
        clip_notify(clip_owner_w, WM_DESTROYCLIPBOARD, 0, 0);
    clip_empty_data();
    clip_owner_w = 0;
    clip_put(CF_UNICODETEXT, h, 1);
    uint32_t lcid = 0x409;
    uint64_t lh = cdata_new(&lcid, 4);
    if (lh)
        clip_put(CF_LOCALE, lh, 1);
    clip_put(CF_TEXT, CLIP_SYNTH, 0);
    clip_put(CF_OEMTEXT, CLIP_SYNTH, 0);
    clip_seq++;
    clip_notify(clip_viewer_w, WM_DRAWCLIPBOARD, 0, 0);
}

/* the host's image (PNG) as CF_DIB (CF_BITMAP made from it when asked); add: beside the text it just gave */
static void clip_image_apply(const uint8_t *png, size_t n, int add)
{
    int w, h;
    uint32_t *px = png_decode(png, n, &w, &h), dn = 0;
    uint8_t *d = px ? gdi_pixels_dib(px, w, h, &dn) : 0;
    free(px);
    uint64_t hd = d ? cdata_new(d, dn) : 0;
    free(d);
    if (!hd)
        return;
    if (!add) {
        if (clip_owner_w)
            clip_notify(clip_owner_w, WM_DESTROYCLIPBOARD, 0, 0);
        clip_empty_data();
        clip_owner_w = 0;
    }
    clip_put(CF_DIB, hd, 1);
    clip_put(CF_BITMAP, CLIP_SYNTH, 0);
    clip_seq++;
    clip_notify(clip_viewer_w, WM_DRAWCLIPBOARD, 0, 0);
}

/* NOT's clipboard's image as PNG (a CF_DIB, else a CF_BITMAP, not delayed); 0: none */
static uint8_t *clip_png(size_t *n)
{
    struct clipel *e = clip_find(CF_DIB), *b = clip_find(CF_BITMAP);
    struct cdata *d = e && e->global && e->data != CLIP_DELAYED && e->data != CLIP_SYNTH ? cdata_get(e->data) : 0;
    uint8_t *own = 0;
    uint32_t on = 0;
    if (!d && b && b->data != CLIP_DELAYED && b->data != CLIP_SYNTH)
        own = gdi_bitmap_dib(b->data, &on);
    int32_t w, h;
    uint32_t *px = d ? gdi_dib_pixels(d->bytes, d->size, &w, &h) : own ? gdi_dib_pixels(own, on, &w, &h) : 0;
    free(own);
    uint8_t *png = px ? png_encode(px, w, h, n) : 0;
    free(px);
    return png;
}

/* the host's clipboard changed to this image (PNG): NOT's now, or once nobody has it open */
void win_clip_host_image(const uint8_t *png, size_t n, int add)
{
    if (clip_open_t) {
        if (!add) {
            free(clip_host_pending);
            clip_host_pending = 0;
        }
        free(clip_img_pending);
        clip_img_pending = malloc(n ? n : 1);
        clip_img_pending_n = clip_img_pending ? n : 0, clip_img_pending_add = add;
        if (clip_img_pending)
            memcpy(clip_img_pending, png, n);
        return;
    }
    clip_image_apply(png, n, add);
}

/* the host's clipboard changed to this text: NOT's now (once nobody has it open) */
void win_clip_host(const char *u8, size_t n)
{
    if (clip_open_t) {
        free(clip_img_pending);         /* (a new offer: an image before it gone) */
        clip_img_pending = 0;
        free(clip_host_pending);
        clip_host_pending = malloc(n ? n : 1);
        clip_host_pending_n = clip_host_pending ? n : 0;
        if (clip_host_pending)
            memcpy(clip_host_pending, u8, n);
        return;
    }
    clip_host_apply(u8, n);
}

/* NtUserOpenClipboard(hwnd, unused) */
void nt_user_open_clipboard(struct call *c)
{
    uint32_t w = arg(c, 0) ? live_wnd(arg(c, 0)) : 0;
    struct gthr *t = gui_thread(c);
    if ((arg(c, 0) && !w) || !t) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    if (clip_open_t && !(clip_open_t == t && clip_open_w == w)) {
        if (clip_open_w != w || clip_open_t != t) {
            set_last_error(c, 5);       /* ERROR_ACCESS_DENIED: another has it open */
            done_value(c, 0);
            return;
        }
    }
    clip_open_w = w, clip_open_t = t;
    done_value(c, 1);
}

/* NtUserCloseClipboard(): the synthesized formats added, the viewer told, if it changed */
void nt_user_close_clipboard(struct call *c)
{
    if (!clip_mine(c)) {
        set_last_error(c, ERROR_CLIPBOARD_NOT_OPEN);
        done_value(c, 0);
        return;
    }
    clip_open_w = 0, clip_open_t = 0;
    if (clip_changed) {
        clip_changed = 0;
        int text = clip_find(CF_TEXT) != 0, oem = clip_find(CF_OEMTEXT) != 0, uni = clip_find(CF_UNICODETEXT) != 0;
        if ((text || oem || uni) && !clip_find(CF_LOCALE)) {
            uint32_t lcid = 0x409;
            uint64_t h = cdata_new(&lcid, 4);
            if (h)
                clip_put(CF_LOCALE, h, 1);
        }
        if (!text && (uni || oem))
            clip_put(CF_TEXT, CLIP_SYNTH, 0);
        if (!oem && (uni || text))
            clip_put(CF_OEMTEXT, CLIP_SYNTH, 0);
        if (!uni && (text || oem))
            clip_put(CF_UNICODETEXT, CLIP_SYNTH, 0);
        int bmp = clip_find(CF_BITMAP) != 0, dib = clip_find(CF_DIB) != 0;
        if (bmp && !dib)                /* (made at the first GetClipboardData of it) */
            clip_put(CF_DIB, CLIP_SYNTH, 0);
        if (dib && !bmp)
            clip_put(CF_BITMAP, CLIP_SYNTH, 0);
        clip_notify(clip_viewer_w, WM_DRAWCLIPBOARD, 0, 0);
        size_t n = 0, pn = 0;
        char *t = clip_text_utf8(&n);   /* (the host's clipboard offers it, and the image; neither: not ours there) */
        uint8_t *png = clip_png(&pn);
        if (t || !png)
            display_clip_offer(t, n);
        if (png)
            display_clip_image(png, pn, t != 0);
        free(t);
        free(png);
        free(clip_host_pending);        /* (the program's change came after the host's) */
        clip_host_pending = 0;
        free(clip_img_pending);
        clip_img_pending = 0;
    } else {
        if (clip_host_pending)
            clip_host_apply(clip_host_pending, clip_host_pending_n);
        if (clip_img_pending)
            clip_image_apply(clip_img_pending, clip_img_pending_n, clip_host_pending && clip_img_pending_add);
        free(clip_host_pending);
        clip_host_pending = 0;
        free(clip_img_pending);
        clip_img_pending = 0;
    }
    done_value(c, 1);
}

/* NtUserEmptyClipboard(): its data freed, the opener the owner now */
void nt_user_empty_clipboard(struct call *c)
{
    if (!clip_mine(c)) {
        set_last_error(c, ERROR_CLIPBOARD_NOT_OPEN);
        done_value(c, 0);
        return;
    }
    clip_empty_data();
    if (clip_owner_w)
        clip_notify(clip_owner_w, WM_DESTROYCLIPBOARD, 0, 0);
    clip_owner_w = clip_open_w;
    clip_seq++;
    clip_changed = 1;
    done_value(c, 1);
}

/* NtUserSetClipboardData(fmt, data, SETCLIPBDATA *{ fGlobalHandle, fIncSerialNumber }): data 0: delayed */
void nt_user_set_clipboard_data(struct call *c)
{
    uint32_t fmt = (uint32_t)arg(c, 0), scd[2] = { 0, 0 };
    if (peek(c->q.pid, arg(c, 2), scd, 8)) {
        done_value(c, 0);
        return;
    }
    if (!fmt || !clip_open_t) {
        set_last_error(c, ERROR_CLIPBOARD_NOT_OPEN);
        done_value(c, 0);
        return;
    }
    uint64_t h = arg(c, 1);
    if (h) {
        clip_put(fmt, h, scd[0] != 0);
        if (scd[1])
            clip_seq++;
        clip_changed = 1;
    } else
        clip_put(fmt, CLIP_DELAYED, 0);
    done_value(c, h);
}

/* NtUserGetClipboardData(fmt, GETCLIPBDATA *{ uFmtRet, fGlobalHandle, hLocale/hPalette }) */
struct clipget { uint32_t fmt, src; uint64_t gcd; };

static void clip_get_reply(struct call *c, uint32_t fmt, uint32_t src, uint64_t gcd)
{
    struct clipel *e = clip_find(src);
    if (src != fmt && (fmt == CF_DIB || fmt == CF_BITMAP))
        e = clip_make_bitmap(fmt, src);
    if (!e || e->data == CLIP_DELAYED || e->data == CLIP_SYNTH) {
        callback_finish(c, 0);
        return;
    }
    uint8_t g[16] = { 0 };
    *(uint32_t *)g = e->fmt;
    *(uint32_t *)(g + 4) = (uint32_t)e->global;
    struct clipel *l = fmt == CF_TEXT ? clip_find(CF_LOCALE) : 0;
    if (l && l->data != CLIP_DELAYED)
        *(uint64_t *)(g + 8) = l->data;
    callback_finish(c, poke(c->q.pid, gcd, g, 16) ? 0 : e->data);
}

static void clip_rendered(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    struct clipget *s = state;
    cbwnd_clear(c);
    clip_get_reply(c, s->fmt, s->src, s->gcd);
    free(s);
}

static void clip_rendered_other(struct call *c, void *state, uint64_t r)
{
    (void)r;
    struct clipget *s = state;
    clip_get_reply(c, s->fmt, s->src, s->gcd);
    free(s);
}

void nt_user_get_clipboard_data(struct call *c)
{
    uint32_t fmt = (uint32_t)arg(c, 0), src = fmt;
    if (!clip_mine(c)) {
        set_last_error(c, ERROR_CLIPBOARD_NOT_OPEN);
        done_value(c, 0);
        return;
    }
    struct clipel *e = clip_find(fmt);
    if (!e) {
        done_value(c, 0);
        return;
    }
    if (e->data == CLIP_SYNTH && (fmt == CF_TEXT || fmt == CF_OEMTEXT || fmt == CF_UNICODETEXT)) {
        static const uint32_t order[3] = { CF_UNICODETEXT, CF_TEXT, CF_OEMTEXT };
        for (int i = 0; i < 3; i++) {
            struct clipel *x = clip_find(order[i]);
            if (x && x->data != CLIP_SYNTH) {
                src = order[i];
                break;
            }
        }
    } else if (e->data == CLIP_SYNTH && (fmt == CF_DIB || fmt == CF_BITMAP))
        src = fmt == CF_DIB ? CF_BITMAP : CF_DIB;  /* (rendered first if delayed; made from it then) */
    e = clip_find(src);
    if (e && e->data == CLIP_DELAYED && clip_owner_w) {        /* (the owner renders it: WM_RENDERFORMAT) */
        if (thread_of(clip_owner_w) == gui_thread(c)) {
            struct clipget *s = calloc(1, sizeof *s);
            if (s) {
                s->fmt = fmt, s->src = src, s->gcd = arg(c, 1);
                wnd_call(c, clip_owner_w, WM_RENDERFORMAT, src, 0, 0, -1, clip_rendered, s);
                return;
            }
        } else {                        /* (another thread's: sent it, this one waiting) */
            struct clipget *s = calloc(1, sizeof *s);
            if (s) {
                s->fmt = fmt, s->src = src, s->gcd = arg(c, 1);
                if (!send_other_then(c, clip_owner_w, WM_RENDERFORMAT, src, 0, clip_rendered_other, s))
                    return;
                free(s);
            }
        }
    }
    clip_get_reply(c, fmt, src, arg(c, 1));
}

/* NtUserCountClipboardFormats(), NtUserIsClipboardFormatAvailable(fmt), NtUserGetClipboardSequenceNumber() */
void nt_user_count_clipboard_formats(struct call *c) { done_value(c, (uint64_t)nclip); }
void nt_user_is_clipboard_format_available(struct call *c) { done_value(c, clip_find((uint32_t)arg(c, 0)) != 0); }
void nt_user_get_clipboard_sequence_number(struct call *c) { done_value(c, clip_seq); }

/* NtUserGetClipboardOwner(), NtUserGetOpenClipboardWindow(), NtUserGetClipboardViewer() */
void nt_user_get_clipboard_owner(struct call *c) { done_value(c, clip_owner_w ? hwnd_of(clip_owner_w) : 0); }
void nt_user_get_open_clipboard_window(struct call *c) { done_value(c, clip_open_w ? hwnd_of(clip_open_w) : 0); }
void nt_user_get_clipboard_viewer(struct call *c) { done_value(c, clip_viewer_w ? hwnd_of(clip_viewer_w) : 0); }

/* NtUserGetPriorityClipboardFormat(UINT *list, n): the first there; -1 none of them; 0 the clipboard empty */
void nt_user_get_priority_clipboard_format(struct call *c)
{
    int n = (int)arg(c, 1);
    if (!nclip) {
        done_value(c, 0);
        return;
    }
    uint32_t f[64];
    if (n < 0 || n > 64 || (n && peek(c->q.pid, arg(c, 0), f, (size_t)n * 4))) {
        done_value(c, (uint64_t)-1);
        return;
    }
    for (int i = 0; i < n; i++)
        if (clip_find(f[i])) {
            done_value(c, f[i]);
            return;
        }
    done_value(c, (uint64_t)(int64_t)-1);
}

/* NtUserSetClipboardViewer(hwnd): the one before returned (the new one passes messages on to it) */
void nt_user_set_clipboard_viewer(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    if (!w) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    uint64_t prev = clip_viewer_w ? hwnd_of(clip_viewer_w) : 0;
    clip_viewer_w = w;
    clip_notify(w, WM_DRAWCLIPBOARD, 0, 0);
    done_value(c, prev);
}

/* NtUserChangeClipboardChain(remove, next) */
void nt_user_change_clipboard_chain(struct call *c)
{
    uint32_t rm = live_wnd(arg(c, 0));
    if (!rm || !clip_viewer_w) {
        done_value(c, 0);
        return;
    }
    if (rm == clip_viewer_w)
        clip_viewer_w = arg(c, 1) ? live_wnd(arg(c, 1)) : 0;
    clip_notify(clip_viewer_w, WM_CHANGECBCHAIN, arg(c, 0), arg(c, 1));
    done_value(c, clip_viewer_w != 0);
}

/* NtUserConvertMemHandle(data, size): a clipboard data object of those bytes */
void nt_user_convert_mem_handle(struct call *c)
{
    uint32_t n = (uint32_t)arg(c, 1);
    uint8_t *b = n <= (64u << 20) ? malloc(n ? n : 1) : 0;
    if (!b || (n && peek(c->q.pid, arg(c, 0), b, n))) {
        free(b);
        done_value(c, 0);
        return;
    }
    uint64_t h = cdata_new(b, n);
    free(b);
    done_value(c, h);
}

/* NtUserCreateLocalMemHandle(handle, buffer, size, *size): its bytes (as many as fit), its size */
void nt_user_create_local_mem_handle(struct call *c)
{
    struct cdata *d = cdata_get(arg(c, 0));
    if (!d) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    uint32_t n = (uint32_t)arg(c, 2);
    if (n > d->size)
        n = d->size;
    if ((arg(c, 3) && poke(c->q.pid, arg(c, 3), &d->size, 4)) || (n && poke(c->q.pid, arg(c, 1), d->bytes, n))) {
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    done(c, STATUS_SUCCESS);
}

/* NtUserGetClipboardFormatName(fmt, buffer, max chars): a registered format's name (0xC000 up) */
void nt_user_get_clipboard_format_name(struct call *c)
{
    uint32_t fmt = (uint32_t)arg(c, 0);
    int max = (int)arg(c, 2);
    const char *name = fmt >= 0xC000 && fmt <= 0xFFFF && fmt - 0xC000 < NATOM ? atoms[fmt - 0xC000] : 0;
    if (!name || max < 1 || !arg(c, 1)) {
        if (name)
            set_last_error(c, 87);
        done_value(c, 0);
        return;
    }
    uint16_t wb[256];
    int n = (int)strlen(name);
    if (n > max - 1)
        n = max - 1;
    if (n > 255)
        n = 255;
    for (int i = 0; i < n; i++)
        wb[i] = (uint8_t)name[i];
    wb[n] = 0;
    done_value(c, poke(c->q.pid, arg(c, 1), wb, 2 * ((size_t)n + 1)) ? 0 : (uint64_t)n);
}

/* EnumClipboardFormats (NtUserCallOneParam 37): the first (0) or the one after fmt */
static uint32_t clip_enum(struct call *c, uint32_t fmt)
{
    if (!clip_mine(c)) {
        set_last_error(c, ERROR_CLIPBOARD_NOT_OPEN);
        return 0;
    }
    if (!fmt)
        return nclip ? clip[0].fmt : 0;
    struct clipel *e = clip_find(fmt);
    return e && e + 1 < clip + nclip ? e[1].fmt : 0;
}

/* ---- scroll bars: the window's (SB_HORZ, SB_VERT: its SBINFO in the desktop heap, user32 reads it; drawn in
   the frame) and the controls' (SB_CTL: SBWND's SBCALC, in the window's extra bytes; they draw themselves) ---- */

#define WS_VSCROLL 0x00200000u
#define WS_HSCROLL 0x00100000u
#define SIF_RANGE 0x1u
#define SIF_PAGE 0x2u
#define SIF_POS 0x4u
#define SIF_DISABLENOSCROLL 0x8u
#define SIF_TRACKPOS 0x10u

/* the bars user32's loop is tracking: their parts' states (pressed: STATE_SYSTEM_PRESSED) and the thumb's
   track position, kept for it (SetScrollBarInfo) and given back (GetScrollBarInfo, SBGetParms' SIF_TRACKPOS) */
#define NSBSTATE 32
static struct sbstate { uint32_t w; int bar; int32_t track; uint32_t st[6]; } sbstate[NSBSTATE];

static struct sbstate *sbstate_of(uint32_t w, int bar, int make)
{
    struct sbstate *f = 0;
    for (int i = 0; i < NSBSTATE; i++) {
        if (sbstate[i].w == w && sbstate[i].bar == bar)
            return &sbstate[i];
        if (!f && !sbstate[i].w)
            f = &sbstate[i];
    }
    if (!make || !f)
        return 0;
    memset(f, 0, sizeof *f);
    f->w = w, f->bar = bar;
    return f;
}

static void sbstate_gone(uint32_t w)
{
    for (int i = 0; i < NSBSTATE; i++)
        if (sbstate[i].w == w)
            sbstate[i].w = 0;
}

/* a bar's SBDATA (posMin, posMax, page, pos): its offset (0: none; make: the window's SBINFO made, 0-100) */
static uint32_t sbdata(uint32_t w, int bar, int make)
{
    if (bar == 2)                       /* SB_CTL: SBWND (fVert, wDisableFlags, then SBCALC) */
        return A32(WND(w, cbwndExtra)) >= 8 + 16 ? w + W32K_WND_SIZE + 8 : 0;
    if (bar != 0 && bar != 1)
        return 0;
    uint64_t sb = A64(WND(w, pSBInfo));
    if (!sb) {
        uint32_t o = make ? heap_alloc(36) : 0;
        if (!o)
            return 0;
        A32(o + 8) = A32(o + 24) = 100; /* (posMax: Windows' default range) */
        A64(WND(w, pSBInfo)) = sb = SP(o);
    }
    return OFF(sb) + 4 + 16 * (uint32_t)bar;
}

static int sb_scrollable(uint32_t d)
{
    int32_t mn = (int32_t)A32(d), mx = (int32_t)A32(d + 4), pg = (int32_t)A32(d + 8);
    return mn < mx - (pg > 1 ? pg - 1 : 0);
}

/* the bar's rectangle (window coordinates), its arrows' size; 0: not shown */
static int sb_rect(uint32_t w, int bar, int32_t r[4], int32_t *arrow)
{
    uint32_t st = A32(WND(w, style));
    if (!(st & (bar ? WS_VSCROLL : WS_HSCROLL)))
        return 0;
    int32_t *rw = (int32_t *)AREA(WND(w, rcWindow)), *rcl = (int32_t *)AREA(WND(w, rcClient));
    if (bar) {
        r[0] = rcl[2] - rw[0], r[1] = rcl[1] - rw[1], r[2] = r[0] + met(2), r[3] = rcl[3] - rw[1];
        *arrow = met(20);               /* SM_CYVSCROLL */
    } else {
        r[0] = rcl[0] - rw[0], r[1] = rcl[3] - rw[1], r[2] = rcl[2] - rw[0], r[3] = r[1] + met(3);
        *arrow = met(21);               /* SM_CXHSCROLL */
    }
    int32_t len = bar ? r[3] - r[1] : r[2] - r[0];
    if (*arrow > len / 2)
        *arrow = len / 2;
    return r[2] > r[0] && r[3] > r[1];
}

/* the thumb, from the track's start (0 size: none) */
static void sb_thumb(uint32_t d, int32_t track, int32_t thick, int32_t *at, int32_t *size)
{
    int32_t mn = (int32_t)A32(d), mx = (int32_t)A32(d + 4), pg = (int32_t)A32(d + 8), pos = (int32_t)A32(d + 12);
    int64_t range = (int64_t)mx - mn + 1;
    *at = *size = 0;
    if (!sb_scrollable(d) || track < 8)
        return;
    int32_t sz = pg > 0 ? (int32_t)(track * (int64_t)pg / range) : thick;
    int32_t least = thick / 2 > 8 ? thick / 2 : 8;
    if (sz < least)
        sz = least;
    if (sz > track)
        sz = track;
    int64_t span = range - (pg > 0 ? pg : 1);
    *size = sz;
    *at = span > 0 ? (int32_t)((track - sz) * ((int64_t)pos - mn) / span) : 0;
    if (*at < 0)
        *at = 0;
    if (*at > track - sz)
        *at = track - sz;
}

static void sb_paint_one(uint32_t w, int bar)
{
    int32_t r[4], arrow;
    uint32_t d = sbdata(w, bar, 0);
    if (!sb_rect(w, bar, r, &arrow))
        return;
    int on = d && sb_scrollable(d) && !(d && (A32(OFF(A64(WND(w, pSBInfo)))) & (bar ? 0xC : 0x3)) == (bar ? 0xCu : 0x3u));
    int32_t a[4], b[4], t[4];
    if (bar) {
        int32_t aa[4] = { r[0], r[1], r[2], r[1] + arrow }, bb[4] = { r[0], r[3] - arrow, r[2], r[3] };
        int32_t tt[4] = { r[0], r[1] + arrow, r[2], r[3] - arrow };
        memcpy(a, aa, 16), memcpy(b, bb, 16), memcpy(t, tt, 16);
    } else {
        int32_t aa[4] = { r[0], r[1], r[0] + arrow, r[3] }, bb[4] = { r[2] - arrow, r[1], r[2], r[3] };
        int32_t tt[4] = { r[0] + arrow, r[1], r[2] - arrow, r[3] };
        memcpy(a, aa, 16), memcpy(b, bb, 16), memcpy(t, tt, 16);
    }
    caption_button(w, a, bar ? '5' : '3', on);
    caption_button(w, b, bar ? '6' : '4', on);
    if (t[2] <= t[0] || t[3] <= t[1])
        return;
    if (syscolor(C_BTNHIGHLIGHT) == syscolor(5 /* COLOR_WINDOW */))  /* (user32's track, its CTLCOLOR_SCROLLBAR) */
        gdi_frame_dither(w, t, syscolor(15 /* COLOR_3DFACE */), syscolor(C_BTNHIGHLIGHT));
    else
        gdi_frame_fill(w, t, syscolor(0 /* COLOR_SCROLLBAR */));
    int32_t at, size;
    if (!on)
        return;
    sb_thumb(d, bar ? t[3] - t[1] : t[2] - t[0], bar ? t[2] - t[0] : t[3] - t[1], &at, &size);
    if (!size)
        return;
    int32_t th[4] = { t[0], t[1], t[2], t[3] };
    if (bar)
        th[1] = t[1] + at, th[3] = th[1] + size;
    else
        th[0] = t[0] + at, th[2] = th[0] + size;
    ring(w, th, syscolor(C_3DLIGHT), syscolor(C_3DDKSHADOW));
    ring(w, th, syscolor(C_BTNHIGHLIGHT), syscolor(C_BTNSHADOW));
    gdi_frame_fill(w, th, syscolor(C_BTNFACE));
}

static void scrollbars_paint(uint32_t w)
{
    sb_paint_one(w, 0);
    sb_paint_one(w, 1);
    uint32_t st = A32(WND(w, style));
    if ((st & WS_VSCROLL) && (st & WS_HSCROLL)) {   /* (the corner between them) */
        int32_t v[4], h[4], a;
        if (sb_rect(w, 1, v, &a) && sb_rect(w, 0, h, &a)) {
            int32_t k[4] = { v[0], h[1], v[2], h[3] };
            gdi_frame_fill(w, k, syscolor(C_BTNFACE));
        }
    }
}

/* SCROLLINFO (cbSize, fMask, nMin, nMax, nPage, nPos, nTrackPos) into a bar's SBDATA, clamped as Windows */
static void sb_set(uint32_t d, const uint32_t *si)
{
    uint32_t m = si[1];
    if (m & SIF_RANGE)
        A32(d) = si[2], A32(d + 4) = si[3];
    int32_t mn = (int32_t)A32(d), mx = (int32_t)A32(d + 4);
    if (mx < mn)
        A32(d + 4) = (uint32_t)(mx = mn);
    if (m & SIF_PAGE)
        A32(d + 8) = si[4];
    int64_t pg = (int32_t)A32(d + 8), range = (int64_t)mx - mn + 1;
    if (pg < 0)
        pg = 0;
    if (pg > range)
        pg = range;
    A32(d + 8) = (uint32_t)pg;
    if (m & SIF_POS)
        A32(d + 12) = si[5];
    int64_t pos = (int32_t)A32(d + 12), top = (int64_t)mx - (pg > 1 ? pg - 1 : 0);
    if (pos > top)
        pos = top;
    if (pos < mn)
        pos = mn;
    A32(d + 12) = (uint32_t)pos;
}

/* NtUserSetScrollInfo(hwnd, bar, SCROLLINFO *, redraw): the bar's position; a window's bar shown or hidden
   with its range (SIF_DISABLENOSCROLL: kept, disabled), its frame anew */
void nt_user_set_scroll_info(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int bar = (int)arg(c, 1);
    uint32_t si[7];
    uint32_t d = w ? sbdata(w, bar, 1) : 0;
    if (!d || peek(c->q.pid, arg(c, 2), si, sizeof si) || (si[0] != 28 && si[0] != 24)) {
        set_last_error(c, 87);
        done_value(c, 0);
        return;
    }
    sb_set(d, si);
    uint64_t pos = (uint64_t)(int64_t)(int32_t)A32(d + 12);
    if (bar == 2) {                     /* (the control draws itself) */
        if (arg(c, 3))
            invalidate(w, 0, 0);
        done_value(c, pos);
        return;
    }
    if (si[1] & (SIF_RANGE | SIF_PAGE)) {
        uint32_t st = A32(WND(w, style)), f = bar ? WS_VSCROLL : WS_HSCROLL;
        int want = sb_scrollable(d) || (si[1] & SIF_DISABLENOSCROLL);
        if (want != ((st & f) != 0)) {
            A32(WND(w, style)) = want ? st | f : st & ~f;
            frame_changed_v(c, w, pos);
            return;
        }
    }
    if (arg(c, 3))
        nc_paint(w);
    done_value(c, pos);
}

/* NtUserSBGetParms(hwnd, bar, SBDATA *, SCROLLINFO *): the bar's, as its mask asks */
void nt_user_sb_get_parms(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    uint32_t si[7];
    uint32_t d = w ? sbdata(w, (int)arg(c, 1), 0) : 0;
    if (!d || peek(c->q.pid, arg(c, 3), si, sizeof si)) {
        done_value(c, 0);
        return;
    }
    if (si[1] & SIF_RANGE)
        si[2] = A32(d), si[3] = A32(d + 4);
    if (si[1] & SIF_PAGE)
        si[4] = A32(d + 8);
    if (si[1] & SIF_POS)
        si[5] = A32(d + 12);
    if (si[1] & SIF_TRACKPOS) {
        struct sbstate *k = sbstate_of(w, (int)arg(c, 1), 0);
        si[6] = k ? (uint32_t)k->track : A32(d + 12);
    }
    done_value(c, poke(c->q.pid, arg(c, 3), si, si[0] == 24 ? 24 : 28) ? 0 : 1);
}

/* NtUserShowScrollBar(hwnd, bar (SB_BOTH 3), show) */
void nt_user_show_scroll_bar(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int bar = (int)arg(c, 1);
    if (!w || bar < 0 || bar > 3) {
        done_value(c, 0);
        return;
    }
    if (bar == 2) {                     /* (a control: shown or hidden itself) */
        show_cmd(c, w, arg(c, 2) ? 8 /* SW_SHOWNA */ : 0, 1);
        return;
    }
    uint32_t f = (bar == 0 ? WS_HSCROLL : bar == 1 ? WS_VSCROLL : WS_HSCROLL | WS_VSCROLL);
    uint32_t st = A32(WND(w, style)), ns = arg(c, 2) ? st | f : st & ~f;
    sbdata(w, 1, 1);
    if (ns == st) {
        done_value(c, 1);
        return;
    }
    A32(WND(w, style)) = ns;
    frame_changed(c, w);
}

/* NtUserEnableScrollBar(hwnd, bar, ESB_* arrows): SBINFO's WSBflags (Horz's two bits, Vert's two above) */
void nt_user_enable_scroll_bar(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int bar = (int)arg(c, 1);
    uint32_t fl = (uint32_t)arg(c, 2) & 3;
    if (!w || bar < 0 || bar > 3) {
        done_value(c, 0);
        return;
    }
    if (bar == 2) {
        if (A32(WND(w, cbwndExtra)) >= 8)
            A32(w + W32K_WND_SIZE + 4) = fl;
        invalidate(w, 0, 0);
        done_value(c, 1);
        return;
    }
    if (!sbdata(w, 1, 1)) {
        done_value(c, 0);
        return;
    }
    uint32_t sb = OFF(A64(WND(w, pSBInfo))), old = A32(sb);
    if (bar == 0 || bar == 3)
        A32(sb) = (A32(sb) & ~3u) | fl;
    if (bar == 1 || bar == 3)
        A32(sb) = (A32(sb) & ~0xCu) | fl << 2;
    if (A32(sb) != old)
        nc_paint(w);
    done_value(c, A32(sb) != old);
}

/* NtUserGetScrollBarInfo(hwnd, OBJID_HSCROLL -6 / OBJID_VSCROLL -5 / OBJID_CLIENT -4, SCROLLBARINFO *) */
/* NtUserSetScrollBarInfo(hwnd, idObject, SETSCROLLBARINFO { nTrackPos, reserved, rgstate[6] }) */
void nt_user_set_scroll_bar_info(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int32_t id = (int32_t)arg(c, 1);
    uint32_t b[8];
    struct sbstate *s = w && (id == -4 || id == -5 || id == -6) ? sbstate_of(w, id == -6 ? 0 : id == -5 ? 1 : 2, 1) : 0;
    if (!s || peek(c->q.pid, arg(c, 2), b, sizeof b)) {
        set_last_error(c, 87);
        done_value(c, 0);
        return;
    }
    s->track = (int32_t)b[0];
    memcpy(s->st, b + 2, sizeof s->st);
    done_value(c, 1);
}

void nt_user_get_scroll_bar_info(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int32_t id = (int32_t)arg(c, 1);
    uint8_t b[60];
    if (!w || (id != -4 && id != -5 && id != -6) || peek(c->q.pid, arg(c, 2), b, 4) || *(uint32_t *)b != 60) {
        set_last_error(c, 87);
        done_value(c, 0);
        return;
    }
    memset(b + 4, 0, 56);
    int32_t r[4] = { 0, 0, 0, 0 }, arrow = 0, at = 0, size = 0;
    int bar = id == -6 ? 0 : id == -5 ? 1 : 2;
    uint32_t d = sbdata(w, bar, 0);
    int vert = bar == 2 ? (A32(WND(w, style)) & 1 /* SBS_VERT */) != 0 : bar == 1;
    if (bar == 2) {
        int32_t *rcl = (int32_t *)AREA(WND(w, rcClient));
        r[2] = rcl[2] - rcl[0], r[3] = rcl[3] - rcl[1];
        int32_t len = vert ? r[3] - r[1] : r[2] - r[0], thick = vert ? r[2] - r[0] : r[3] - r[1];
        arrow = thick < len / 2 ? thick : len / 2;
    } else if (!sb_rect(w, bar, r, &arrow))
        *(uint32_t *)(b + 36) = 0x8000;  /* STATE_SYSTEM_INVISIBLE */
    if (d) {
        int32_t track = (vert ? r[3] - r[1] : r[2] - r[0]) - 2 * arrow;
        sb_thumb(d, track, vert ? r[2] - r[0] : r[3] - r[1], &at, &size);
        if (!sb_scrollable(d))
            *(uint32_t *)(b + 36) |= 0x1;   /* STATE_SYSTEM_UNAVAILABLE */
    }
    struct sbstate *k = sbstate_of(w, bar, 0);
    if (k)
        memcpy(b + 40, k->st + 1, 20);
    memcpy(b + 4, r, 16);               /* (as ReactOS's win32k: window coordinates, a control's client ones;
                                           user32's GetScrollBarInfo makes them the screen's) */
    *(int32_t *)(b + 20) = arrow;
    *(int32_t *)(b + 24) = size ? arrow + at : 0;
    *(int32_t *)(b + 28) = size ? arrow + at + size : 0;
    done_value(c, poke(c->q.pid, arg(c, 2), b, 60) ? 0 : 1);
}

/* ---- EnableWindow, GetControlBrush ---- */

#define WS_DISABLED 0x08000000u

static void enabled_sent(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)res, (void)len, (void)status;
    cbwnd_clear(c);
    callback_finish(c, (uint64_t)*(int *)state);     /* (was it disabled; the state freed by it) */
}

/* EnableWindow (TWOPARAM_ROUTINE_ENABLEWINDOW: hwnd, enable): WS_DISABLED; WM_ENABLE when it changes (a
   window disabled: the focus off it); was it disabled */
static void enable_window(struct call *c, uint32_t w, int enable)
{
    uint32_t st = A32(WND(w, style));
    int was = (st & WS_DISABLED) != 0;
    if (was == !enable) {
        done_value(c, (uint64_t)was);
        return;
    }
    A32(WND(w, style)) = enable ? st & ~WS_DISABLED : st | WS_DISABLED;
    if (!enable && capture_wnd == w)
        capture_wnd = 0;
    int *s = malloc(sizeof *s);
    if (!s) {
        done_value(c, (uint64_t)was);
        return;
    }
    *s = was;
    wnd_call(c, w, 0x000A /* WM_ENABLE */, (uint64_t)enable, 0, 0, -1, enabled_sent, s);
}

struct ctlbrush { uint64_t hdc; uint32_t msg; };

static void ctlbrush_got(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    struct ctlbrush *s = state;
    uint64_t b = status ? 0 : cb_result(res, len);
    cbwnd_clear(c);
    if (!b)
        b = gdi_ctlcolor_default(s->hdc, s->msg);
    callback_finish(c, b);
}

/* NtUserGetControlBrush(hwnd, hdc, WM_CTLCOLOR*): the parent's answer (the window's own, top-level), else the
   default */
void nt_user_get_control_brush(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0)), msg = (uint32_t)arg(c, 2);
    struct gthr *t = gui_thread(c);
    if (!w || msg < 0x132 || msg > 0x138) {
        done_value(c, 0);
        return;
    }
    uint64_t p = A64(WND(w, spwndParent));
    uint32_t to = p && OFF(p) != desk_wnd ? OFF(p) : w;
    struct ctlbrush *s = t && A64(WND(to, head) + W32K_THRDESKHEAD_pti) == SP(t->ti) ? calloc(1, sizeof *s) : 0;
    if (!s) {                           /* (another thread's parent: the default, for now) */
        done_value(c, gdi_ctlcolor_default(arg(c, 1), msg));
        return;
    }
    s->hdc = arg(c, 1), s->msg = msg;
    wnd_call(c, to, msg, arg(c, 1), hwnd_of(w), 0, -1, ctlbrush_got, s);
}

/* NtUserSetParent(child, parent (0: the desktop)): the old parent's; the window keeps its place in its parent's
   client area, first among its new siblings, hidden while it moves (as win32k: co_IntSetParent) */
void nt_user_set_parent(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0)), np = arg(c, 1) ? live_wnd(arg(c, 1)) : desk_wnd;
    if (!w || !np || w == desk_wnd) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    for (uint32_t p = np, n = 0; p && n < 64; n++) {      /* (not into itself or below it) */
        if (p == w) {
            set_last_error(c, 87 /* ERROR_INVALID_PARAMETER */);
            done_value(c, 0);
            return;
        }
        uint64_t pp = A64(WND(p, spwndParent));
        p = pp ? OFF(pp) : 0;
    }
    uint64_t op = A64(WND(w, spwndParent));
    uint32_t old = op ? OFF(op) : desk_wnd;
    uint64_t was = old == desk_wnd ? hwnd_of(desk_wnd) : hwnd_of(old);
    if (old == np) {
        done_value(c, was);
        return;
    }
    int visible = (A32(WND(w, style)) & WS_VISIBLE) != 0;
    if (visible) {
        show(w, 0);
        invalidate(old, 0, 1);
    }
    const int32_t *oc = (const int32_t *)AREA(WND(old, rcClient)), *nc = (const int32_t *)AREA(WND(np, rcClient));
    int32_t dx = old == desk_wnd ? 0 : oc[0], dy = old == desk_wnd ? 0 : oc[1];
    int32_t nx = np == desk_wnd ? 0 : nc[0], ny = np == desk_wnd ? 0 : nc[1];
    uint64_t next = A64(WND(w, spwndNext)), prev = A64(WND(w, spwndPrev));     /* (out of the old list) */
    if (prev)
        A64(WND(OFF(prev), spwndNext)) = next;
    else
        A64(WND(old, spwndChild)) = next;
    if (next)
        A64(WND(OFF(next), spwndPrev)) = prev;
    uint64_t first = A64(WND(np, spwndChild));                                  /* (first in the new) */
    A64(WND(w, spwndPrev)) = 0;
    A64(WND(w, spwndNext)) = first;
    if (first)
        A64(WND(OFF(first), spwndPrev)) = SP(w);
    A64(WND(np, spwndChild)) = SP(w);
    A64(WND(w, spwndParent)) = SP(np);
    offset_tree(w, nx - dx, ny - dy, 0);
    if (visible)
        show(w, 1);
    done_value(c, was);
}

/* NtUserInternalGetWindowText(hwnd, buffer, max chars): the window's text as win32k keeps it (no message), its
   length; ended with 0 */
void nt_user_internal_get_window_text(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    int32_t max = (int32_t)arg(c, 2);
    if (!w || !arg(c, 1) || max <= 0) {
        if (!w)
            set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    uint32_t n = A32(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Length) / 2;
    uint64_t buf = A64(WND(w, strName) + W32K_LARGE_UNICODE_STRING_Buffer);
    if (!buf)
        n = 0;
    if (n > (uint32_t)max - 1)
        n = (uint32_t)max - 1;
    uint16_t zero = 0;
    if ((n && poke(c->q.pid, arg(c, 1), AREA(OFF(buf)), n * 2)) || poke(c->q.pid, arg(c, 1) + n * 2, &zero, 2)) {
        done_value(c, 0);
        return;
    }
    done_value(c, n);
}

/* NtUserGetControlColor(parent, hwnd, hdc, WM_CTLCOLOR*): the parent asked (its answer, else the default), as
   GetControlBrush but for a given parent (user32's dialog code and its controls) */
void nt_user_get_control_color(struct call *c)
{
    uint32_t to = live_wnd(arg(c, 0)), w = live_wnd(arg(c, 1)), msg = (uint32_t)arg(c, 3);
    struct gthr *t = gui_thread(c);
    if (!w || msg < 0x132 || msg > 0x138) {
        done_value(c, 0);
        return;
    }
    struct ctlbrush *s = to && t && A64(WND(to, head) + W32K_THRDESKHEAD_pti) == SP(t->ti) ? calloc(1, sizeof *s) : 0;
    if (!s) {                           /* (none, or another thread's: the default) */
        done_value(c, gdi_ctlcolor_default(arg(c, 2), msg));
        return;
    }
    s->hdc = arg(c, 2), s->msg = msg;
    wnd_call(c, to, msg, arg(c, 2), hwnd_of(w), 0, -1, ctlbrush_got, s);
}

/* NtUserInvalidateRgn(hwnd, hrgn, erase): (regions as their bounding rectangle so far) none: the whole client */
void nt_user_invalidate_rgn(struct call *c)
{
    uint32_t w = wnd_of(arg(c, 0));
    int32_t r[4];
    if (!w) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    int k = arg(c, 1) ? gdi_region_rect(arg(c, 1), r) : 0;
    if (arg(c, 1) && k == 1) {          /* (empty: nothing) */
        done_value(c, 1);
        return;
    }
    invalidate(w, k >= 2 ? r : 0, (uint32_t)arg(c, 2) != 0);
    done_value(c, 1);
}

/* NtUserDrawCaption(hwnd, hdc, rect, flags): user32 asks for it when a title changes (DC_DRAWCAPTIONMD);
   ours: the window's frame drawn again, its caption with it */
void nt_user_draw_caption(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    if (w)
        frame_dirty(w);
    done_value(c, w != 0);
}

/* NtUserCallHwndParam(hwnd, param, routine) */
void nt_user_call_hwnd_param(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0)), routine = (uint32_t)arg(c, 2);
    uint64_t p = arg(c, 1);
    if (!w) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    switch (routine) {
    case W32K_HWNDPARAM_ROUTINE_SETDIALOGPOINTER:     /* (user32's DIALOGINFO; the window a dialog's then) */
        A64(WND(w, DialogPointer)) = p;
        if (p) {
            if (!A32(WND(w, fnid)))
                A32(WND(w, fnid)) = 0x02A4;     /* FNID_DIALOG */
            A32(WND(w, state)) |= 0x00010000u;  /* WNDS_DIALOGWINDOW */
        } else
            A32(WND(w, state)) &= ~0x00010000u;
        done_value(c, 1);
        return;
    case W32K_HWNDPARAM_ROUTINE_SETWNDCONTEXTHLPID:   /* (a system property, as win32k: GetWindowContextHelpId's) */
        done_value(c, (uint64_t)prop_set(w, *(uint16_t *)AREA(OFF_SI + W32K_SERVERINFO_atomContextHelpIdProp), p, 1));
        return;
    case W32K_HWNDPARAM_ROUTINE_KILLSYSTEMTIMER:
        done_value(c, 1);
        return;
    case W32K_HWNDPARAM_ROUTINE_SETWINDOWSTATE:
        A32(WND(w, state)) |= (uint32_t)p;
        done_value(c, 1);
        return;
    case W32K_HWNDPARAM_ROUTINE_CLEARWINDOWSTATE:
        A32(WND(w, state)) &= ~(uint32_t)p;
        done_value(c, 1);
        return;
    case W32K_HWNDPARAM_ROUTINE_SETVISIBLE:           /* (its style only: no painting, as win32k's) */
        if (p)
            A32(WND(w, style)) |= WS_VISIBLE;
        else
            A32(WND(w, style)) &= ~WS_VISIBLE;
        done_value(c, 1);
        return;
    }
    fprintf(stderr, "not: NtUserCallHwndParam: routine %u not implemented\n", routine);
    done_value(c, 0);
}

/* NtUserSetClassLong(Ptr)(hwnd, index, value, ansi): its window's class's field (user32 reads them from the CLS
   itself); the old value. Its extra bytes (index 0 up), GCL_CBWNDEXTRA, GCLP_HBRBACKGROUND, GCLP_HCURSOR,
   GCLP_HICON, GCLP_HICONSM, GCL_STYLE, GCLP_WNDPROC, GCLP_HMODULE, GCLP_MENUNAME, GCW_ATOM */
static uint64_t curobj_handle(uint64_t p) { return p ? A64(OFF(p)) : 0; }

static void set_class_long(struct call *c, uint32_t size)
{
    uint32_t w = live_wnd(arg(c, 0));
    int32_t idx = (int32_t)arg(c, 1);
    uint64_t v = arg(c, 2), old = 0;
    if (!w || !A64(WND(w, pcls))) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    uint32_t o = OFF(A64(WND(w, pcls)));
    if (size == 4)
        v &= 0xFFFFFFFFu;
    if (idx >= 0) {
        if ((uint32_t)idx + size > A32(o + W32K_CLS_cbclsExtra)) {
            set_last_error(c, 87);
            done_value(c, 0);
            return;
        }
        uint8_t *x = AREA(o + W32K_CLS_SIZE + (uint32_t)idx);
        memcpy(&old, x, size);
        memcpy(x, &v, size);
        done_value(c, old);
        return;
    }
    if (idx == -8 || idx == -32) {      /* GCLP_MENUNAME, GCW_ATOM: a resource id or atom itself; else
                                           SetClassLongW's a UNICODE_STRING (user32 makes one), SetClassLongPtrW's
                                           the string (x64's user32 passes it as it is) */
        struct { uint16_t len, max; uint32_t pad; uint64_t buf; } u = { 0 };
        if (v < 0x10000)
            u.buf = v;
        else if (size == 8) {
            uint16_t ch = 1;
            u.buf = v;
            while (u.len < 510 && !peek(c->q.pid, v + u.len, &ch, 2) && ch)
                u.len += 2;
            if (ch)
                u.len = 0, u.buf = 0;
        } else if (w32k_wow(c->q.pid)) {        /* (a 32-bit user32's: i386's UNICODE_STRING, 8 bytes) */
            uint32_t u32[2];
            if (peek(c->q.pid, v, u32, 8))
                u.buf = 0, u.len = 0;
            else
                u.len = (uint16_t)u32[0], u.max = (uint16_t)(u32[0] >> 16), u.buf = u32[1];
        } else if (peek(c->q.pid, v, &u, sizeof u))
            u.buf = 0, u.len = 0;
        if (!u.len && !u.buf) {
            set_last_error(c, 87);
            done_value(c, 0);
            return;
        }
        struct cls *k = 0;
        for (int i = 0; i < NCLASS && !k; i++)
            if (classes[i].pid && classes[i].off == o)
                k = &classes[i];
        if (idx == -32) {
            char an[256];
            uint16_t a = !u.len ? (uint16_t)u.buf : read_wstr(c, u.buf, u.len, an, sizeof an) ? 0 : atom_find(an, 1);
            if (!a) {
                set_last_error(c, 87);
                done_value(c, 0);
                return;
            }
            old = *(uint16_t *)AREA(o + W32K_CLS_atomNVClassName);
            *(uint16_t *)AREA(o + W32K_CLS_atomNVClassName) = a;
            done_value(c, old);
            return;
        }
        uint64_t uni = u.buf, ansi = u.buf, base = w32k_view(c->q.pid);
        uint32_t copy = 0;
        if (u.len) {                    /* (a name: copied to the desktop's heap, both forms, as win32k does) */
            char name[256];
            if (u.len / 2 >= sizeof name || read_wstr(c, u.buf, u.len, name, sizeof name) || !base) {
                set_last_error(c, 87);
                done_value(c, 0);
                return;
            }
            uint32_t nw = u.len / 2, need = (nw + 1) * 2 + (uint32_t)strlen(name) + 1;
            copy = heap_alloc(need);
            if (!copy) {
                set_last_error(c, 8);
                done_value(c, 0);
                return;
            }
            if (peek(c->q.pid, u.buf, AREA(copy), u.len)) {
                heap_free(copy);
                set_last_error(c, 87);
                done_value(c, 0);
                return;
            }
            ((uint16_t *)AREA(copy))[nw] = 0;
            strcpy((char *)AREA(copy + (nw + 1) * 2), name);
            if (w32k_area32)            /* (the i386 area's copy: a 32-bit user32 reads the name there; strings are
                                           the same in both, the mirror converts only the structures) */
                memcpy(w32k_area32 + copy, AREA(copy), need);
            uni = base + copy, ansi = base + copy + (nw + 1) * 2;
        }
        if (k && k->menu_name)
            heap_free(k->menu_name);
        if (k)
            k->menu_name = copy;
        A64(o + W32K_CLS_lpszClientUnicodeMenuName) = uni;
        A64(o + W32K_CLS_lpszClientAnsiMenuName) = ansi;
        done_value(c, 0);               /* (win32k's: 0, as Wine) */
        return;
    }
    uint32_t f = 0, f4 = 0, cur = 0;
    switch (idx) {
    case -18: f4 = W32K_CLS_cbwndExtra; break;      /* GCL_CBWNDEXTRA */
    case -26: f4 = W32K_CLS_style; break;           /* GCL_STYLE */
    case -10: f = W32K_CLS_hbrBackground; break;    /* GCLP_HBRBACKGROUND */
    case -24: f = W32K_CLS_lpfnWndProc; break;      /* GCLP_WNDPROC (the client's procedure, as registered) */
    case -16: f = W32K_CLS_hModule; break;          /* GCLP_HMODULE */
    case -12: f = W32K_CLS_spcur, cur = 1; break;   /* GCLP_HCURSOR */
    case -14: f = W32K_CLS_spicn, cur = 1; break;   /* GCLP_HICON */
    case -34: f = W32K_CLS_spicnSm, cur = 1; break; /* GCLP_HICONSM */
    default:
        fprintf(stderr, "not: SetClassLong: index %d not yet\n", idx);
        set_last_error(c, 87);
        done_value(c, 0);
        return;
    }
    if (f4) {
        old = A32(o + f4);
        A32(o + f4) = (uint32_t)v;
    } else if (cur) {
        uint64_t obj = v ? cursor_obj(v) : 0;
        if (v && !obj) {
            set_last_error(c, idx == -12 ? 1402 /* ERROR_INVALID_CURSOR_HANDLE */ : 1414 /* ..ICON_HANDLE */);
            done_value(c, 0);
            return;
        }
        old = curobj_handle(A64(o + f));
        A64(o + f) = obj;
    } else {
        old = A64(o + f);
        A64(o + f) = v;
    }
    done_value(c, old);
}

void nt_user_set_class_long(struct call *c) { set_class_long(c, 4); }
void nt_user_set_class_long_ptr(struct call *c) { set_class_long(c, 8); }

/* NtUserSetWindowFNID(hwnd, fnid): user32's controls mark their windows (FNID_DESTROY: on their way out) */
void nt_user_set_window_fnid(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0));
    uint32_t fnid = (uint32_t)arg(c, 1) & 0xFFFF;
    if (!w) {
        done_value(c, 0);
        return;
    }
    if (fnid != 0x4000 /* FNID_DESTROY */ && (fnid < 0x029A || fnid > 0x02AA /* FNID_GHOST */ || (A32(WND(w, fnid)) & 0xFFFF))) {
        set_last_error(c, 87);
        done_value(c, 0);
        return;
    }
    A32(WND(w, fnid)) |= fnid;
    done_value(c, 1);
}

/* NtUserCallHwnd(hwnd, routine): DEREGISTERSHELLHOOKWINDOW 69, DWP_GETENABLEDPOPUP 70, GETWNDCONTEXTHLPID 71,
   REGISTERSHELLHOOKWINDOW 72, SETMSGBOX 73 (counted back from HWNDPARAM's CLEARWINDOWSTATE, 77) */
void nt_user_call_hwnd(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0)), routine = (uint32_t)arg(c, 1);
    if (!w) {
        set_last_error(c, ERROR_INVALID_WINDOW_HANDLE);
        done_value(c, 0);
        return;
    }
    switch (routine) {
    case 71: {
        uint32_t p = prop_find_as(w, *(uint16_t *)AREA(OFF_SI + W32K_SERVERINFO_atomContextHelpIdProp), 1);
        done_value(c, p ? (uint32_t)A64(p + 16) : 0);
        return;
    }
    case 69: case 72:                   /* (shell hook windows: no shell events from NOT yet; taken) */
        done_value(c, 1);
        return;
    case 73:
        A32(WND(w, state)) |= 0x20u;    /* WNDS_MSGBOX */
        done_value(c, 0);
        return;
    case 70:                            /* (its enabled owned popup, for DefWindowProc's activation: none kept) */
        done_value(c, 0);
        return;
    }
    fprintf(stderr, "not: NtUserCallHwnd: routine %u not implemented\n", routine);
    done_value(c, 0);
}

/* the windows under w (all of them, depth first, if deep; in Z order) into list (up to max), their count */
static uint32_t hwnd_list(uint32_t w, int deep, int tid, uint64_t *list, uint32_t max, uint32_t n, int depth)
{
    for (uint64_t ch = A64(WND(w, spwndChild)); ch && depth < 64; ch = A64(WND(OFF(ch), spwndNext))) {
        uint32_t k = OFF(ch);
        struct gthr *t = thread_of(k);
        if (!tid || (t && t->tid == tid)) {
            if (list && n < max)
                list[n] = hwnd_of(k);
            n++;
        }
        if (deep)
            n = hwnd_list(k, 1, tid, list, max, n, depth + 1);
    }
    return n;
}

/* NtUserBuildHwndList(hdesk, parent, children, thread, count, HWND *, ULONG *needed): a parent's children (all
   below it, if children), or the top-level windows (a thread's, if given) */
void nt_user_build_hwnd_list(struct call *c)
{
    uint32_t parent = arg(c, 1) ? live_wnd(arg(c, 1)) : desk_wnd, max = (uint32_t)arg(c, 4);
    int tid = arg(c, 1) ? 0 : (int)arg(c, 3);
    if (!parent) {
        done_value(c, 0xC0000008);      /* STATUS_INVALID_HANDLE */
        return;
    }
    uint32_t n = hwnd_list(parent, arg(c, 1) && (arg(c, 2) & 0xFF), tid, 0, 0, 0, 0);
    uint64_t *list = n ? calloc(n, 8) : 0;
    if (n && !list) {
        done_value(c, 0xC0000017);      /* STATUS_NO_MEMORY */
        return;
    }
    hwnd_list(parent, arg(c, 1) && (arg(c, 2) & 0xFF), tid, list, n, 0, 0);
    uint32_t status = 0;
    if (arg(c, 5)) {
        if (max < n)
            status = 0xC0000023;        /* STATUS_BUFFER_TOO_SMALL */
        else if (n && poke(c->q.pid, arg(c, 5), list, (size_t)n * 8))
            status = 0xC0000005;
    }
    free(list);
    if (arg(c, 6))
        poke(c->q.pid, arg(c, 6), &n, 4);
    done_value(c, status);
}

/* NtUserGetComboBoxInfo(hwnd, COMBOBOXINFO *): the combo box's own answer to CB_GETCOMBOBOXINFO (user32's and
   comctl32's both give it), as win32k asks a combo that is not its own; the caller's thread's windows (the
   structure is in its process; a 32-bit one's is i386's, which its procedure fills as it is) */
static void combo_info_sent(struct call *c, void *state, const void *res, uint32_t len, uint32_t status)
{
    (void)state;
    uint64_t r = status ? 0 : cb_result(res, len);
    cbwnd_clear(c);
    callback_finish(c, r);
}

void nt_user_get_combo_box_info(struct call *c)
{
    uint32_t w = live_wnd(arg(c, 0)), size = 0;
    if (!w || peek(c->q.pid, arg(c, 1), &size, 4) || size != (w32k_wow(c->q.pid) ? 52u : 64u) /* sizeof(COMBOBOXINFO): i386's, x64's */) {
        set_last_error(c, w ? 87 : 1400);
        done_value(c, 0);
        return;
    }
    if (thread_of(w) != gui_thread(c)) {
        set_last_error(c, 5);           /* ERROR_ACCESS_DENIED: (another thread's: not asked across) */
        done_value(c, 0);
        return;
    }
    wnd_call(c, w, 0x0164 /* CB_GETCOMBOBOXINFO */, 0, arg(c, 1), 0, -1, combo_info_sent, 0);
}

/* NtUserDisableThreadIme(thread id): NOT keeps no IME windows (the host's input method composes): done */
void nt_user_disable_thread_ime(struct call *c)
{
    done_value(c, 1);
}

/* ---- window stations and desktops: one of each, as a session with one interactive desktop shows them
   (WinSta0, its Default). Their handles are fixed values, the same in every process; closing them does
   nothing. NOT keeps no other ones: creating more is not done. ---- */
#define WINSTA_HANDLE 0x7FFFF000ull
#define DESKTOP_HANDLE 0x7FFFF004ull

void nt_user_get_thread_desktop(struct call *c) { done_value(c, DESKTOP_HANDLE); }
void nt_user_get_process_window_station(struct call *c) { done_value(c, WINSTA_HANDLE); }
void nt_user_open_input_desktop(struct call *c) { done_value(c, DESKTOP_HANDLE); }
void nt_user_open_desktop(struct call *c) { done_value(c, DESKTOP_HANDLE); }        /* (whichever name: Default) */
void nt_user_open_window_station(struct call *c) { done_value(c, WINSTA_HANDLE); }  /* (WinSta0) */
/* NtUserCreateWindowStation, NtUserCreateDesktop (a sandbox's own: Firefox's): NOT has one of each, WinSta0 and its
   Default desktop; the "new" one is that one (its windows then on the one desktop there is) */
void nt_user_create_window_station(struct call *c) { done_value(c, WINSTA_HANDLE); }
void nt_user_create_desktop(struct call *c) { done_value(c, DESKTOP_HANDLE); }

/* NtUserCloseDesktop, NtUserCloseWindowStation, NtUserSetThreadDesktop, NtUserSetProcessWindowStation,
   NtUserSwitchDesktop (handle): TRUE for ours */
void nt_user_desktop_true(struct call *c)
{
    int ok = arg(c, 0) == DESKTOP_HANDLE || arg(c, 0) == WINSTA_HANDLE;
    if (!ok)
        set_last_error(c, 6 /* ERROR_INVALID_HANDLE */);
    done_value(c, ok);
}

/* NtUserGetObjectInformation(handle, index, buffer, length, *needed): UOI_FLAGS 1, UOI_NAME 2, UOI_TYPE 3,
   UOI_USER_SID 4 (none), UOI_IO 6 (the input desktop: TRUE) */
void nt_user_get_object_information(struct call *c)
{
    uint64_t h = arg(c, 0), buf = arg(c, 2), need_at = arg(c, 4);
    uint32_t idx = (uint32_t)arg(c, 1), len = (uint32_t)arg(c, 3), desk = h == DESKTOP_HANDLE;
    if (!desk && h != WINSTA_HANDLE) {
        set_last_error(c, 6);
        done_value(c, 0);
        return;
    }
    uint8_t b[64] = { 0 };
    uint32_t n = 0;
    const char *s = 0;
    switch (idx) {
    case 1:                             /* USEROBJECTFLAGS: fInherit, fReserved, dwFlags (WSF_VISIBLE; a desktop's 0) */
        *(uint32_t *)(b + 8) = desk ? 0 : 1;
        n = 12;
        break;
    case 2: s = desk ? "Default" : "WinSta0"; break;
    case 3: s = desk ? "Desktop" : "WindowStation"; break;
    case 4: n = 0; break;
    case 6: *(uint32_t *)b = 1; n = 4; break;
    default:
        set_last_error(c, 87 /* ERROR_INVALID_PARAMETER */);
        done_value(c, 0);
        return;
    }
    if (s) {
        size_t k = strlen(s);
        for (size_t i = 0; i <= k; i++)
            *(uint16_t *)(b + 2 * i) = (uint8_t)s[i];
        n = (uint32_t)(2 * (k + 1));
    }
    if (need_at)
        poke(c->q.pid, need_at, &n, 4);
    if (n > len) {
        set_last_error(c, 122 /* ERROR_INSUFFICIENT_BUFFER */);
        done_value(c, 0);
        return;
    }
    if (n && poke(c->q.pid, buf, b, n)) {
        set_last_error(c, 998 /* ERROR_NOACCESS */);
        done_value(c, 0);
        return;
    }
    done_value(c, 1);
}
