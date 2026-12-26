/* Rainyday: system sleep (power.c). */
#ifndef RAINYDAY_POWER_H
#define RAINYDAY_POWER_H
int pm_can_suspend(void);       /* suspend to RAM is there */
long pm_suspend(void);          /* 0: slept and woke; -errno */
int pm_can_hibernate(void);     /* an image to disk can be written (a resume disk given) */
long pm_hibernate(void);        /* 0: back from the image; -errno */
int pm_devices_suspend(void *keep);     /* (for the arch, before an image is taken back: keep 0) */
void pm_set_resume(const char *name);   /* the resume disk: "vdb", "/dev/vdb" */
const char *pm_resume_name(void);
void pm_set_resume_offset(uint64_t pages);  /* resume_offset=: a swap file's header, in pages on the resume disk */
uint64_t pm_resume_offset(void);
void pm_try_resume(void);       /* at boot: an image there taken back (no return) */
#endif
