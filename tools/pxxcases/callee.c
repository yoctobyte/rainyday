/* the other object: what case 1 calls across objects */
unsigned long tick_src(void) { static unsigned long t; return ++t; }
