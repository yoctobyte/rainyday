/* Gibux Xtensa (ESP32-S3): from entry.S's call_start_cpu0 to kmain. The
   bootloader left the watchdogs it started running; the app descriptor it
   checks before it loads us is here too. */
#include <stdint.h>
#include <stddef.h>
#include "asm/io.h"
#include "asm/trap.h"
#include "asm/trapframe.h"

void kmain(uint64_t info_phys, uint64_t magic);
void xtensa_start(void);

/* The app descriptor (ESP-IDF's esp_app_desc_t, esp_app_desc.h): the first
   bytes of the first DROM segment (esp32s3.ld). Without it the bootloader
   refuses the image. */
struct app_desc {
    uint32_t magic_word;
    uint32_t secure_version;
    uint32_t reserv1[2];
    char version[32];
    char project_name[32];
    char time[16];
    char date[16];
    char idf_ver[32];
    uint8_t app_elf_sha256[32];
    uint16_t min_efuse_blk_rev_full;    /* major * 100 + minor */
    uint16_t max_efuse_blk_rev_full;
    uint8_t mmu_page_size;              /* log2 */
    uint8_t reserv3[3];
    uint32_t reserv2[18];
};
_Static_assert(sizeof(struct app_desc) == 256, "esp_app_desc_t is 256 bytes");

__attribute__((section(".rodata_desc"), used))
const struct app_desc app_desc = {
    .magic_word = 0xABCD5432,
    .version = "gibux",
    .project_name = "gibux",
    .idf_ver = "v6.0.1",
    .max_efuse_blk_rev_full = 199,      /* (ESP-IDF's default) */
    .mmu_page_size = 16,                /* 64 KB */
};

/* entry.S's frame offsets against the struct */
_Static_assert(offsetof(struct trapframe, ps) == TF_PS, "TF_PS");
_Static_assert(offsetof(struct trapframe, lcount) == TF_LCOUNT, "TF_LCOUNT");
_Static_assert(offsetof(struct trapframe, a) == TF_A, "TF_A");
_Static_assert(offsetof(struct trapframe, vector) == TF_VECTOR, "TF_VECTOR");
_Static_assert(sizeof(struct trapframe) == TF_SIZE, "TF_SIZE");

#define WDT_KEY         0x50D83AA1u
#define RTC_WDTCONFIG0  0x60008098u     /* the RTC watchdog: 9 s, then a reset */
#define RTC_WDTWPROTECT 0x600080B0u
#define TIMG0_WDTCONFIG0  0x6001F048u   /* timer group 0's */
#define TIMG0_WDTWPROTECT 0x6001F064u
#define WDT_EN          (1u << 31)

static void watchdogs_off(void)
{
    writel(WDT_KEY, REG(RTC_WDTWPROTECT));
    writel(readl(REG(RTC_WDTCONFIG0)) & ~WDT_EN, REG(RTC_WDTCONFIG0));
    writel(0, REG(RTC_WDTWPROTECT));
    writel(WDT_KEY, REG(TIMG0_WDTWPROTECT));
    writel(readl(REG(TIMG0_WDTCONFIG0)) & ~WDT_EN, REG(TIMG0_WDTCONFIG0));
    writel(0, REG(TIMG0_WDTWPROTECT));
}

void xtensa_start(void)
{
    watchdogs_off();
    kmain(0, 0);
    for (;;)
        ;
}
