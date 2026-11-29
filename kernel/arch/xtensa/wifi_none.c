/* Rainyday Xtensa (ESP32-S3): built without WIFI_BLOBS= (wifi.c's place):
   no Wi-Fi libraries, so no radio. */
int wifi_ktest(void);
void wifi_phy_enable(void);
void wifi_phy_disable(void);

int wifi_param(const char *w);
void rainyday_wlan_start(void);

int wifi_param(const char *w)
{
    (void)w;
    return -1;                          /* (no Wi-Fi libraries in this kernel: WIFI_BLOBS=) */
}

void rainyday_wlan_start(void) {}

void wifi_phy_enable(void) {}
void wifi_phy_disable(void) {}

int wcrypto_ktest(void);

int wcrypto_ktest(void)
{
    return -1;
}

int wifi_ktest(void)
{
    return -1;
}
