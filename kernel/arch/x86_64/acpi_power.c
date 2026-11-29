/* Rainyday x86-64: a laptop's power through ACPI (ACPI 6.5 §10, §9.4.4): the
   batteries (PNP0C0A: _STA, _BIF or _BIX, _BST), the AC adapter (ACPI0003:
   _PSR) and the lid (PNP0C0D: _LID). The batteries and the adapter are
   /sys/class/power_supply/NAME, as Linux's drivers/acpi/battery.c and ac.c
   make them (what UPower and GNOME read); the lid is an input device with
   SW_LID (what logind watches). Their methods often read the embedded
   controller (ec.c). Values are asked of the firmware when a file is read;
   Notify(0x80, 0x81) sends the supply's change uevent, the lid's reports
   the switch again. */
#include <stdint.h>
#include "../../acpi/acpi.h"
#include "../../acpi/aml.h"
#include "../../acpi/power.h"
#include "../../dev/input.h"
#include "../../kprintf.h"
#include "../../lib/string.h"
#include "asm/clock.h"

#define NSUPPLY 4
#define SW_LID 0x00
#define BUS_HOST 0x19

static struct supply {
    aml_node *n;
    int battery;
    char name[8];
} supplies[NSUPPLY];
static int nsupplies;
static aml_node *lid;
static struct input_dev *lid_dev;
static void cache_drop(int i);

/* n's own _HID or _CID: hid as a string ("PNP0C0A"), or its EISA id */
static int own_id(aml_node *n, const char *what, const char *hid, uint32_t eisa)
{
    aml_node *h = aml_find(n, what);
    aml_obj *o = 0;
    int yes = 0;
    if (h && h->parent == n && aml_eval(h, 0, 0, &o) == 0 && o)
        yes = (o->type == AML_INTEGER && (uint32_t)o->integer == eisa) ||
              (o->type == AML_STRING && strcmp(o->str.data, hid) == 0);
    aml_put(o);
    return yes;
}

static int is(aml_node *n, const char *hid, uint32_t eisa)
{
    return own_id(n, "_HID", hid, eisa) || own_id(n, "_CID", hid, eisa);
}

static void node_name(aml_node *n, char *out)
{
    int k = 0;
    for (; k < 4; k++)
        out[k] = (char)(n->name >> (8 * k));
    while (k > 0 && out[k - 1] == '_')  /* ("AC__": "AC") */
        k--;
    out[k] = 0;
}

static int found(aml_node *n, void *arg)
{
    (void)arg;
    if (!n->obj || n->obj->type != AML_DEVICE)
        return 0;
    int bat = is(n, "PNP0C0A", 0x0A0CD041), ac = !bat && is(n, "ACPI0003", 0);
    if ((bat || ac) && nsupplies < NSUPPLY && (aml_sta(n) & 1)) {
        struct supply *s = &supplies[nsupplies++];
        s->n = n;
        s->battery = bat;
        node_name(n, s->name);
    } else if (!lid && is(n, "PNP0C0D", 0x0D0CD041) && (aml_sta(n) & 1)) {
        lid = n;
    }
    return 0;
}

/* the lid's switch: on (1) when shut, as Linux's button.c reports it */
static void lid_report(void)
{
    uint64_t open = 1;
    if (!lid_dev || aml_eval_int(lid, "_LID", &open) < 0)
        return;
    input_event(lid_dev, EV_SW, SW_LID, !open);
    input_sync(lid_dev);
}

void acpi_power_init(void)
{
    aml_walk(0, found, 0);
    if (lid && (lid_dev = input_new("Lid Switch", BUS_HOST, 0, 5))) {
        input_set(lid_dev, EV_SW, SW_LID);
        if (input_register(lid_dev) < 0)
            lid_dev = 0;
        lid_report();
    }
    if (nsupplies || lid)
        kprintf("acpi: %d power supplies, %s lid\n", nsupplies, lid ? "a" : "no");
}

int acpi_power_notify(aml_node *n, uint64_t value)
{
    if (n == lid && value == 0x80) {
        lid_report();
        return 1;
    }
    for (int i = 0; i < nsupplies; i++)
        if (supplies[i].n == n && (value == 0x80 || value == 0x81 || value == 0x82)) {
            cache_drop(i);              /* (the change's values are the new ones) */
            sysfs_power_changed(i);     /* (status, or the battery's information: 0x81) */
            return 1;
        }
    return 0;
}

int acpi_power_count(void) { return nsupplies; }
const char *acpi_power_name(int i) { return i >= 0 && i < nsupplies ? supplies[i].name : 0; }
int acpi_power_battery(int i) { return i >= 0 && i < nsupplies && supplies[i].battery; }

/* the battery's static information, _BIX's laid out as _BIF's (power unit,
   design capacity, last full, technology, design voltage, ..., model,
   serial, type, OEM: 13), ints at v, strings at str (9..12) */
struct binfo {
    uint64_t v[9];
    char str[4][32];
};

static void obj_str(aml_obj *o, char *out, size_t n)
{
    out[0] = 0;
    if (!o)
        return;
    aml_obj *d = aml_deref(o);
    if (d && d->type == AML_STRING) {
        size_t k = d->str.len < n - 1 ? d->str.len : n - 1;
        memcpy(out, d->str.data, k);
        out[k] = 0;
        while (k > 0 && out[k - 1] == ' ')
            out[--k] = 0;
    } else if (d && d->type == AML_BUFFER) {
        size_t k = 0;
        for (; k < d->buf.len && k < n - 1 && d->buf.data[k]; k++)
            out[k] = (char)d->buf.data[k];
        out[k] = 0;
    }
    aml_put(d);
}

static int pkg_int(aml_obj *p, uint32_t i, uint64_t *v)
{
    *v = 0xFFFFFFFF;
    if (!p || p->type != AML_PACKAGE || i >= p->pkg.n || !p->pkg.elem[i])
        return -1;
    return aml_to_int(p->pkg.elem[i], v);
}

static int battery_info(aml_node *n, struct binfo *b)
{
    aml_obj *p = 0;
    memset(b, 0, sizeof *b);
    int bix = aml_eval_path(n, "_BIX", 0, 0, &p) == 0 && p && p->type == AML_PACKAGE && p->pkg.n >= 20;
    if (!bix) {
        aml_put(p);
        p = 0;
        if (aml_eval_path(n, "_BIF", 0, 0, &p) < 0 || !p || p->type != AML_PACKAGE || p->pkg.n < 13) {
            aml_put(p);
            return -1;
        }
    }
    uint32_t base = bix ? 1 : 0;        /* (_BIX: its revision first, the cycle count after the low level) */
    for (uint32_t i = 0; i < 7; i++)
        pkg_int(p, base + i, &b->v[i]);
    if (bix)
        pkg_int(p, 8, &b->v[7]);        /* the cycle count */
    else
        b->v[7] = 0xFFFFFFFF;
    uint32_t s0 = bix ? 16 : 9;
    for (uint32_t i = 0; i < 4 && s0 + i < p->pkg.n; i++)
        obj_str(p->pkg.elem[s0 + i], b->str[i], sizeof b->str[i]);
    aml_put(p);
    return 0;
}

/* _BST: state (1 discharging, 2 charging, 4 critical), rate, remaining, voltage */
static int battery_status(aml_node *n, uint64_t st[4])
{
    aml_obj *p = 0;
    int r = -1;
    if (aml_eval_path(n, "_BST", 0, 0, &p) == 0 && p && p->type == AML_PACKAGE && p->pkg.n >= 4) {
        for (uint32_t i = 0; i < 4; i++)
            pkg_int(p, i, &st[i]);
        r = 0;
    }
    aml_put(p);
    return r;
}

static const char *technology(const char *type)
{
    static const struct { const char *t, *name; } k[] = {
        { "LION", "Li-ion" }, { "LI-ION", "Li-ion" }, { "LIP", "Li-poly" }, { "LIPO", "Li-poly" },
        { "NIMH", "NiMH" }, { "NICD", "NiCd" }, { "LIFE", "LiFe" },
    };
    char up[16];
    size_t i = 0;
    for (; type[i] && i < sizeof up - 1; i++)
        up[i] = type[i] >= 'a' && type[i] <= 'z' ? (char)(type[i] - 32) : type[i];
    up[i] = 0;
    for (size_t j = 0; j < sizeof k / sizeof k[0]; j++)
        if (strcmp(up, k[j].t) == 0)
            return k[j].name;
    return "Unknown";
}

#define UNKNOWN(v) ((v) == 0xFFFFFFFF || (v) == 0xFFFFFFFFFFFFFFFFull)

/* the supply's attributes, as Linux names them, NAME=value lines (each
   value in Linux's units: µWh, µAh, µW, µA, µV), into buf; its length */
static long attrs_now(int i, char *buf, size_t n);

/* asked at most once a second a supply (as Linux's battery cache_time):
   the methods run under the big lock, often reading the embedded
   controller, waiting in place when they Sleep, and anyone may read the
   files */
static struct { uint64_t at; long len; char text[1024]; } cache[NSUPPLY];

long acpi_power_attrs(int i, char *buf, size_t n)
{
    if (i < 0 || i >= nsupplies)
        return 0;
    uint64_t now = clock_ns();
    if (!cache[i].at || now - cache[i].at >= 1000000000ull) {
        cache[i].len = attrs_now(i, cache[i].text, sizeof cache[i].text);
        cache[i].at = now ? now : 1;
    }
    long k = cache[i].len < (long)n ? cache[i].len : (long)n;
    memcpy(buf, cache[i].text, (size_t)k);
    return k;
}

static void cache_drop(int i)
{
    cache[i].at = 0;
}

static long attrs_now(int i, char *buf, size_t n)
{
    if (i < 0 || i >= nsupplies)
        return 0;
    struct supply *s = &supplies[i];
    long k = 0;
#define ADD(...) do { if ((size_t)k < n) k += ksnprintf(buf + k, n - (size_t)k, __VA_ARGS__); } while (0)
    if (!s->battery) {
        uint64_t on = 0;
        aml_eval_int(s->n, "_PSR", &on);
        ADD("type=Mains\nonline=%d\n", on ? 1 : 0);
        return (size_t)k < n ? k : (long)n;
    }
    int present = (aml_sta(s->n) & 0x10) != 0;
    ADD("type=Battery\npresent=%d\n", present);
    struct binfo b;
    uint64_t st[4];
    if (!present || battery_info(s->n, &b) < 0 || battery_status(s->n, st) < 0) {
        ADD("status=Unknown\n");
        return (size_t)k < n ? k : (long)n;
    }
    int mwh = b.v[0] == 0;              /* power unit: 0 mW(h), 1 mA(h) */
    uint64_t full = !UNKNOWN(b.v[2]) && b.v[2] ? b.v[2] : b.v[1], now = st[2];
    const char *status = (st[0] & 2) ? "Charging" : (st[0] & 1) ? "Discharging" :
                         (!UNKNOWN(now) && !UNKNOWN(full) && full && now >= full) ? "Full" : "Not charging";
    ADD("status=%s\n", status);
    ADD("technology=%s\n", technology(b.str[2]));
    if (!UNKNOWN(b.v[7]))
        ADD("cycle_count=%llu\n", (unsigned long long)b.v[7]);
    if (!UNKNOWN(b.v[4]))
        ADD("voltage_min_design=%llu\n", (unsigned long long)b.v[4] * 1000);
    if (!UNKNOWN(st[3]))
        ADD("voltage_now=%llu\n", (unsigned long long)st[3] * 1000);
    const char *q = mwh ? "energy" : "charge", *r = mwh ? "power_now" : "current_now";
    if (!UNKNOWN(st[1]))
        ADD("%s=%llu\n", r, (unsigned long long)st[1] * 1000);
    if (!UNKNOWN(b.v[1]))
        ADD("%s_full_design=%llu\n", q, (unsigned long long)b.v[1] * 1000);
    if (!UNKNOWN(full))
        ADD("%s_full=%llu\n", q, (unsigned long long)full * 1000);
    if (!UNKNOWN(now))
        ADD("%s_now=%llu\n", q, (unsigned long long)now * 1000);
    if (!UNKNOWN(now) && !UNKNOWN(full) && full)
        ADD("capacity=%llu\n", (unsigned long long)(now >= full ? 100 : now * 100 / full));
    ADD("capacity_level=%s\n", (st[0] & 4) ? "Critical" : !strcmp(status, "Full") ? "Full" : "Normal");
    ADD("model_name=%s\nserial_number=%s\nmanufacturer=%s\n", b.str[0], b.str[1], b.str[3]);
#undef ADD
    return (size_t)k < n ? k : (long)n;
}
