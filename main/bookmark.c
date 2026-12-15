/* bookmark.c —— 书签持久化（NVS 一条一个键，可单独删除，掉电不丢） */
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

/* 每条一个键 b00..b31：不再用一个大会被截断的 blob，也就不会读出错乱的书名 */
static void key_of(int i, char *k, size_t n)
{
    snprintf(k, n, "b%02d", i);
}

/* 书名比较：name 存在 BM_NAME_LEN 里，超长会被截断，
 * 用整串 strcmp 比就永远不相等（长书名会重复加书签、也删不掉） */
bool bookmark_name_eq(const char *a, const char *b)
{
    if (!a || !b) return false;
    return strncmp(a, b, BM_NAME_LEN - 1) == 0;
}

/* 一次操作只开关一次 NVS：以前每条都 open/commit/close，
 * 加到 32 条就是 32 次开关 + 33 次提交，写一条书签要等几百毫秒 */
static void bm_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;

    for (int i = 0; i < s_n; i++) {
        char k[8];
        key_of(i, k, sizeof(k));
        nvs_set_blob(h, k, &s_bm[i], sizeof(bm_t));
    }
    if (s_n < BM_MAX_ITEM) {              /* 删掉多出来的那条（数量减少时） */
        char k[8];
        key_of(s_n, k, sizeof(k));
        nvs_erase_key(h, k);
    }
    nvs_commit(h);
    nvs_close(h);
}

void bookmark_init(void)
{
    memset(s_bm, 0, sizeof(s_bm));
    s_n = 0;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;

    /* 旧版用一个 "bm" 大 blob 存全部书签，读出来可能是乱码书名，直接清掉 */
    nvs_erase_key(h, "bm");
    nvs_commit(h);

    bool compact = false;
    for (int i = 0; i < BM_MAX_ITEM; i++) {
        char k[8];
        key_of(i, k, sizeof(k));
        bm_t t;
        size_t sz = sizeof(t);
        if (nvs_get_blob(h, k, &t, &sz) != ESP_OK || sz != sizeof(bm_t)) break;
        t.name[BM_NAME_LEN - 1] = '\0';
        if (t.name[0] == '\0') { compact = true; continue; }   /* 空名字的坏条目跳过 */
        if (s_n != i) compact = true;
        s_bm[s_n++] = t;
    }
    nvs_close(h);
    if (compact) bm_save();              /* 跳过过坏条目就重排一次键 */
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
        if (s_bm[i].off == off && bookmark_name_eq(s_bm[i].name, name)) return true;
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

/* 删除第 i 条（列表里的“删”按钮用），后面的往前挪 */
bool bookmark_del(int i)
{
    if (i < 0 || i >= s_n) return false;
    memmove(&s_bm[i], &s_bm[i + 1], sizeof(bm_t) * (size_t)(s_n - i - 1));
    s_n--;
    memset(&s_bm[s_n], 0, sizeof(bm_t));
    bm_save();
    ESP_LOGI(TAG, "del %d -> %d left", i, s_n);
    return true;
}

bool bookmark_remove_at(const char *name, uint32_t off)
{
    for (int i = 0; i < s_n; i++) {
        if (s_bm[i].off == off && bookmark_name_eq(s_bm[i].name, name)) return bookmark_del(i);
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