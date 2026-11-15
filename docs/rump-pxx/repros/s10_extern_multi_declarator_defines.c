/* sys/device.h: extern const device_suspensor_t * const a, * const b, * const c;
 * CHECK nm: gcc U a/b/c; pxx U a but B b, B c -- and only 4 bytes each.
 * In the rump link: "multiple definition of rumpns_device_suspensor_system" */
struct d { int x; };
extern const struct d * const a, * const b, * const c;
int f(void) { return a->x + b->x + c->x; }
