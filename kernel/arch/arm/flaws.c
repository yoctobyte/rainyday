/* Rainyday arm: the CPU's speculation flaws (0163), as Arm lists them for its
   own CPUs, and what is done: Linux's way for 32-bit ARM.
     Spectre v2: the branch predictor emptied when a CPU changes to another
       program's memory, and when a program touched or jumped to a kernel
       address: BPIALL, on a Cortex-A15 ICIALLU (which does it if the
       firmware has set ACTLR.IBE).
     The branch history (Spectre-BHB): on each entry from a program eight
       branches overwrite it, or BPIALL (entry.S, entry_branches).
   nospectre_v2, nospectre_bhb, mitigations=off: not; spectre_v2=on: on any
   CPU (to see that the paths work: QEMU's CPUs predict nothing). ARMv6's
   own, the ARM1176, has none of these. */
#include <stdint.h>
#include "asm/smp.h"
#include "../../lib/string.h"
#include "../common/common.h"
#include "arm.h"

const char *cpu_vulnerability(const char *name);
void predictor_check(void);
void predictor_flush(void);

uint32_t entry_branches;                /* entry.S: how many; 1 << 31: BPIALL; 0: nothing */

enum { NONE, BPIALL, ICIALLU };
static uint8_t empties[MAXCPU];         /* each CPU's way (they need not be of one kind) */
static uint8_t v2_done, v2_open, bhb_open, meltdown, ssb;    /* the worst of all CPUs */

void predictor_flush(void)              /* interrupts masked */
{
    switch (empties[cpu_index()]) {
    case BPIALL:  write_cp(0, 0, c7, c5, 6); break;
    case ICIALLU: write_cp(0, 0, c7, c5, 0); break;
    default:      return;
    }
#if __ARM_ARCH >= 7
    __asm__ volatile ("dsb nsh\n\tisb" : : : "memory");
#endif
}

void predictor_check(void)              /* each CPU, as it starts */
{
#if __ARM_ARCH >= 7
    uint32_t id = read_cp(0, c0, c0, 0), part = id >> 4 & 0xFFF, by = id >> 24;
    int off = cmdline_has("mitigations=off"), how = NONE, firmware = 0;
    uint32_t branches = 0;
    if ((by == 0x41 && part == 0xC0F) || (by == 0x42 && part == 0x00F)) {       /* Cortex-A15, Brahma-B15 */
        how = ICIALLU;
        branches = 8;
        if (!(read_cp(0, c1, c0, 1) & 1)) {
            firmware = 1;               /* (IBE is not set: ICIALLU leaves the predictor alone) */
            how = NONE;
        }
    } else if (by == 0x41) {
        switch (part) {
        case 0xC0D: case 0xC0E:         /* Cortex-A12, A17 */
            how = BPIALL;
            break;
        case 0xD0A:                     /* Cortex-A75 */
            meltdown = 1;
            /* fall through */
        case 0xD09:                     /* A73 */
            how = BPIALL;
            branches = 1u << 31;
            ssb = 1;
            break;
        case 0xD07: case 0xD08:         /* A57, A72: by a call to the firmware, not done here */
            firmware = 1;
            branches = 8;
            ssb = 1;
            break;
        }
    }
    int needs = how != NONE || firmware;
    if (cmdline_has("spectre_v2=on")) {
        how = how == NONE ? BPIALL : how;
        branches = branches ? branches : 8;
    }
    if (off || cmdline_has("nospectre_v2"))
        how = NONE;
    empties[cpu_index()] = (uint8_t)how;
    if (needs && how == NONE)
        v2_open = 1;
    if (needs && firmware)
        v2_open = 1;
    if (how != NONE)
        v2_done = (uint8_t)how;
    if (branches && (off || cmdline_has("nospectre_v2") || cmdline_has("nospectre_bhb")))
        bhb_open = 1;
    else if (branches)
        entry_branches = branches;
#endif
}

/* sysfs.c's: Linux's texts */
const char *cpu_vulnerability(const char *name)
{
    static const char none[] = "Not affected", vuln[] = "Vulnerable";
    if (!strcmp(name, "meltdown"))
        return meltdown ? vuln : none;
    if (!strcmp(name, "spectre_v1"))    /* (uaccess.c's masks, nospec.h) */
        return "Mitigation: __user pointer sanitization";
    if (!strcmp(name, "spectre_v2")) {
        if (v2_open)
            return vuln;
        if (!v2_done)
            return none;
        if (bhb_open)                   /* (Linux says "Mitigation:" of this) */
            return "Vulnerable: Branch predictor hardening, but not BHB";
        return v2_done == ICIALLU ? "Mitigation: I-cache invalidation" : "Mitigation: Branch predictor hardening";
    }
    if (!strcmp(name, "spec_store_bypass"))
        return ssb ? vuln : none;
    if (!strcmp(name, "l1tf") || !strcmp(name, "mds"))
        return none;
    return 0;
}
