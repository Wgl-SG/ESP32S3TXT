#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#define STORAGE_ROOT "/littlefs"

/* 路径缓冲区长度：STORAGE_ROOT + '/' + 最长文件名(255) + '\0' */
#define STORAGE_PATH_MAX 320

/* 挂载 LittleFS（标签 storage）。失败返回错误，由 UI 决定是否重建。 */
esp_err_t storage_init(void);
esp_err_t storage_format(void);       /* 格式化后重新挂载 */
bool storage_ready(void);
bool storage_partition_blank(void);   /* 分区是否空白（全 0xFF），空白才格式化 */

/* 空间（字节）：总量 / 已用 / 可用 */
esp_err_t storage_free(uint64_t *total, uint64_t *used, uint64_t *free_bytes);

/* 枚举 .txt（只回调文件名与大小） */
typedef void (*storage_file_cb)(const char *name, uint32_t size, void *ud);
int storage_list_txt(storage_file_cb cb, void *ud);

bool storage_exists(const char *name);
esp_err_t storage_delete(const char *name);
void storage_path(const char *name, char *out, size_t sz);
const char *storage_basename(const char *path);