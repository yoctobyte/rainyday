/* drivers/gpu: the kernel side started and nothing else (make boot):
   FreeBSD's SYSINITs (locks, the clock, LinuxKPI, the DRM core's module
   loads), then the devices it made. The first test that the kernel side
   links and runs. */
#include <stdio.h>

void bsd_init(void);
void bsd_dev_names(const char *prefix, void (*fn)(void *arg, const char *name), void *arg);

static void show(void *arg, const char *name)
{
    (void)arg;
    printf("dev: %s\n", name);
}

int main(void)
{
    bsd_init();
    printf("boot: the kernel side is up\n");
    bsd_dev_names("", show, 0);
    return 0;
}
