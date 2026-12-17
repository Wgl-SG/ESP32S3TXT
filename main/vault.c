#include "vault.h"
#include "crypto.h"
#include "config.h"
#include "device.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "mbedtls/md.h"
#include "jpeg_decoder.h"

static const char *TAG = "vault";

#define V_MAGIC     0x32544C56u        /* "VLT2" */
#define V_VER       2
#define V_HDR_SZ    64
#define V_ENT_SZ    72
#define V_PAYLOAD   0x1000u
#define NVS_NS      "lctxt"
#define NVS_KEY_WIPE "wipe"

#define FMT_RAW     0                  /* 裸 RGB565 小端 */
#define FMT_JPEG    1                  /* 压缩过的 JPEG */

/* 头里 rsv[34] 的用途（不升版本号，旧包 rsv 全 0 = 未绑定，行为完全不变）：
 *   rsv[0]      绑定标志：0 未绑定 / 1 绑定到某台设备
 *   rsv[1..8]   设备指纹 8 字节（device_fp） */
#define V_BIND_FLAG_SLOT 0
#define V_BIND_FP_SLOT   1
#define V_BIND_FP_LEN    8
#define V_ITERS_MIN      1000u
#define V_ITERS_MAX      1000000u      /* 打包器默认 600000；上限只影响解锁耗时 */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t ver;
    uint16_t count;
    uint32_t iters;
    uint8_t  salt[16];
    uint16_t ent_max;
    uint8_t  rsv[34];
} v_hdr_t;

typedef struct __attribute__((packed)) {
    uint32_t off;
    uint32_t len;
    uint16_t w;
    uint16_t h;
    uint16_t fmt;
    uint8_t  iv[16];
    uint8_t  mac[32];
    char     name[10];
} v_ent_t;

static const esp_partition_t *s_part;
static bool     s_ready;
static v_hdr_t  s_hdr;
static uint8_t  s_key[64];
static bool     s_unlocked;
static bool     s_wrong_dev;       /* 头部声明绑定到另一台设备 */

static volatile int  s_wipe_pct = -1;
static volatile bool s_wipe_done;
static volatile bool s_wipe_busy;      /* 擦除任务在跑：用它判断重入，不用 pct（pct 会停留在 90）*/

/* 覆盖用缓冲：必须落在内部 RAM。
 * 本机 sdkconfig 是 CONFIG_SPIRAM_MODE_OCT=y —— 八线 PSRAM 与 flash 共用 cache，
 * esp_partition_write 是在“关掉 cache”的临界区里逐块从源缓冲取数据的；源缓冲一旦在
 * PSRAM 上，这一读就是 LoadStoreError → panic → 重启。
 * 原来用 heap_caps_malloc(..., MALLOC_CAP_8BIT) 取缓冲，开了 CONFIG_SPIRAM_USE_MALLOC
 * 之后完全可能分到 PSRAM，于是擦除走到随机覆盖（16%）就崩，且 NVS 里的 wipe 标记已经
 * 落了盘 → 每次开机都重跑、每次都崩，表现就是“输错两次密码后黑屏，插电也没反应”。
 * 改成 .bss 里的静态数组，链接进 DRAM，彻底不经过堆分配。 */
static uint8_t s_fill[16384] __attribute__((aligned(4)));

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
    if (s_part->size < (uint32_t)(VAULT_PART_OFF + VAULT_SIZE)) {
        ESP_LOGW(TAG, "factory too small: %u < %u", (unsigned)s_part->size,
                 (unsigned)(VAULT_PART_OFF + VAULT_SIZE));
        s_part = NULL;
        return;
    }
    s_ready = true;

    if (esp_partition_read(s_part, VAULT_PART_OFF, &s_hdr, sizeof(s_hdr)) != ESP_OK) {
        memset(&s_hdr, 0, sizeof(s_hdr));
        return;
    }
    if (s_hdr.magic != V_MAGIC || s_hdr.ver != V_VER ||
        s_hdr.count > VAULT_MAX_IMG || s_hdr.ent_max > VAULT_MAX_IMG) {
        ESP_LOGI(TAG, "no vault payload");
        memset(&s_hdr, 0, sizeof(s_hdr));
        return;
    }
    s_wrong_dev = false;
    if (s_hdr.rsv[V_BIND_FLAG_SLOT] == 1) {
        uint8_t me[8];
        device_fp(me);
        if (memcmp(me, &s_hdr.rsv[V_BIND_FP_SLOT], V_BIND_FP_LEN) != 0) {
            s_wrong_dev = true;
            ESP_LOGW(TAG, "vault is bound to another device");
        }
    }
    ESP_LOGI(TAG, "vault: %u image(s), iters=%u%s", (unsigned)s_hdr.count, (unsigned)s_hdr.iters,
             s_wrong_dev ? " [other device]" : "");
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

/* 供「设备信息」页显示：张数 / 迭代次数 / 是否绑定 / 绑定到哪台（8 字节指纹） */
void vault_meta(int *count, int *iters, bool *bound, uint8_t fp[8])
{
    if (count) *count = vault_count();
    if (iters) *iters = (s_hdr.magic == V_MAGIC) ? (int)s_hdr.iters : 0;
    if (bound) *bound = (s_hdr.magic == V_MAGIC) && s_hdr.rsv[V_BIND_FLAG_SLOT] == 1;
    if (fp) {
        if (s_hdr.magic == V_MAGIC) memcpy(fp, &s_hdr.rsv[V_BIND_FP_SLOT], V_BIND_FP_LEN);
        else memset(fp, 0, V_BIND_FP_LEN);
    }
}

bool vault_wrong_device(void)
{
    return s_wrong_dev;
}

const char *vault_name(int i)
{
    static char buf[11];
    v_ent_t e;
    if (!read_ent(i, &e)) return "";
    memcpy(buf, e.name, 10);
    buf[10] = '\0';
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

/* 流式验签：mac = HMAC(mac_key, iv || w || h || fmt || ct)，不把整张图读进内存两遍 */
static bool verify_ent(const v_ent_t *e)
{
    if (e->len == 0 || e->len > VAULT_SIZE || e->off < V_PAYLOAD ||
        (e->off + e->len) > VAULT_SIZE || (e->len % 16) != 0) return false;
    if (e->fmt != FMT_RAW && e->fmt != FMT_JPEG) return false;

    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info) return false;

    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    if (mbedtls_md_setup(&ctx, info, 1) != 0) { mbedtls_md_free(&ctx); return false; }

    uint8_t whf[6] = { (uint8_t)(e->w & 0xFF), (uint8_t)(e->w >> 8),
                       (uint8_t)(e->h & 0xFF), (uint8_t)(e->h >> 8),
                       (uint8_t)(e->fmt & 0xFF), (uint8_t)(e->fmt >> 8) };
    uint8_t *chunk = (uint8_t *)malloc(2048);
    uint8_t   mac[32];
    bool ok = false;

    if (chunk) {
        mbedtls_md_hmac_starts(&ctx, s_key + 32, 32);
        mbedtls_md_hmac_update(&ctx, e->iv, 16);
        mbedtls_md_hmac_update(&ctx, whf, 6);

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
    if (s_wrong_dev) return false;                 /* 别的机器的相册：连试都不用试 */
    if (!pw || !pw[0]) return false;
    if (s_hdr.iters < V_ITERS_MIN || s_hdr.iters > V_ITERS_MAX) return false;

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

/* ---------------- JPEG → RGB565 ---------------- */

/* 输出小端 RGB565，和 LVGL 的 16bpp 内存布局一致（swap_color_bytes = 0）。
 * 走 JD_FORMAT=RGB888 的转换分支，字节序由 esp_jpeg 明确换算，不依赖 tjpgd 内部顺序。 */
static uint8_t *jpeg_to_rgb565(const uint8_t *jpg, uint32_t len, int *ow, int *oh)
{
    esp_jpeg_image_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.indata = (uint8_t *)jpg;
    cfg.indata_size = len;
    cfg.out_format = JPEG_IMAGE_FORMAT_RGB565;
    cfg.out_scale = JPEG_IMAGE_SCALE_0;
    cfg.flags.swap_color_bytes = 0;

    esp_jpeg_image_output_t info;
    memset(&info, 0, sizeof(info));
    if (esp_jpeg_get_image_info(&cfg, &info) != ESP_OK) {
        ESP_LOGW(TAG, "jpeg info fail");
        return NULL;
    }
    if (info.width == 0 || info.height == 0 ||
        info.width > VAULT_SRC_MAX_W || info.height > VAULT_SRC_MAX_H) {
        ESP_LOGW(TAG, "jpeg size %ux%u rejected", info.width, info.height);
        return NULL;
    }

    size_t need = (size_t)info.width * info.height * 2;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint8_t *)malloc(need);
    if (!buf) return NULL;

    cfg.outbuf = buf;
    cfg.outbuf_size = need;

    esp_jpeg_image_output_t out;
    memset(&out, 0, sizeof(out));
    if (esp_jpeg_decode(&cfg, &out) != ESP_OK) {
        ESP_LOGW(TAG, "jpeg decode fail");
        free(buf);
        return NULL;
    }
    if (out.width != info.width || out.height != info.height) {
        free(buf);
        return NULL;
    }

    if (ow) *ow = out.width;
    if (oh) *oh = out.height;
    return buf;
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

    if (e.fmt == FMT_RAW) {
        uint32_t need = (uint32_t)e.w * e.h * 2;
        if (need == 0 || need > e.len) { free(buf); return NULL; }
        if (w) *w = e.w;
        if (h) *h = e.h;
        return buf;
    }

    /* JPEG：解密后的这块就是原始 jpg 字节，用它解码，再释放密文缓冲 */
    int jw = 0, jh = 0;
    uint8_t *rgb = jpeg_to_rgb565(buf, e.len, &jw, &jh);
    free(buf);
    if (!rgb) return NULL;
    if (w) *w = jw;
    if (h) *h = jh;
    return rgb;
}

void vault_free(uint8_t *p)
{
    if (!p) return;
    free(p);
}

/* ---------------- 擦除 ---------------- */

/* 自动续擦的尝试次数：开机后台续擦最多跑 2 次。
 * 这条是为了“永不变砖”——万一续擦本身在某种机器上还是崩，标记 wipe=1 会永远留着、
 * 每次开机都重跑、每次都重启，用户看到的就是彻底黑屏。有计数兜底，最多黑两次，
 * 之后开机不再自动擦（相册保持已销毁状态），手动进相册仍可触发销毁。 */
#define NVS_KEY_WTRY "wtry"
static int wipe_attempts_get(void)
{
    nvs_handle_t h;
    int8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;
    nvs_get_i8(h, NVS_KEY_WTRY, &v);
    nvs_close(h);
    return v < 0 ? 0 : v;
}
static void wipe_attempts_set(int n)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i8(h, NVS_KEY_WTRY, (int8_t)(n < 0 ? 0 : (n > 100 ? 100 : n)));
    nvs_commit(h);
    nvs_close(h);
}

/* 只擦 VAULT_SIZE 这一段：0x320000 ~ 0x520000，碰不到 littlefs（0x520000 起）和 NVS（0x9000） */
static void wipe_do(void)
{
    const int erase_chunks = VAULT_SIZE / 0x10000;             /* 2 MB → 32 块 */
    const int bsz = (int)sizeof(s_fill);                       /* 16 KB，内部 RAM 静态缓冲 */
    const int fill_chunks = VAULT_SIZE / bsz;                  /* 128 块 */
    int errs = 0;

    if (!s_ready) {
        s_wipe_pct = 90;
        s_wipe_done = true;
        return;
    }

    /* 1) 整段擦成 0xFF，占 0~16% */
    for (int i = 0; i < erase_chunks; i++) {
        esp_err_t err = esp_partition_erase_range(s_part,
                                                  VAULT_PART_OFF + (uint32_t)i * 0x10000,
                                                  0x10000);
        if (err != ESP_OK) { errs++; ESP_LOGW(TAG, "erase %d err %d", i, err); }
        s_wipe_pct = (i + 1) * 16 / erase_chunks;
        vTaskDelay(2);                       /* 让出 flash 总线给 LVGL 刷屏 */
    }
    /* 头部先没了，之后就算掉电也读不出条目表 */
    memset(&s_hdr, 0, sizeof(s_hdr));

    /* 2) 随机数据覆盖，16~90% */
    for (int i = 0; i < fill_chunks; i++) {
        crypto_random(s_fill, (size_t)bsz);
        esp_err_t err = esp_partition_write(s_part, VAULT_PART_OFF + (uint32_t)i * (uint32_t)bsz,
                                            s_fill, (size_t)bsz);
        if (err != ESP_OK) { errs++; ESP_LOGW(TAG, "fill %d err %d", i, err); }
        s_wipe_pct = 16 + (i + 1) * 74 / fill_chunks;
        vTaskDelay(1);
    }
    memset(s_fill, 0, sizeof(s_fill));

    if (errs) ESP_LOGW(TAG, "wipe finished with %d error(s)", errs);
    s_wipe_pct = 90;
    s_wipe_done = true;
    ESP_LOGI(TAG, "wipe done");
}

static void wipe_task(void *arg)
{
    (void)arg;
    wipe_do();
    s_wipe_busy = false;
    vTaskDelete(NULL);
}

void vault_wipe_start(void)
{
    /* 重入只看 busy：以前用 s_wipe_pct >= 0 判断，只要本机这次开机跑过后台续擦
     * （pct 会停在 90 不再归位），之后手动销毁就会被这行直接挡掉 —— 界面照样跑到
     * 100% 并重启，但一个字节都没擦，用户看到的就是“擦除没成功”。 */
    if (s_wipe_busy) return;
    s_wipe_busy = true;
    s_wipe_pct = 0;
    s_wipe_done = false;
    /* 标记必须在动手之前就落盘：擦除要 15~25 秒，中途掉电/复位是最常见的中断方式。
     * 以前只在跑到 100% 才写这个标记，等于“断电不续擦”，开机自检永远是空的；
     * 现在改成动手前写，哪怕擦到一半复位，下次开机 resume_task 也会静默擦完。 */
    vault_wipe_flag_set(true);
    wipe_attempts_set(0);                 /* 手动销毁：重新计数 */
    vault_lock();
    /* 优先级 2 < LVGL 的 4：擦除永远让位给刷屏，界面才不会“假死” */
    xTaskCreate(wipe_task, "wipe", 8192, NULL, 2, NULL);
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

bool vault_wiped_ok(void)
{
    return vault_check_wiped();
}

bool vault_check_wiped(void)
{
    if (!s_ready) return true;
    v_hdr_t h;
    if (esp_partition_read(s_part, VAULT_PART_OFF, &h, sizeof(h)) != ESP_OK) return true;
    /* 擦干净后这块是随机数据/0xFF，魔数不可能还在 */
    return h.magic != V_MAGIC || h.count == 0 || h.count > VAULT_MAX_IMG;
}

/* 开机后台复查：上次销毁要是被中途重启打断、没擦干净，就静默接着擦完。
 * 不弹页面、不占开机时间（低优先级任务，LOGO 和密码页照常进）。 */
static void resume_task(void *arg)
{
    (void)arg;
    /* 先让 LOGO 页刷完、背光点亮：擦除会长时间占用 flash，不能抢开机渲染，
     * 否则用户看到的就是“插电就黑屏”，分不清是在擦还是死机 */
    vTaskDelay(pdMS_TO_TICKS(1500));

    if (vault_check_wiped()) {          /* 已经干净：清标记收工 */
        vault_wipe_flag_set(false);
        wipe_attempts_set(0);
        vTaskDelete(NULL);
        return;
    }
    if (s_wipe_busy) {                  /* 前台正在擦，后台不要插手 */
        vTaskDelete(NULL);
        return;
    }
    int n = wipe_attempts_get();
    if (n >= 2) {                        /* 兜底：不再自动重试，保证能正常开机 */
        ESP_LOGE(TAG, "auto-resume stops after %d attempt(s); manual wipe still works", n);
        vTaskDelete(NULL);
        return;
    }
    wipe_attempts_set(n + 1);
    ESP_LOGW(TAG, "vault not fully wiped, resume in background (attempt %d)", n + 1);
    s_wipe_busy = true;
    s_wipe_pct = 0;
    s_wipe_done = false;
    wipe_do();                          /* 整段重新擦 + 随机覆盖 */
    if (vault_check_wiped()) {
        vault_wipe_flag_set(false);
        wipe_attempts_set(0);
    }
    s_wipe_busy = false;                /* 只释放 busy：pct/done 留给可能正在看进度的界面 */
    vTaskDelete(NULL);
}

void vault_wipe_resume(void)
{
    xTaskCreate(resume_task, "wipe_resume", 8192, NULL, 2, NULL);
}