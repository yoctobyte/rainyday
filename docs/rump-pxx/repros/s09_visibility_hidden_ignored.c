/* CHECK: readelf -s shows DEFAULT visibility for hid; gcc HIDDEN */
__attribute__((visibility("hidden"))) int hid(void) { return 1; }
