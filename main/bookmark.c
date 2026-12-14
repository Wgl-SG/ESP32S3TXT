/* bookmark.c —— 书签持久化（NVS 单 blob，掉电不丢） */
#include "bookmark.h"
#include <stdio.h>
#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"

static const char *TAG = "bm";
#define NVS_NS  "lctxt"

typedef struct {
    char     name[BM_NAME_LEN];
    uint32_t off;
    uint16_t pct;
    uint16_t rsv;
} bm_t;

static bm_t s_bm[BM_MAX_ITEM];
static int  s_n;

static void bm_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "bm", s_bm, (size_t)s_n * sizeof(bm_t));
    nvs_commit(h);
    nvs_close(h);
}

void bookmark_init(void)
{
    memset(s_bm, 0, sizeof(s_bm));
    s_n = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t sz = sizeof(s_bm);
    if (nvs_get_blob(h, "bm", s_bm, &sz) == ESP_OK) {
        s_n = (int)(sz / sizeof(bm_t));
        if (s_n > BM_MAX_ITEM) s_n = BM_MAX_ITEM;
    }
    nvs_close(h);
    ESP_LOGI(TAG, "load %d bookmarks", s_n);
}

int bookmark_count(void) { return s_n; }

bool bookmark_get(int i, char *name, size_t nsz, uint32_t *off, uint16_t *pct)
{
    if (i < 0 || i >= s_n) return false;
    if (name && nsz) snprintf(name, nsz, "%s", s_bm[i].name);
    if (off) *off = s_bm[i].off;
    if (pct) *pct = s_bm[i].pct;
    return true;
}

bool bookmark_exists(const char *name, uint32_t off)
{
    for (int i = 0; i < s_n; i++) {
        if (s_bm[i].off == off && strcmp(s_bm[i].name, name) == 0) return true;
    }
    return false;
}

bool bookmark_add(const char *name, uint32_t off, uint16_t pct)
{
    if (bookmark_exists(name, off)) return false;
    if (s_n >= BM_MAX_ITEM) {                    /* 丢最旧 */
        memmove(&s_bm[0], &s_bm[1], sizeof(bm_t) * (BM_MAX_ITEM - 1));
        s_n = BM_MAX_ITEM - 1;
    }
    bm_t *b = &s_bm[s_n++];
    memset(b, 0, sizeof(*b));
    snprintf(b->name, sizeof(b->name), "%s", name);
    b->off = off;
    b->pct = pct;
    bm_save();
    return true;
}

bool bookmark_remove_at(const char *name, uint32_t off)
{
    for (int i = 0; i < s_n; i++) {
        if (s_bm[i].off == off && strcmp(s_bm[i].name, name) == 0) {
            memmove(&s_bm[i], &s_bm[i + 1], sizeof(bm_t) * (s_n - i - 1));
            s_n--;
            bm_save();
            return true;
        }
    }
    return false;
}

/* ---------------- 阅读进度（每本书记最后位置，不可见、无 UI） ---------------- */
static uint32_t key_hash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

bool progress_save(const char *name, uint32_t off)
{
    if (!name || !*name) return false;
    char key[16];
    snprintf(key, sizeof(key), "p%08x", (unsigned)key_hash(name));
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_set_u32(h, key, off);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

bool progress_load(const char *name, uint32_t *off)
{
    if (!name || !*name || !off) return false;
    char key[16];
    snprintf(key, sizeof(key), "p%08x", (unsigned)key_hash(name));
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    uint32_t v = 0;
    esp_err_t e = nvs_get_u32(h, key, &v);
    nvs_close(h);
    if (e != ESP_OK) return false;
    *off = v;
    return true;
}
