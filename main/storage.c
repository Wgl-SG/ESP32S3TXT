#include "storage.h"
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <strings.h>
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_partition.h"

static const char *TAG = "storage";
static bool s_ready = false;

static esp_err_t do_mount(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = STORAGE_ROOT,
        .partition_label = "storage",
        .format_if_mount_failed = false,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    s_ready = (err == ESP_OK);
    if (err == ESP_OK) {
        size_t total = 0, used = 0;
        esp_littlefs_info("storage", &total, &used);
        ESP_LOGI(TAG, "mounted, total=%u used=%u", (unsigned)total, (unsigned)used);
    } else {
        ESP_LOGE(TAG, "mount failed: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t storage_init(void)
{
    return do_mount();
}

esp_err_t storage_format(void)
{
    if (s_ready) {
        esp_vfs_littlefs_unregister("storage");
        s_ready = false;
    }
    esp_err_t err = esp_littlefs_format("storage");
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "format failed: %s", esp_err_to_name(err));
        return err;
    }
    return do_mount();
}

bool storage_ready(void)
{
    return s_ready;
}

esp_err_t storage_free(uint64_t *total, uint64_t *used, uint64_t *free_bytes)
{
    size_t t = 0, u = 0;
    esp_err_t err = esp_littlefs_info("storage", &t, &u);
    if (err != ESP_OK) {
        return err;
    }
    if (total) {
        *total = t;
    }
    if (used) {
        *used = u;
    }
    if (free_bytes) {
        *free_bytes = (t > u) ? (t - u) : 0;
    }
    return ESP_OK;
}

int storage_list_txt(storage_file_cb cb, void *ud)
{
    if (!s_ready) {
        return 0;
    }
    DIR *d = opendir(STORAGE_ROOT);
    if (!d) {
        return 0;
    }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t len = strlen(e->d_name);
        if (len < 5 || strcasecmp(e->d_name + len - 4, ".txt") != 0) {
            continue;
        }
        char path[STORAGE_PATH_MAX];
        snprintf(path, sizeof(path), STORAGE_ROOT "/%s", e->d_name);
        struct stat st;
        uint32_t size = (stat(path, &st) == 0) ? (uint32_t)st.st_size : 0;
        if (cb) {
            cb(e->d_name, size, ud);
        }
        n++;
    }
    closedir(d);
    return n;
}

bool storage_exists(const char *name)
{
    char path[STORAGE_PATH_MAX];
    storage_path(name, path, sizeof(path));
    struct stat st;
    return stat(path, &st) == 0;
}

esp_err_t storage_delete(const char *name)
{
    char path[STORAGE_PATH_MAX];
    storage_path(name, path, sizeof(path));
    int rc = remove(path);
    return rc == 0 ? ESP_OK : ESP_FAIL;
}

void storage_path(const char *name, char *out, size_t sz)
{
    snprintf(out, sz, STORAGE_ROOT "/%s", name);
}

const char *storage_basename(const char *path)
{
    const char *p = strrchr(path, '/');
    return p ? p + 1 : path;
}

/* 分区是否还是空白（全 0xFF）。空白才允许格式化，避免误抹已有书库 */
bool storage_partition_blank(void)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_ANY, "storage");
    if (!p) return false;

    uint8_t buf[64];
    const size_t offs[] = {0, 0x1000, 0x2000};
    for (size_t k = 0; k < sizeof(offs) / sizeof(offs[0]); k++) {
        if (offs[k] + sizeof(buf) > p->size) break;
        if (esp_partition_read(p, offs[k], buf, sizeof(buf)) != ESP_OK) return false;
        for (size_t i = 0; i < sizeof(buf); i++) {
            if (buf[i] != 0xFF) return false;
        }
    }
    return true;
}
