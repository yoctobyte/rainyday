/* pressure stall information (psi.c, ticket 0211): how much of the time
   threads waited for a CPU, for memory or for a disk, for the machine
   (/proc/pressure) and each cgroup (cpu.pressure, memory.pressure,
   io.pressure); and the load average (/proc/loadavg) */
#ifndef PSI_H
#define PSI_H
#include <stdint.h>
#include <stddef.h>

enum { PSI_CPU, PSI_MEM, PSI_IO, PSI_RES };
enum { PSI_SOME, PSI_FULL };

struct psi {
    uint64_t total[PSI_RES][2];         /* ns stalled: some, full */
    uint64_t last[PSI_RES][2];          /* total at the last average */
    uint32_t avg[PSI_RES][2][3];        /* avg10, avg60, avg300: hundredths of a percent, x 100 */
    uint64_t avg_at;                    /* the tick of the last average */
    uint32_t seen;                      /* the tick's look that counted in it last */
    uint16_t run, cpuwait, mem, io, nonidle, busy;      /* that look's threads */
};

void psi_tick(uint64_t n);              /* ticks_work's: n ticks went by */
long psi_show(struct psi *ps, int res, char *s, size_t size);     /* ps 0: the machine's */
void psi_loadavg(unsigned long *one, unsigned long *five, unsigned long *fifteen);    /* fixed point, 11 bits */
/* cgroup.c's: the psi of p's cgroup and those above it, the root's left out; how many */
struct proc;
int cgroup_psi(struct proc *p, struct psi **out, int max);

/* triggers (Linux's PSI monitor): "some|full THRESHOLD_US WINDOW_US"
   written to a pressure file; its poll tells POLLPRI when the stall in
   the last window passed the threshold, at most once a window */
struct file;
struct inode;
struct cgroup;
long psi_trig_write(struct file *f, const void *buf, uint64_t n);
int psi_trig_poll(struct file *f);
void psi_trig_free(struct file *f);
/* cgroup.c's: ip a cgroup's cpu/memory/io.pressure? its resource, the
   psi (0: the root's, the machine's) and the cgroup, held; 0: not one */
int cgroup_pressure_file(struct inode *ip, int *res, struct psi **ps, struct cgroup **cg);
int cgroup_gone(struct cgroup *cg);

#endif
