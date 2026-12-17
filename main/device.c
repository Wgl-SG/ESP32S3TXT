#include "device.h"
#include "config.h"

#include <stdio.h>
#include <string.h>

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "mbedtls/md.h"
#include "spi_flash_chip_driver.h"

static uint8_t s_mac[6];
static uint8_t s_fid[8];
static bool    s_ready;
static bool    s_fid_ok;

static void ensure(void)
{
    if (s_ready) return;

    memset(s_mac, 0, sizeof(s_mac));
    esp_read_mac(s_mac, ESP_MAC_WIFI_STA);

    uint64_t id = 0;
    s_fid_ok = false;
    esp_flash_t *f = esp_flash_default_chip;
    /* 不支持的片子在驱动里返回 ESP_ERR_NOT_SUPPORTED，这里按“读不到”处理 */
    if (f && f->chip_drv && f->chip_drv->read_unique_id) {
        if (f->chip_drv->read_unique_id(f, &id) == ESP_OK) s_fid_ok = true;
    }
    memcpy(s_fid, &id, sizeof(s_fid));
    s_ready = true;
}

bool device_ids(uint8_t mac[6], uint8_t flash_id[8])
{
    ensure();
    if (mac) memcpy(mac, s_mac, 6);
    if (flash_id) memcpy(flash_id, s_fid, 8);
    return s_fid_ok;
}

int device_flash_mb(void)
{
    uint32_t sz = 0;
    if (!esp_flash_default_chip) return 0;
    if (esp_flash_get_size(esp_flash_default_chip, &sz) != ESP_OK) return 0;
    return (int)(sz / (1024 * 1024));
}

void device_fp(uint8_t out[8])
{
    ensure();
    if (!out) return;

    /* 指纹 = SHA256("lctxt-fp" || MAC(6) || flashID(8)) 的前 8 字节。
     * 加固定前缀是为了以后要算别的用途时不会撞在一起。 */
    static const char tag[] = "lctxt-fp";
    uint8_t msg[sizeof(tag) - 1 + 6 + 8];
    size_t  n = 0;
    memcpy(msg + n, tag, sizeof(tag) - 1);  n += sizeof(tag) - 1;
    memcpy(msg + n, s_mac, 6);              n += 6;
    memcpy(msg + n, s_fid, 8);              n += 8;

    uint8_t h[32];
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (info && mbedtls_md(info, msg, n, h) == 0) {
        memcpy(out, h, 8);
    } else {
        memset(out, 0, 8);
    }
    memset(h, 0, sizeof(h));
}

void device_info_text(char *buf, size_t n)
{
    if (!buf || !n) return;
    ensure();

    esp_chip_info_t ci;
    esp_chip_info(&ci);

    const char *model = "ESP32";
    switch (ci.model) {
    case CHIP_ESP32S3: model = "ESP32-S3"; break;
    case CHIP_ESP32S2: model = "ESP32-S2"; break;
    case CHIP_ESP32C3: model = "ESP32-C3"; break;
    case CHIP_ESP32:   model = "ESP32";    break;
    default: break;
    }

    char fid[17];
    if (s_fid_ok) {
        snprintf(fid, sizeof(fid), "%02X%02X%02X%02X%02X%02X%02X%02X",
                 s_fid[7], s_fid[6], s_fid[5], s_fid[4],
                 s_fid[3], s_fid[2], s_fid[1], s_fid[0]);
    } else {
        snprintf(fid, sizeof(fid), "-- 读不到 --");
    }

    uint8_t fp[8];
    device_fp(fp);

    /* 12 px 字库一行 22 字，这里每项单独一行、控制在 22 字内，避免折行挤成两行 */
    snprintf(buf, n,
             "芯片 %s %d核 %dMHz\n"
             "Flash %dMB\n"
             "ID %s\n"
             "MAC %02X:%02X:%02X:%02X:%02X:%02X\n"
             "指纹 %02X%02X%02X%02X%02X%02X%02X%02X",
             model, ci.cores, (int)CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
             device_flash_mb(), fid,
             s_mac[0], s_mac[1], s_mac[2], s_mac[3], s_mac[4], s_mac[5],
             fp[0], fp[1], fp[2], fp[3], fp[4], fp[5], fp[6], fp[7]);
}