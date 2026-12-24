/* NOT's win32k (ticket 0084, M4): menus, the model. A menu is ReactOS's
   MENU in the desktop's heap with its ITEMs (an array, cAlloced of them)
   and their texts, under a USER handle of TYPE_MENU: user32 reads all of
   it itself (GetMenuItemCount, GetMenuItemInfo, GetMenuString, GetSubMenu,
   GetMenuState), so the layout is ReactOS's. What changes it comes here:
   CreateMenu, CreatePopupMenu (NtUserCallNoParam), NtUserThunkedMenuItemInfo
   (AppendMenu, InsertMenu(Item), ModifyMenu, SetMenuItemInfo, LoadMenu's
   items), NtUserDestroyMenu, DeleteMenu, RemoveMenu, CheckMenuItem,
   EnableMenuItem, SetMenuDefaultItem, NtUserThunkedMenuInfo.
   Nothing here draws: the menu bar, the popups and the menu loop are a
   presentation of this model (nt_win.c, the classic one); owner 12-07: a
   host's own (a global menu bar) can take its place. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "w32k.h"

#define ERROR_INVALID_MENU_HANDLE 1401
#define ERROR_MENU_ITEM_NOT_FOUND 1456
#define MF_BYPOSITION 0x400u
#define MIIM_STATE 0x1u
#define MIIM_ID 0x2u
#define MIIM_SUBMENU 0x4u
#define MIIM_CHECKMARKS 0x8u
#define MIIM_TYPE 0x10u
#define MIIM_DATA 0x20u
#define MIIM_STRING 0x40u
#define MIIM_BITMAP 0x80u
#define MIIM_FTYPE 0x100u

#define M(m, f) ((m) + W32K_MENU_##f)
#define I(i, f) ((i) + W32K_ITEM_##f)

/* the menus NOT made, whose (a process's go when it does) */
#define NMENU 2048
static struct { uint64_t h; uint32_t m; int pid; } menus[NMENU];

static void last_error(struct call *c, uint32_t e)
{
    if (c->q.teb)
        poke(c->q.pid, c->q.teb + W32K_TEB_LastErrorValue, &e, 4);
    if (c->q.teb && w32k_wow(c->q.pid))
        poke(c->q.pid, c->q.teb + W32K_TEB32_OFFSET + W32K32_TEB_LastErrorValue, &e, 4);
}

uint32_t menu_of(uint64_t h) { return h ? w32k_handle_obj(h, TYPE_MENU) : 0; }
uint64_t menu_handle(uint32_t m) { return m ? A64(M(m, head) + W32K_PROCDESKHEAD_h) : 0; }
int menu_count(uint32_t m) { return m ? (int)A32(M(m, cItems)) : 0; }

uint32_t menu_item(uint32_t m, int i)
{
    if (!m || i < 0 || i >= menu_count(m) || !A64(M(m, rgItems)))
        return 0;
    return OFF(A64(M(m, rgItems))) + (uint32_t)i * W32K_ITEM_SIZE;
}

uint32_t menu_sub(uint32_t it)
{
    uint64_t s = it ? A64(I(it, spSubMenu)) : 0;
    return s ? OFF(s) : 0;
}

int menu_text(uint32_t it, const uint16_t **s)
{
    uint64_t t = A64(I(it, Xlpstr));
    *s = t ? (const uint16_t *)AREA(OFF(t)) : 0;
    return t ? (int)A32(I(it, cch)) : 0;
}

/* (by command: popups searched too, an item with a popup matching only if nothing in it does, as Windows) */
int menu_find(uint32_t *m, uint32_t id, int bypos)
{
    if (bypos)
        return id < (uint32_t)menu_count(*m) ? (int)id : -1;
    int fallback = -1;
    for (int i = 0; i < menu_count(*m); i++) {
        uint32_t it = menu_item(*m, i), sub = menu_sub(it);
        if (sub) {
            uint32_t sm = sub;
            int k = menu_find(&sm, id, 0);
            if (k >= 0) {
                *m = sm;
                return k;
            }
            if (A32(I(it, wID)) == id && fallback < 0)
                fallback = i;
        } else if (A32(I(it, wID)) == id)
            return i;
    }
    return fallback;
}

static uint32_t menu_new(int pid, int popup)
{
    int slot = -1;
    for (int i = 0; i < NMENU && slot < 0; i++)
        if (!menus[i].h)
            slot = i;
    uint32_t m = slot >= 0 ? w32k_alloc(W32K_MENU_SIZE) : 0;
    uint64_t h = m ? w32k_handle_new(TYPE_MENU, m) : 0;
    if (!h) {
        if (m)
            w32k_free(m);
        return 0;
    }
    A64(M(m, head) + W32K_PROCDESKHEAD_h) = h;
    A64(M(m, head) + W32K_PROCDESKHEAD_rpdesk) = SP(w32k_desk_info());
    A64(M(m, head) + W32K_PROCDESKHEAD_pSelf) = SP(m);
    A32(M(m, fFlags)) = popup ? MNF_POPUP : 0;
    A32(M(m, iItem)) = (uint32_t)-1;
    menus[slot].h = h, menus[slot].m = m, menus[slot].pid = pid;
    return m;
}

static void text_free(uint32_t it)
{
    uint64_t t = A64(I(it, Xlpstr));
    if (t)
        w32k_free(OFF(t));
    A64(I(it, Xlpstr)) = 0;
    A32(I(it, cch)) = 0;
    memset(AREA(I(it, lpstr)), 0, 16);
}

static int text_set(uint32_t it, const uint16_t *s, uint32_t n)
{
    uint32_t t = w32k_alloc((n + 1) * 2);
    if (!t)
        return -1;
    memcpy(AREA(t), s, (size_t)n * 2);
    text_free(it);
    A64(I(it, Xlpstr)) = SP(t);
    A32(I(it, cch)) = n;
    *(uint16_t *)AREA(I(it, lpstr)) = (uint16_t)(n * 2);         /* (UNICODE_STRING: Length, MaximumLength, Buffer) */
    *(uint16_t *)AREA(I(it, lpstr) + 2) = (uint16_t)(n * 2 + 2);
    A64(I(it, lpstr) + 8) = SP(t);
    return 0;
}

static void menu_destroy(uint32_t m, int depth);

/* the item at i taken out (its popup destroyed too, if destroy) */
static void item_remove(uint32_t m, int i, int destroy)
{
    uint32_t it = menu_item(m, i);
    if (!it)
        return;
    uint32_t sub = menu_sub(it);
    text_free(it);
    if (destroy && sub)
        menu_destroy(sub, 1);
    uint32_t n = A32(M(m, cItems));
    memmove(AREA(it), AREA(it + W32K_ITEM_SIZE), (size_t)(n - 1 - (uint32_t)i) * W32K_ITEM_SIZE);
    memset(AREA(menu_item(m, 0) + (n - 1) * W32K_ITEM_SIZE), 0, W32K_ITEM_SIZE);
    A32(M(m, cItems)) = n - 1;
    if ((int32_t)A32(M(m, iItem)) >= (int32_t)(n - 1))
        A32(M(m, iItem)) = (uint32_t)-1;
}

/* a new (zeroed) item at i (-1 or past the end: last); 0: no room */
static uint32_t item_insert(uint32_t m, int i)
{
    uint32_t n = A32(M(m, cItems)), cap = A32(M(m, cAlloced));
    if (n >= cap) {
        uint32_t ncap = cap + 8, na = w32k_alloc(ncap * W32K_ITEM_SIZE);
        if (!na)
            return 0;
        if (A64(M(m, rgItems))) {
            memcpy(AREA(na), AREA(OFF(A64(M(m, rgItems)))), (size_t)n * W32K_ITEM_SIZE);
            w32k_free(OFF(A64(M(m, rgItems))));
        }
        A64(M(m, rgItems)) = SP(na);
        A32(M(m, cAlloced)) = ncap;
    }
    if (i < 0 || (uint32_t)i > n)
        i = (int)n;
    uint32_t base = OFF(A64(M(m, rgItems))), it = base + (uint32_t)i * W32K_ITEM_SIZE;
    memmove(AREA(it + W32K_ITEM_SIZE), AREA(it), (size_t)(n - (uint32_t)i) * W32K_ITEM_SIZE);
    memset(AREA(it), 0, W32K_ITEM_SIZE);
    A32(M(m, cItems)) = n + 1;
    return it;
}

static void menu_destroy(uint32_t m, int depth)
{
    if (!m || depth > 16)
        return;
    while (menu_count(m))
        item_remove(m, menu_count(m) - 1, 1);
    if (A64(M(m, rgItems)))
        w32k_free(OFF(A64(M(m, rgItems))));
    uint64_t h = menu_handle(m);
    for (int i = 0; i < NMENU; i++)
        if (menus[i].h == h)
            menus[i].h = 0;
    w32k_handle_free(h);
    w32k_free(m);
}

void menu_gone(int pid)
{
    for (int i = 0; i < NMENU; i++)
        if (menus[i].h && menus[i].pid == pid) {
            uint32_t m = menu_of(menus[i].h);
            menus[i].h = 0;
            if (m) {                    /* (its items' popups: theirs, freed in turn) */
                for (int k = 0; k < menu_count(m); k++)
                    A64(I(menu_item(m, k), spSubMenu)) = 0;
                while (menu_count(m))
                    item_remove(m, menu_count(m) - 1, 0);
                if (A64(M(m, rgItems)))
                    w32k_free(OFF(A64(M(m, rgItems))));
                w32k_handle_free(menu_handle(m));
                w32k_free(m);
            }
        }
}

/* NtUserCallNoParam's CREATEMENU, CREATEMENUPOPUP */
void nt_user_create_menu(struct call *c, int popup)
{
    uint32_t m = menu_new(c->q.pid, popup);
    done_value(c, menu_handle(m));
}

/* NtUserThunkedMenuItemInfo(hmenu, item, by position, insert, MENUITEMINFOW *, UNICODE_STRING *text) */
void nt_user_thunked_menu_item_info(struct call *c)
{
    uint32_t m = menu_of(arg(c, 0)), id = (uint32_t)arg(c, 1);
    int bypos = arg(c, 2) != 0, insert = arg(c, 3) != 0;
    uint8_t mii[W32K_MENUITEMINFOW_SIZE];
    memset(mii, 0, sizeof mii);
    if (!m) {
        last_error(c, ERROR_INVALID_MENU_HANDLE);
        done_value(c, 0);
        return;
    }
    uint32_t cb = 0;
    if (!arg(c, 4) || peek(c->q.pid, arg(c, 4), &cb, 4) || cb < 48 ||
        peek(c->q.pid, arg(c, 4), mii, cb < sizeof mii ? cb : sizeof mii)) {
        done_value(c, 0);
        return;
    }
    uint32_t mask = *(uint32_t *)(mii + W32K_MENUITEMINFOW_fMask);
    uint32_t it, in = m;
    if (insert) {
        int at = -1;
        if (bypos)
            at = id == (uint32_t)-1 ? -1 : (int)id;
        else if ((at = menu_find(&in, id, 0)) < 0)
            in = m;                     /* (no such command: at the end, as Windows) */
        it = item_insert(in, at);
    } else {
        int k = menu_find(&in, id, bypos);
        it = k >= 0 ? menu_item(in, k) : 0;
    }
    if (!it) {
        last_error(c, ERROR_MENU_ITEM_NOT_FOUND);
        done_value(c, 0);
        return;
    }
    if (mask & (MIIM_FTYPE | MIIM_TYPE)) {
        uint32_t t = *(uint32_t *)(mii + W32K_MENUITEMINFOW_fType);
        A32(I(it, fType)) = (mask & MIIM_TYPE) ? t : (t & ~MFT_BITMAP) | (A32(I(it, fType)) & MFT_BITMAP);
        if ((mask & MIIM_TYPE) && (t & MFT_BITMAP))
            A64(I(it, hbmp)) = *(uint64_t *)(mii + W32K_MENUITEMINFOW_dwTypeData);
    }
    if (mask & MIIM_STATE)
        A32(I(it, fState)) = *(uint32_t *)(mii + W32K_MENUITEMINFOW_fState);
    if (mask & MIIM_ID)
        A32(I(it, wID)) = *(uint32_t *)(mii + W32K_MENUITEMINFOW_wID);
    if (mask & MIIM_SUBMENU) {
        uint32_t sub = menu_of(*(uint64_t *)(mii + W32K_MENUITEMINFOW_hSubMenu));
        if (sub == in)
            sub = 0;                    /* (not itself) */
        A64(I(it, spSubMenu)) = sub ? SP(sub) : 0;
        if (sub)
            A32(M(sub, fFlags)) |= MNF_POPUP;
    }
    if (mask & MIIM_CHECKMARKS) {
        A64(I(it, hbmpChecked)) = *(uint64_t *)(mii + W32K_MENUITEMINFOW_hbmpChecked);
        A64(I(it, hbmpUnchecked)) = *(uint64_t *)(mii + W32K_MENUITEMINFOW_hbmpUnchecked);
    }
    if (mask & MIIM_DATA)
        A64(I(it, dwItemData)) = *(uint64_t *)(mii + W32K_MENUITEMINFOW_dwItemData);
    if (mask & MIIM_BITMAP)
        A64(I(it, hbmp)) = *(uint64_t *)(mii + W32K_MENUITEMINFOW_hbmpItem);
    int string = (mask & MIIM_STRING) ||
                 ((mask & MIIM_TYPE) && !(A32(I(it, fType)) & (MFT_BITMAP | MFT_SEPARATOR)));
    if (string) {
        struct { uint16_t len, max; uint32_t pad; uint64_t buf; } u = { 0, 0, 0, 0 };
        uint16_t tmp[512];
        if (arg(c, 5) && !peek(c->q.pid, arg(c, 5), &u, sizeof u) && u.buf && u.len) {
            uint32_t n = u.len / 2 < 512 ? u.len / 2 : 511;
            if (!peek(c->q.pid, u.buf, tmp, (size_t)n * 2)) {
                text_set(it, tmp, n);
                if (traced("menutext")) {   /* (NOT_TRACE=menutext: each item's text as set, 0154) */
                    char u8[1600];
                    size_t o = 0;
                    for (uint32_t i = 0; i < n && o + 4 < sizeof u8; i++) {
                        uint16_t ch = tmp[i];
                        if (ch < 0x80) u8[o++] = (char)ch;
                        else if (ch < 0x800) { u8[o++] = (char)(0xC0 | ch >> 6); u8[o++] = (char)(0x80 | (ch & 0x3F)); }
                        else { u8[o++] = (char)(0xE0 | ch >> 12); u8[o++] = (char)(0x80 | ((ch >> 6) & 0x3F)); u8[o++] = (char)(0x80 | (ch & 0x3F)); }
                    }
                    u8[o] = 0;
                    fprintf(stderr, "not: %d/%d menu %#x item %u%s: \"%s\" (%u chars, mask %#x)\n", c->q.pid, c->q.tid, m, id,
                            bypos ? " (by position)" : "", u8, n, mask);
                }
            }
        } else
            text_free(it);
    }
    if (A32(I(it, fType)) & MFT_SEPARATOR)
        text_free(it);
    menu_changed(in);
    done_value(c, 1);
}

/* NtUserDestroyMenu(hmenu) */
void nt_user_destroy_menu(struct call *c)
{
    uint32_t m = menu_of(arg(c, 0));
    if (!m) {
        last_error(c, ERROR_INVALID_MENU_HANDLE);
        done_value(c, 0);
        return;
    }
    menu_closing(m);
    menu_destroy(m, 0);
    done_value(c, 1);
}

/* NtUserDeleteMenu(hmenu, item, flags), NtUserRemoveMenu: the item out, its popup destroyed or kept */
static void take_out(struct call *c, int destroy)
{
    uint32_t m = menu_of(arg(c, 0));
    int k = m ? menu_find(&m, (uint32_t)arg(c, 1), ((uint32_t)arg(c, 2) & MF_BYPOSITION) != 0) : -1;
    if (k < 0) {
        last_error(c, m ? ERROR_MENU_ITEM_NOT_FOUND : ERROR_INVALID_MENU_HANDLE);
        done_value(c, 0);
        return;
    }
    item_remove(m, k, destroy);
    menu_changed(m);
    done_value(c, 1);
}

void nt_user_delete_menu(struct call *c) { take_out(c, 1); }
void nt_user_remove_menu(struct call *c) { take_out(c, 0); }

/* NtUserCheckMenuItem(hmenu, item, flags): the old check (MF_CHECKED or 0), -1: none such */
void nt_user_check_menu_item(struct call *c)
{
    uint32_t m = menu_of(arg(c, 0)), f = (uint32_t)arg(c, 2);
    int k = m ? menu_find(&m, (uint32_t)arg(c, 1), (f & MF_BYPOSITION) != 0) : -1;
    if (k < 0) {
        done_value(c, (uint64_t)-1);
        return;
    }
    uint32_t it = menu_item(m, k), old = A32(I(it, fState));
    A32(I(it, fState)) = (old & ~MFS_CHECKED) | (f & MFS_CHECKED);
    menu_changed(m);
    done_value(c, old & MFS_CHECKED);
}

/* NtUserEnableMenuItem(hmenu, item, flags): MF_GRAYED 1, MF_DISABLED 2; the old ones, -1: none such */
void nt_user_enable_menu_item(struct call *c)
{
    uint32_t m = menu_of(arg(c, 0)), f = (uint32_t)arg(c, 2);
    int k = m ? menu_find(&m, (uint32_t)arg(c, 1), (f & MF_BYPOSITION) != 0) : -1;
    if (k < 0) {
        done_value(c, (uint64_t)-1);
        return;
    }
    uint32_t it = menu_item(m, k), old = A32(I(it, fState));
    A32(I(it, fState)) = (old & ~MFS_GRAYED) | (f & MFS_GRAYED);
    menu_changed(m);
    done_value(c, old & MFS_GRAYED);
}

/* NtUserSetMenuDefaultItem(hmenu, item, by position): one default at most (-1: none) */
void nt_user_set_menu_default_item(struct call *c)
{
    uint32_t m = menu_of(arg(c, 0)), id = (uint32_t)arg(c, 1);
    if (!m) {
        done_value(c, 0);
        return;
    }
    uint32_t in = m;
    int k = id == (uint32_t)-1 ? -1 : menu_find(&in, id, arg(c, 2) != 0);
    if (id != (uint32_t)-1 && (k < 0 || in != m)) {
        done_value(c, 0);
        return;
    }
    for (int i = 0; i < menu_count(m); i++)
        A32(I(menu_item(m, i), fState)) &= ~MFS_DEFAULT;
    if (k >= 0)
        A32(I(menu_item(m, k), fState)) |= MFS_DEFAULT;
    done_value(c, 1);
}

/* NtUserThunkedMenuInfo(hmenu, MENUINFO *): what SetMenuInfo sets (MIM_APPLYTOSUBMENUS: to its popups too) */
static void menu_info_set(uint32_t m, const uint8_t *mi, int depth)
{
    uint32_t mask = *(const uint32_t *)(mi + W32K_MENUINFO_fMask);
    if (mask & 0x1u)
        A32(M(m, cyMax)) = *(const uint32_t *)(mi + W32K_MENUINFO_cyMax);
    if (mask & 0x2u)
        A64(M(m, hbrBack)) = *(const uint64_t *)(mi + W32K_MENUINFO_hbrBack);
    if (mask & 0x4u)
        A32(M(m, dwContextHelpId)) = *(const uint32_t *)(mi + W32K_MENUINFO_dwContextHelpID);
    if (mask & 0x8u)
        A64(M(m, dwMenuData)) = *(const uint64_t *)(mi + W32K_MENUINFO_dwMenuData);
    if (mask & 0x10u)
        A32(M(m, fFlags)) = (A32(M(m, fFlags)) & 0xFFFFu) | (*(const uint32_t *)(mi + W32K_MENUINFO_dwStyle) & 0xFFFF0000u);
    if ((mask & 0x80000000u) && depth < 16)
        for (int i = 0; i < menu_count(m); i++)
            if (menu_sub(menu_item(m, i)))
                menu_info_set(menu_sub(menu_item(m, i)), mi, depth + 1);
}

void nt_user_thunked_menu_info(struct call *c)
{
    uint32_t m = menu_of(arg(c, 0));
    uint8_t mi[W32K_MENUINFO_SIZE];
    if (!m || !arg(c, 1) || peek(c->q.pid, arg(c, 1), mi, sizeof mi)) {
        done_value(c, 0);
        return;
    }
    menu_info_set(m, mi, 0);
    done_value(c, 1);
}

/* a window's system menu, for process pid: Windows' items (their SC_* ids; Close the default). Win32k enables
   them as the window's state allows when it opens (menu_system_states) */
uint32_t menu_system_new(int pid)
{
    static const struct { const char *s; uint32_t id; } items[] = {
        { "&Restore", 0xF120 }, { "&Move", 0xF010 }, { "&Size", 0xF000 }, { "Mi&nimize", 0xF020 },
        { "Ma&ximize", 0xF030 }, { 0, 0 }, { "&Close\tAlt+F4", 0xF060 },
    };
    uint32_t m = menu_new(pid, 1);
    if (!m)
        return 0;
    for (size_t i = 0; i < sizeof items / sizeof items[0]; i++) {
        uint32_t it = item_insert(m, -1);
        if (!it)
            break;
        if (!items[i].s) {
            A32(I(it, fType)) = MFT_SEPARATOR;
            continue;
        }
        uint16_t w[32];
        uint32_t n = 0;
        for (const char *p = items[i].s; *p && n < 31; p++)
            w[n++] = (uint8_t)*p;
        text_set(it, w, n);
        A32(I(it, wID)) = items[i].id;
        if (items[i].id == 0xF060)
            A32(I(it, fState)) = MFS_DEFAULT;
    }
    return m;
}

/* item id's state in m: grayed or not (the default flag kept) */
void menu_system_enable(uint32_t m, uint32_t id, int on)
{
    for (int k = 0; k < menu_count(m); k++) {
        uint32_t it = menu_item(m, k);
        if (A32(I(it, wID)) == id && !(A32(I(it, fType)) & MFT_SEPARATOR))
            A32(I(it, fState)) = (A32(I(it, fState)) & ~MFS_GRAYED) | (on ? 0 : MFS_GRAYED);
    }
}

void menu_system_free(uint32_t m)
{
    menu_destroy(m, 0);
}
