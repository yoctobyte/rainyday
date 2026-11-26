/* Rainyday: an interpreter for ACPI Machine Language (AML), the byte code in
   the DSDT and SSDTs, written from the ACPI specification (6.5, chapters 5,
   19 and 20). The firmware's tables build a namespace of named objects
   (devices, methods, operation regions, fields, data); methods run on
   request ("evaluate \_SB.PCI0._PRT").

   Portable: it reaches the machine only through aml_os.h (memory, I/O
   ports, PCI configuration, time), so the same files build into the kernel
   and into tools/amltest, which runs them over a machine's tables on the
   build host. One evaluation at a time: callers hold the ACPI lock. */
#ifndef RAINYDAY_ACPI_AML_H
#define RAINYDAY_ACPI_AML_H

#include <stddef.h>
#include <stdint.h>

/* object types, numbered as ObjectType() answers */
enum {
    AML_UNINIT, AML_INTEGER, AML_STRING, AML_BUFFER, AML_PACKAGE,
    AML_FIELD_UNIT, AML_DEVICE, AML_EVENT, AML_METHOD, AML_MUTEX,
    AML_REGION, AML_POWER_RES, AML_PROCESSOR, AML_THERMAL, AML_BUFFER_FIELD,
    AML_DDB_HANDLE, AML_DEBUG,
    /* the interpreter's own */
    AML_REFERENCE = 20,                 /* RefOf, Index, a name in a package */
    AML_NAMEREF,                        /* a name in a package, not (yet) found */
};

/* operation region address spaces */
enum {
    AML_SPACE_MEMORY, AML_SPACE_IO, AML_SPACE_PCI, AML_SPACE_EC,
    AML_SPACE_SMBUS, AML_SPACE_CMOS, AML_SPACE_PCIBAR, AML_SPACE_IPMI,
    AML_SPACE_GPIO, AML_SPACE_GSBUS, AML_SPACE_PCC,
    AML_SPACE_TABLE = 0x80,             /* (ours: a DataTableRegion, in memory) */
};

typedef struct aml_obj aml_obj;
typedef struct aml_node aml_node;

/* a native method (\_OSI, ...): args in, a result (or 0: Zero) out */
typedef aml_obj *(*aml_native_fn)(aml_obj **args, int nargs);

enum { AML_REF_NODE, AML_REF_PKG, AML_REF_BUF, AML_REF_SLOT };

struct aml_obj {
    uint32_t refs;
    uint8_t type;
    union {
        uint64_t integer;
        struct { uint32_t len; char *data; } str;               /* NUL-terminated; len without it */
        struct { uint32_t len; uint8_t *data; } buf;
        struct { uint32_t n; aml_obj **elem; } pkg;             /* an element 0: uninitialised */
        struct {
            const uint8_t *code, *end;
            uint8_t flags;                                      /* ArgCount (0-2), Serialized (3), SyncLevel */
            aml_native_fn native;
        } method;
        struct {
            uint8_t space;
            uint64_t base, len;
            aml_node *node;                                     /* (where it was declared: PCI's device) */
            int pci_known;                                      /* PCI: the address below found */
            uint16_t seg;
            uint8_t bus, dev, fn;
        } region;
        struct {
            uint8_t kind;                                       /* AML_FIELD_* */
            uint8_t flags;                                      /* AccessType, LockRule, UpdateRule */
            uint8_t attrib;                                     /* the access attribute (SMBus, ...) */
            uint32_t bit_off, bit_len;
            aml_node *region;                                   /* normal and bank fields */
            aml_node *index, *data;                             /* index fields: two fields */
            aml_node *bank;                                     /* bank fields: the bank register */
            uint64_t bank_value;
        } field;
        struct { aml_obj *buf; uint32_t bit_off, bit_len; } bfield;
        struct {
            uint8_t kind;                                       /* AML_REF_* */
            aml_node *node;                                     /* NODE: the named object */
            aml_obj *obj;                                       /* PKG, BUF: the package or buffer */
            uint32_t index;
            aml_obj **slot;                                     /* SLOT: a local or argument */
            void *frame;                                        /* SLOT: its method's frame (held) */
        } ref;
        struct { char *path; aml_node *scope; } nameref;
        struct { uint8_t sync; uint32_t depth; } mutex;
        struct { uint32_t count; } event;
        struct { uint8_t id; uint32_t pblk; uint8_t pblk_len; } proc;
        struct { uint8_t level; uint16_t order; } power;
    };
};

enum { AML_FIELD_NORMAL, AML_FIELD_INDEX, AML_FIELD_BANK };

struct aml_node {
    uint32_t name;                      /* the NameSeg's four bytes, little-endian */
    aml_node *parent, *child, *next;
    aml_obj *obj;                       /* 0: a scope (\_SB, \_GPE, ...) */
    aml_node *alias;                    /* an Alias: the node it names */
    uint8_t temp;                       /* made by a running method (gone when it returns) */
    uint8_t dead;                       /* gone from the namespace, kept while referenced */
    uint32_t refs;                      /* references (RefOf, a package's names) to it */
};

/* ---- objects ---- */
aml_obj *aml_new(int type);
aml_obj *aml_int(uint64_t v);
aml_obj *aml_string(const char *s, uint32_t len);
aml_obj *aml_buffer(const void *data, uint32_t len);   /* data 0: zeros */
aml_obj *aml_package(uint32_t n);
aml_obj *aml_get(aml_obj *o);                           /* one more reference */
void aml_put(aml_obj *o);                               /* one fewer (0: freed) */
const char *aml_type_name(int type);

/* ---- the namespace ---- */
extern aml_node *aml_root;
extern int aml_int64;                   /* 0: integers are 32 bits (a DSDT of revision < 2) */
int aml_init(void);                     /* the root and the predefined scopes and methods */
int aml_load_table(const void *table, aml_node **handle);   /* a DSDT or SSDT: its code runs */
aml_node *aml_find(aml_node *scope, const char *path);      /* "\\_SB.PCI0", "_PRT", "^FOO" */
aml_node *aml_resolve(aml_node *n);                         /* through aliases */
void aml_path(aml_node *n, char *buf, size_t len);          /* "\\_SB_.PCI0" */
/* every node below scope, depth first; fn returns non-zero to stop */
int aml_walk(aml_node *scope, int (*fn)(aml_node *n, void *arg), void *arg);
int aml_add_native(const char *path, int nargs, aml_native_fn fn);

/* ---- evaluation ---- */
/* the value of node (a method runs with args): 0 and *out (owned by the
   caller) on success; -1: an error (logged); -2: no such object */
int aml_eval(aml_node *node, aml_obj **args, int nargs, aml_obj **out);
int aml_eval_path(aml_node *scope, const char *path, aml_obj **args, int nargs, aml_obj **out);
/* an integer: 0 and *v; else as aml_eval */
int aml_eval_int(aml_node *scope, const char *path, uint64_t *v);
/* a device's _STA (absent: present, enabled, shown, working) */
uint32_t aml_sta(aml_node *dev);
/* conversions for callers (a reference is followed) */
int aml_to_int(aml_obj *o, uint64_t *v);
aml_obj *aml_deref(aml_obj *o);         /* a new reference: what o refers to (else o) */

/* the PCI bus below a device: a root bridge's _BBN (and _SEG), or the
   secondary bus of a PCI-to-PCI bridge (read from it); -1: neither */
int aml_pci_bus_below(aml_node *dev, uint16_t *seg, uint8_t *bus);

/* ---- what the machine provides (an EC, ...) ---- */
/* an address space handler: width in bits; 0 or -1 */
typedef int (*aml_space_fn)(void *ctx, int write, uint64_t addr, int width, uint64_t *v);
void aml_set_space(int space, aml_space_fn fn, void *ctx);
/* Notify(): to the handler, if any */
typedef void (*aml_notify_fn)(aml_node *n, uint64_t value);
void aml_set_notify(aml_notify_fn fn);
/* _REG(space, 1) everywhere a region of that space is declared */
void aml_run_reg(int space);

/* statistics, for tests */
struct aml_stats {
    uint32_t nodes, methods, regions, fields, tables;
    uint32_t errors;                    /* logged errors */
    uint32_t live_objs;
    uint32_t max_depth;                 /* the deepest method nesting seen */
};
extern struct aml_stats aml_stats;

#endif
