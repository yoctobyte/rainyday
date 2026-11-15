/* rump RUMP_CURLWP=__thread: curlwp_storage. In --emit-obj it is a plain .bss
 * global shared by all threads (pxx warns); gcc emits .tbss + TLS relocs */
__thread void *curlwp_storage;
void *get(void) { return curlwp_storage; }
void set(void *p) { curlwp_storage = p; }
