/* NOT (ticket 0084, M4): the host device, \\.\NotHost. The owner's rule
   (12-07): dialogs are the host desktop's where they can be. comdlg32
   (Rainyday's patch, not/reactos/) opens \\.\NotHost and asks with
   DeviceIoControl; NOT hands the question to its display helper, which
   runs the host's file chooser (backend_proto.h, BKM_FILEDIALOG), and the
   thread waits in the call until the helper answers. Where there is no
   such device (ReactOS itself), no helper, or no chooser on the host,
   comdlg32 shows its own dialog, as before.

   IOCTL_NOT_FILE_DIALOG (CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)):
     in:  struct host_fd_in (save: 0 open, 1 save, 2 a folder: shell32's SHBrowseForFolder, IFileDialog's
          FOS_PICKFOLDERS; 3 a colour: comdlg32's ChooseColor, the strings its title and the colour first shown,
          "#rrggbb"; 4 a message box: user32's MessageBox, the strings its caption and text, flags its MB_ style;
          0122: 3 and 4 answered by their text, out's filter_index the button pressed), then UTF-16 strings, each ending in 0: the title, the initial directory
          (DOS), the file name proposed, then the filter's pairs (a name, its patterns ";"-separated),
          an empty string after the last
     out: struct host_fd_out, then the chosen paths (DOS), UTF-16, each ending in 0, an empty one last */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "not.h"
#include "w32k.h"
#include "w32k_backend.h"

#define IOCTL_NOT_FILE_DIALOG 0x222004u
#define STATUS_INVALID_DEVICE_REQUEST 0xC0000010u
#define STATUS_BUFFER_TOO_SMALL_ 0xC0000023u

struct host_fd_in {
    uint32_t size, save, flags, filter_index;   /* size: this header's (32); flags: OFN_*'s */
    uint64_t owner;                             /* its owner window (0: none) */
    uint32_t bytes, reserved;                   /* bytes: the strings after it */
};
struct host_fd_out {
    uint32_t result, filter_index, bytes, reserved;     /* result: 0 chosen, 1 cancelled, 2 no chooser */
};
enum { HOST_CHOSEN, HOST_CANCELLED, HOST_NONE };

#define OFN_ALLOWMULTISELECT 0x200u
#define OFN_FILEMUSTEXIST 0x1000u
#define OFN_OVERWRITEPROMPT 0x2u

/* the questions out with the helper: their thread waits in the call */
#define NHOST 16
static struct { struct call *c; uint64_t cookie; int kind; } asks[NHOST];   /* (kind: the request's, 0-4) */
static uint64_t cookies;

void host_device_open(struct call *c)
{
    struct handle *h;
    uint64_t hv = handle_new(c->q.pid, H_DEVICE, &h);
    if (!hv) {
        done(c, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    h->name = strdup("\\Device\\NotHost");
    if (poke(c->q.pid, arg(c, 0), &hv, 8)) {
        handle_free(c->q.pid, hv);
        done(c, STATUS_ACCESS_VIOLATION);
        return;
    }
    uint64_t io[2] = { STATUS_SUCCESS, 1 /* FILE_OPENED */ };
    poke(c->q.pid, arg(c, 3), io, sizeof io);
    done(c, STATUS_SUCCESS);
}

/* the answer into the client's output buffer and IOSB; the call answered */
static void reply(struct call *c, uint32_t result, uint32_t index, const uint16_t *paths, uint32_t bytes)
{
    struct host_fd_out o = { result, index, bytes, 0 };
    uint64_t out = arg(c, 8), room = (uint32_t)arg(c, 9), n = sizeof o + bytes;
    uint32_t st = STATUS_SUCCESS;
    if (room < sizeof o)
        st = STATUS_BUFFER_TOO_SMALL_, n = 0;
    else {
        if (n > room)                   /* (the paths cut: comdlg32 sees bytes, larger than it got) */
            n = room & ~1ull;
        if (poke(c->q.pid, out, &o, sizeof o) ||
            (n > sizeof o && poke(c->q.pid, out + sizeof o, paths, n - sizeof o)))
            st = STATUS_ACCESS_VIOLATION, n = 0;
    }
    uint64_t io[2] = { st, n };
    if (arg(c, 4))
        poke(c->q.pid, arg(c, 4), io, sizeof io);
    done(c, st);
}

/* the next UTF-16 string at *at (of end) as UTF-8 into o; -1: none left */
static int next_str(const uint16_t **at, const uint16_t *end, char *o, size_t n)
{
    const uint16_t *p = *at;
    if (p >= end)
        return -1;
    size_t k = 0;
    for (; p < end && *p; p++) {
        uint32_t ch = *p;
        if (ch >= 0xD800 && ch < 0xDC00 && p + 1 < end && p[1] >= 0xDC00 && p[1] < 0xE000)
            ch = 0x10000 + ((ch - 0xD800) << 10) + (p[1] - 0xDC00), p++;
        char u[4];
        size_t m = utf8(ch, u);
        if (k + m < n)
            memcpy(o + k, u, m), k += m;
    }
    o[k] = 0;
    *at = p < end ? p + 1 : end;
    return (int)k;
}

/* a DOS path as Linux (0: it maps) */
static int dos_linux(const char *dos, char *lin, size_t n)
{
    char nt[PATH_MAX + 8];
    snprintf(nt, sizeof nt, "\\??\\%s", dos);
    return nt_to_linux(nt, lin, n) ? -1 : 0;
}

/* the question to the helper (kind 0-4; flags' low half its a[0], the high its a[1]); its thread waits; no helper,
   or too many out: answered at once, no chooser (the DLL's own dialog) */
static void host_ask(struct call *c, int kind, uint64_t owner, uint64_t flags, const char *body, uint32_t len)
{
    int slot = -1;
    for (int i = 0; i < NHOST && slot < 0; i++)
        if (!asks[i].c)
            slot = i;
    uint64_t cookie = ++cookies;
    if (slot < 0 || display_file_dialog(cookie, owner ? wnd_top_hwnd(owner) : 0, kind, (uint32_t)flags,
                                        (uint32_t)(flags >> 32), body, len) < 0) {
        reply(c, HOST_NONE, 0, 0, 0);
        return;
    }
    asks[slot].c = c;
    asks[slot].cookie = cookie;
    asks[slot].kind = kind;
}

/* NtDeviceIoControlFile(handle, event, apc, apc context, iosb, code, in, in length, out, out length) */
void nt_device_io_control_file(struct call *c)
{
    struct handle *h = handle_get(c->q.pid, arg(c, 0), H_DEVICE);
    uint32_t code = (uint32_t)arg(c, 5), inlen = (uint32_t)arg(c, 7);
    struct handle *s = h ? 0 : handle_get(c->q.pid, arg(c, 0), H_AFD);
    if (s) {
        afd_ioctl(c, s);                /* (Winsock's: nt_afd.c) */
        return;
    }
    struct handle *g = h || s ? 0 : handle_get(c->q.pid, arg(c, 0), H_FILE);
    if (gpu_handle(g)) {
        gpu_ioctl(c, g);                /* (\Device\NotGpu's: nt_gpu.c) */
        return;
    }
    if (!h) {
        done(c, STATUS_INVALID_HANDLE);
        return;
    }
    if (code != IOCTL_NOT_FILE_DIALOG) {
        done(c, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    struct host_fd_in in;
    if (inlen < sizeof in || inlen > 65536 || peek(c->q.pid, arg(c, 6), &in, sizeof in) || in.size != sizeof in ||
        in.bytes > inlen - sizeof in) {
        done(c, STATUS_INVALID_PARAMETER);
        return;
    }
    uint16_t *w = malloc(in.bytes + 2);
    char *body = malloc(65536);
    if (!w || !body || (in.bytes && peek(c->q.pid, arg(c, 6) + sizeof in, w, in.bytes))) {
        free(w);
        free(body);
        done(c, w && body ? STATUS_ACCESS_VIOLATION : STATUS_NO_MEMORY);
        return;
    }
    const uint16_t *at = w, *end = w + in.bytes / 2;
    if (in.save == 3 || in.save == 4) { /* (a colour, a message box: their strings as they are) */
        const char *mb = getenv("NOT_HOST_MESSAGEBOX");
        if (in.save == 4 && mb && !strcmp(mb, "0")) {
            free(w);                    /* (NOT_HOST_MESSAGEBOX=0: user32's own boxes) */
            free(body);
            reply(c, HOST_NONE, 0, 0, 0);
            return;
        }
        size_t o = 0;
        for (char f[4096]; o + 4100 < 65536 && next_str(&at, end, f, sizeof f) >= 0;)
            o += (size_t)snprintf(body + o, 65536 - o, "%s%c", f, 0);
        free(w);
        host_ask(c, in.save, in.owner, in.save == 4 ? in.flags : 0, body, (uint32_t)o);
        free(body);
        return;
    }
    /* the helper's body (backend_proto.h): title, directory (Linux), name, then the filter's pairs */
    char title[512], dir[1024], name[512], lin[PATH_MAX];
    if (next_str(&at, end, title, sizeof title) < 0)
        title[0] = 0;
    if (next_str(&at, end, dir, sizeof dir) < 0)
        dir[0] = 0;
    if (next_str(&at, end, name, sizeof name) < 0)
        name[0] = 0;
    char *slash = strrchr(name, '\\');  /* (a name with its directory: that directory) */
    if (slash) {
        *slash = 0;
        snprintf(dir, sizeof dir, "%s", name);
        memmove(name, slash + 1, strlen(slash + 1) + 1);
    }
    if (strpbrk(name, "*?"))            /* (a pattern, not a name) */
        name[0] = 0;
    if (!dir[0] || dos_linux(dir, lin, sizeof lin))
        lin[0] = 0;
    size_t o = (size_t)snprintf(body, 65536, "%s%c%s%c%s%c", title, 0, lin, 0, name, 0);
    for (char f[1024]; o + 2048 < 65536 && next_str(&at, end, f, sizeof f) > 0;)
        o += (size_t)snprintf(body + o, 65536 - o, "%s%c", f, 0);
    free(w);
    uint32_t flags = (in.flags & OFN_ALLOWMULTISELECT ? 1 : 0) | (in.flags & OFN_FILEMUSTEXIST ? 2 : 0) |
                     (in.flags & OFN_OVERWRITEPROMPT ? 4 : 0);
    if (verbose)
        fprintf(stderr, "not:   file dialog %s \"%s\" in %s\n", in.save == 2 ? "folder" : in.save ? "save" : "open", title, lin);
    host_ask(c, in.save == 2 ? 2 : in.save != 0, in.owner, flags | (uint64_t)in.filter_index << 32, body, (uint32_t)o);
    free(body);
}

/* the helper's answer: kind HOST_*, the filter chosen, the paths (Linux, each ending in 0) */
void host_answer(uint64_t cookie, int kind, int32_t index, const char *body, uint32_t len)
{
    int i = 0;
    while (i < NHOST && !(asks[i].c && asks[i].cookie == cookie))
        i++;
    if (i == NHOST)
        return;                         /* (its thread went meanwhile) */
    struct call *c = asks[i].c;
    int askkind = asks[i].kind;
    asks[i].c = 0;
    uint16_t *w = kind == HOST_CHOSEN ? malloc(65536 * 2) : 0;
    size_t n = 0;
    if (w && askkind >= 3) {            /* (a colour's text, a message box's nothing: the button in index) */
        char t[64];
        snprintf(t, sizeof t, "%.*s", (int)strnlen(body, len), body);
        n = askkind == 3 ? to_utf16(t, w, 63) : 0;
        w[n++] = 0;
        w[n++] = 0;
        reply(c, (askkind == 3 && n <= 2) || (askkind == 4 && index <= 0) ? HOST_CANCELLED : HOST_CHOSEN,
              (uint32_t)index, w, (uint32_t)(n * 2));
        free(w);
        return;
    }
    for (uint32_t at = 0; w && at < len;) {
        const char *p = body + at;
        size_t k = strnlen(p, len - at);
        at += (uint32_t)k + 1;
        if (!k)
            continue;
        char lin[PATH_MAX], dos[PATH_MAX];
        snprintf(lin, sizeof lin, "%.*s", (int)k, p);
        linux_to_dos(lin, dos, sizeof dos);
        if (n + strlen(dos) + 2 >= 65536)
            break;
        n += to_utf16(dos, w + n, 65536 - n - 1);
        w[n++] = 0;
    }
    if (w)
        w[n++] = 0;
    if (kind != HOST_CHOSEN && kind != HOST_CANCELLED)
        kind = HOST_NONE;
    reply(c, kind == HOST_CHOSEN && n <= 1 ? HOST_CANCELLED : (uint32_t)kind, (uint32_t)index, w,
          (uint32_t)(n * 2));
    free(w);
}

int host_gone(uint64_t tag)
{
    for (int i = 0; i < NHOST; i++)
        if (asks[i].c && asks[i].c->q.tag == tag) {
            unask(asks[i].c);
            thread_forget(asks[i].c);
            free(asks[i].c);
            asks[i].c = 0;
            return 1;
        }
    return 0;
}
