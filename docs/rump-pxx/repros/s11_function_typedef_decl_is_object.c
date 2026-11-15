/* sys/conf.h: dev_type_open(bdev_open) == "dev_open_t bdev_open;" declares a
 * FUNCTION. CHECK nm: gcc U yopen; pxx B yopen (a 4-byte object) */
typedef int d_open_t(int, int);
d_open_t yopen;
int call(void) { return yopen(0, 0); }
