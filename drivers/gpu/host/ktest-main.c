/* drivers/gpu: test/ktest.c's runner (make ktest) */
void bsd_init(void);
int bsd_selftest(void);
int main(void) { bsd_init(); return bsd_selftest() ? 1 : 0; }
