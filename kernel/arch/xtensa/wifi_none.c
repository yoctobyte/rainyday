/* Rainyday Xtensa (ESP32-S3): built without WIFI_BLOBS= (wifi.c's place):
   no Wi-Fi libraries, so no radio. */
int wifi_ktest(void);

int wifi_ktest(void)
{
    return -1;
}
