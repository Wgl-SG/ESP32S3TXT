#include "vault.h"
#include "crypto.h"
#include "config.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "mbedtls/md.h"

static const char *TAG = "vault";

#define V_MAGIC     0x31544C56u        /* "VLT1" */
#define V_VER       1
#define V_HDR_SZ    64
#define V_ENT_SZ    72
#define V_ENT_MAX   8
#define V_PAYLOAD   0x1000u
#define NVS_NS      "lctxt"
#define NVS_KEY_WIPE "wipe"

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t ver;
    uint16_t count;
    uint32_t iters;
    uint8_t  salt[16];
    uint8_t  rsv[36];
} v_hdr_t;

typedef struct __attribute__((packed)) {
    uint32_t off;
    uint32_t len;
    uint16_t w;
    uint16_t h;
    uint8_t  iv[16];
    uint8_t  mac[32];
    char     name[12];
} v_ent_t;

static const esp_partition_t *s_part;
static bool     s_ready;
static v_hdr_t  s_hdr;
static uint8_t  s_key[64];
static bool     s_unlocked;

static volatile int  s_wipe_pct = -1;
static volatile bool s_wipe_done;

/* ---------------- 头部 ---------------- */

void vault_init(void)
{
    s_ready = false;
    memset(&s_hdr, 0, sizeof(s_hdr));

    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                      ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
    if (!s_part) {
        ESP_LOGW(TAG, "no factory partition");
        return;
    }
    if (s_part->size < (VAULT_PART_OFF + VAULT_SIZE)) {
        ESP_LOGW(TAG, "factory too small: %u", (unsigned)s_part->size);
        s_part = NULL;
        return;
    }
    s_ready = true;

    if (esp_partition_read(s_part, VAULT_PART_OFF, &s_hdr, sizeof(s_hdr)) != ESP_OK) {
        memset(&s_hdr, 0, sizeof(s_hdr));
        return;
    }
    if (s_hdr.magic != V_MAGIC || s_hdr.ver != V_VER || s_hdr.count > V_ENT_MAX) {
        ESP_LOGI(TAG, "no vault payload");
        memset(&s_hdr, 0, sizeof(s_hdr));
        return;
    }
    ESP_LOGI(TAG, "vault: %u image(s), iters=%u", (unsigned)s_hdr.count, (unsigned)s_hdr.iters);
}

static bool read_ent(int i, v_ent_t *e)
{
    if (!s_ready || i < 0 || i >= (int)s_hdr.count) return false;
    size_t off = VAULT_PART_OFF + V_HDR_SZ + (size_t)i * V_ENT_SZ;
    return esp_partition_read(s_part, off, e, sizeof(*e)) == ESP_OK;
}

int vault_count(void)
{
    return s_hdr.magic == V_MAGIC ? (int)s_hdr.count : 0;
}

bool vault_has_data(void)
{
    return vault_count() > 0;
}

const char *vault_name(int i)
{
    static char buf[13];
    v_ent_t e;
    if (!read_ent(i, &e)) return "";
    memcpy(buf, e.name, 12);
    buf[12] = '\0';
    return buf;
}

/* ---------------- 解密钥 ---------------- */

void vault_lock(void)
{
    memset(s_key, 0, sizeof(s_key));
    s_unlocked = false;
}

bool vault_unlocked(void)
{
    return s_unlocked;
}

/* 流式验签：mac = HMAC(mac_key, iv || w || h || ct)，避免为了验签把整张图读进内存两遍 */
static bool verify_ent(const v_ent_t *e)
{
    if (e->len == 0 || e->len > VAULT_SIZE || e->off < V_PAYLOAD ||
        (e->off + e->len) > VAULT_SIZE || (e->len % 16) != 0) return false;

    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info) return false;

    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    if (mbedtls_md_setup(&ctx, info, 1) != 0) { mbedtls_md_free(&ctx); return false; }

    uint8_t wh[4] = { (uint8_t)(e->w & 0xFF), (uint8_t)(e->w >> 8),
                      (uint8_t)(e->h & 0xFF), (uint8_t)(e->h >> 8) };
    uint8_t *chunk = (uint8_t *)malloc(2048);
    uint8_t   mac[32];
    bool ok = false;

    if (chunk) {
        mbedtls_md_hmac_starts(&ctx, s_key + 32, 32);
        mbedtls_md_hmac_update(&ctx, e->iv, 16);
        mbedtls_md_hmac_update(&ctx, wh, 4);

        uint32_t done = 0;
        while (done < e->len) {
            uint32_t n = e->len - done;
            if (n > 2048) n = 2048;
            if (esp_partition_read(s_part, VAULT_PART_OFF + e->off + done, chunk, n) != ESP_OK) break;
            mbedtls_md_hmac_update(&ctx, chunk, n);
            done += n;
        }
        mbedtls_md_hmac_finish(&ctx, mac);

        ok = (done == e->len) && crypto_ct_equal(mac, e->mac, 32);
        free(chunk);
    }
    mbedtls_md_free(&ctx);
    memset(mac, 0, sizeof(mac));
    return ok;
}

bool vault_unlock(const char *pw)
{
    s_unlocked = false;
    memset(s_key, 0, sizeof(s_key));

    if (!s_ready || s_hdr.magic != V_MAGIC || s_hdr.count == 0) return false;
    if (!pw || !pw[0]) return false;
    if (s_hdr.iters < 1000 || s_hdr.iters > 500000) return false;

    crypto_pbkdf2_sha256((const uint8_t *)pw, strlen(pw),
                         s_hdr.salt, 16, s_hdr.iters, s_key, sizeof(s_key));

    v_ent_t e;
    if (!read_ent(0, &e) || !verify_ent(&e)) {
        memset(s_key, 0, sizeof(s_key));
        return false;
    }
    s_unlocked = true;
    return true;
}

/* ---------------- 取图 ---------------- */

uint8_t *vault_image(int i, int *w, int *h)
{
    if (!s_unlocked) return NULL;
    v_ent_t e;
    if (!read_ent(i, &e)) return NULL;
    if (!verify_ent(&e)) {
        ESP_LOGW(TAG, "img %d mac fail", i);
        return NULL;
    }

    uint32_t need = (uint32_t)e.w * e.h * 2;
    if (need == 0 || need > e.len) return NULL;

    uint8_t *buf = (uint8_t *)heap_caps_malloc(e.len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint8_t *)malloc(e.len);
    if (!buf) return NULL;

    if (esp_partition_read(s_part, VAULT_PART_OFF + e.off, buf, e.len) != ESP_OK) {
        free(buf);
        return NULL;
    }
    if (!crypto_aes256_cbc_decrypt(s_key, e.iv, buf, e.len, buf)) {
        free(buf);
        return NULL;
    }

    if (w) *w = e.w;
    if (h) *h = e.h;
    return buf;
}

void vault_free(uint8_t *p)
{
    if (!p) return;
    free(p);
}

/* ---------------- 擦除 ---------------- */

static void wipe_task(void *arg)
{
    (void)arg;
    uint8_t *rnd = (uint8_t *)malloc(16384);

    if (!s_ready) { s_wipe_pct = 90; s_wipe_done = true; vTaskDelete(NULL); return; }

    /* 1) 整段擦成 0xFF（1 MB = 16 × 64 KB），占总进度 0~16% */
    for (int i = 0; i < 16; i++) {
        esp_partition_erase_range(s_part, VAULT_PART_OFF + (uint32_t)i * 0x10000, 0x10000);
        s_wipe_pct = (i + 1) * 16 / 16;
        vTaskDelay(1);
    }

    /* 2) 用随机数据覆盖（1 MB / 16 KB = 64 块），16~90% */
    if (rnd) {
        for (int i = 0; i < 64; i++) {
            crypto_random(rnd, 16384);
            esp_partition_write(s_part, VAULT_PART_OFF + (uint32_t)i * 16384, rnd, 16384);
            s_wipe_pct = 16 + (i + 1) * 74 / 64;
            vTaskDelay(1);
        }
        /* 别留随机数在内存里 */
        memset(rnd, 0, 16384);
        free(rnd);
    }

    s_wipe_pct = 90;
    s_wipe_done = true;
    ESP_LOGI(TAG, "wipe done");
    vTaskDelete(NULL);
}

void vault_wipe_start(void)
{
    if (s_wipe_pct >= 0) return;
    s_wipe_pct = 0;
    s_wipe_done = false;
    vault_lock();
    xTaskCreate(wipe_task, "wipe", 6144, NULL, 5, NULL);
}

int vault_wipe_pct(void)
{
    int p = s_wipe_pct;
    return p > 90 ? 90 : p;
}

bool vault_wipe_finished(void)
{
    return s_wipe_done;
}

/* ---------------- NVS 标记 / 自检 ---------------- */

bool vault_wipe_flag_get(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    nvs_get_u8(h, NVS_KEY_WIPE, &v);
    nvs_close(h);
    return v == 1;
}

void vault_wipe_flag_set(bool v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, NVS_KEY_WIPE, v ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

bool vault_check_wiped(void)
{
    if (!s_ready) return true;
    v_hdr_t h;
    if (esp_partition_read(s_part, VAULT_PART_OFF, &h, sizeof(h)) != ESP_OK) return true;
    /* 擦干净后这块是纯 0xFF，头部魔数不可能还在 */
    return h.magic != V_MAGIC || h.count == 0 || h.count > V_ENT_MAX;
}