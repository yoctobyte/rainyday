/* Rainyday: what the machines with an MMU and a device tree share
   (arch/common/: page tables, the big lock, the tick, the device tree's
   memory, PCI, clock and serial ports), and what each such arch provides
   for it. x86-64 and Xtensa have their own of all this. Beside these an
   arch has its pt.h: the page table entries. */
#ifndef RAINYDAY_ARCH_COMMON_H
#define RAINYDAY_ARCH_COMMON_H

#include <stdint.h>
#include "config.h"
#include "asm/layout.h"

/* ---- dtb.c ---- */
extern uint64_t boot_dtb;               /* the device tree, physical (the arch's boot.S) */
/* what a loader gives beside the tree (the arch's early code fills it in; zeros: nothing) */
extern struct boot_beside {
    const char *cmdline;                /* (reachable) */
    uint64_t initrd, initrd_size;       /* physical */
    uint64_t keep_lo, keep_hi;          /* not the allocator's */
} boot_beside;
int cmdline_has(const char *w);         /* the word is on the command line (before main.c reads it) */
int dtb_init(void);                     /* read its header (again is fine); 0, -1 none */
int fdt_irq(int node, int i, int *level);       /* the i-th interrupt of a device tree node, as irq_register_* takes it, or -1 */
void virtio_mmio_scan(void);            /* the tree's virtio devices, to dev/virtio.c */
/* the loader's screen into boot.fb_* (bootfb.c); its size in bytes, 0: none */
#ifdef CONFIG_SCREEN
uint64_t boot_fb_find(void);
uint64_t arch_boot_fb(uint32_t *w, uint32_t *h, uint32_t *pitch);       /* (ARCH_BOOT_FB) its address, 32 bits a pixel, blue first; 0: none */
#else
static inline uint64_t boot_fb_find(void) { return 0; }
#endif
void boot_screen(void);                 /* the console on it, and the keyboards that type there */
/* the arch's: an interrupt specifier of its controller's, n cells; -1: none */
int irq_spec(const uint32_t *c, int n, int *level);

/* ---- vm.c ---- */
void vm_map_ram(void);                  /* boot.mmap's RAM into the direct map (before pmm_init) */
#ifdef ARCH_PTE32
typedef uint32_t pte_t;                 /* a page table entry, as the CPU has it */
#else
typedef uint64_t pte_t;
#endif
/* a swap entry's number (mm/swap.c: (area << 32 | slot) + 1) in 29 bits, for
   the entries that have no room for all 40: 8 areas of 2^26 pages; ~0: too large */
static inline uint32_t soft_pack(uint64_t val)
{
    uint64_t v = val - 1;
    return v >> 35 || (uint32_t)v >> 26 ? ~0u : (uint32_t)(v >> 32) << 26 | (uint32_t)v;
}
static inline uint64_t soft_unpack(uint32_t p) { return ((uint64_t)(p >> 26 & 7) << 32 | (p & 0x3FFFFFF)) + 1; }
int vm_table_fill(pte_t *table, int from, int n);       /* empty tables under n slots; -1: no memory */
extern int vm_up;                       /* the frame allocator runs */
/* the arch's: one program's (or the kernel's: vm_kernel_pml4()) translation
   of va out of every CPU's TLB; done for sure only after tlb_wait */
void tlb_inval(uint64_t pml4, uint64_t va);
void tlb_tables(uint64_t pml4, uint64_t va);    /* tlb_inval, where a table on the way to va goes or comes */
void tlb_wait(void);
void tlb_poll(void);                    /* this CPU waits with interrupts masked, or got IPI_FLUSH: what others asked of its TLB */
void tlb_all(void);                     /* everything, at once */
void tlb_made(uint64_t pml4, uint64_t va);      /* an entry stored where none was: to be seen from here */
void sync_code(uint64_t pa, uint64_t n);        /* bytes about to be run: every CPU's fetches see them */
/* tlb.c (an arch that adds it to its ARCH_SRCS) does tlb_inval to tlb_all by messages, over the arch's: */
void tlb_drop(uint64_t va);             /* va's translation, a program's or the kernel's, out of this CPU's TLB */
void tlb_here_all(void);                /* everything out of it */
void code_here(void);                   /* this CPU's fetches see what was written */
void tlb_switching(void);               /* vm_switch's, with tlb.c: cr3 is set, the programs' part not dropped yet */
void tlb_maps_changed(void);            /* kernel memory was mapped: the others empty theirs before they use it */
void tlb_code_changed(void);
void vm_space_gone(uint64_t pml4);      /* no CPU is on these tables any more; about to be freed */
void vm_space_new(pte_t *root);         /* a new space's top table */

/* ---- smp.c ---- */
enum { IPI_RESCHED, IPI_FLUSH, IPI_STOP };
void smp_ipi(int what);                 /* such a message came */
void smp_joined(void);                  /* a new CPU, set up: counted in, and off to the scheduler */
void bkl_taken(void);                   /* the arch's: this CPU has just got the lock (what others changed meanwhile) */
int smp_wait_for(int cpu);              /* its starter: until it is; -1: it never came */
uint64_t smp_stack(void);               /* the top of a stack for one; 0: no memory */
void ipi_send(int cpu, int what);       /* the arch's */
void timer_cpu_init(void);              /* this CPU's timer, ticking */

/* hibernation (an arch with ARCH_HIBERNATE): the others wait here, at the
   lock the boot CPU holds, until the machine is off; and come back there */
#ifdef ARCH_HIBERNATE
extern volatile int smp_parking;
void smp_park_here(void);
static inline void smp_park_poll(void) { if (smp_parking) smp_park_here(); }
void smp_unparked(void);                /* a CPU just started: back to there, if it was parked (no return) */
#else
static inline void smp_park_poll(void) { }
static inline void smp_unparked(void) { }
#endif

/* ---- timer.c: cycles() (asm/clock.h) is the arch's counter ---- */
void clock_start(uint64_t hz, const char *what);        /* it runs at hz */
void clock_resume(uint64_t ns);          /* the machine was off since clock_ns() was ns */
void timer_irq(int user);               /* this CPU's timer came */
void timer_set(uint64_t at);            /* the arch's: the interrupt when cycles() reaches at */
void timer_cpu_setup(void);             /* the arch's: the interrupt on, on this CPU */

void rtc_resume(void);                  /* rtc.c: and the time of day from its chip again */
int rtc_wake_at(uint64_t epoch);        /* its alarm set for then (0: off); the interrupt it comes by, -1: none */

/* ---- what wakes a machine suspended to RAM, beside the clock ----
   the interrupts of it into irq[] (at most max); how many */
int serial_wake(int *irq, int max);     /* serial.c: the ports the tree calls a "wakeup-source" */
#ifdef ARCH_GPIO_KEYS                   /* gpio_keys.c */
void gpio_keys_init(void);
int gpio_keys_wake(int *irq, int max);
void gpio_keys_resume(void);
#else
static inline int gpio_keys_wake(int *irq, int max) { (void)irq; (void)max; return 0; }
static inline void gpio_keys_resume(void) { }
#endif

/* ---- pci.c ---- */
/* firmware.c: UEFI's tables */
int firmware_ram(uint64_t pa, uint64_t len);
const uint8_t *firmware_root(const char *name, uint64_t len);

/* the host bridge and its devices' configuration space: ecam.c, or the arch's */
/* ACPI's word (an arch with ARCH_ACPI_LINES): the line of a root device's pin 0-3; -1 none */
#if defined ARCH_ACPI_LINES && defined CONFIG_AML
int acpi_root_line(int dev, int pin);
void pci_firmware_range(uint64_t base, uint64_t len);   /* pci.c: the memory of the root, by its _CRS */
extern int acpi_s5_type;                /* \_S5's, once the DSDT is run; -1 */
#else
#define acpi_s5_type (-1)
static inline int acpi_root_line(int dev, int pin) { (void)dev; (void)pin; return -1; }
#endif
int pci_host(int *bus_max);             /* its node, and the highest bus it could have; -1: none */
uint32_t pci_host_read(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off);
void pci_host_write(uint8_t bus, uint8_t dev, uint8_t fn, uint16_t off, uint32_t v);
/* the arch's: the message by which device dev (as the controller knows it)
   raises msi_alloc's interrupt; 0, or an error */
int msi_message(uint32_t dev, int irq, uint64_t *address, uint32_t *data);
/* gic.c: where such messages are written (0: nowhere), and whether the
   controller checks for each who sent it */
uint64_t msi_doorbell(void);
int msi_checked(void);

#endif
