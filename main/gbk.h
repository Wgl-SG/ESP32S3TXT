#pragma once

#include <stdint.h>
#include <stddef.h>

/* 由 tools/gen_gbk_table.py 生成，长度 23940 */
extern const uint16_t g_gbk_to_unicode[23940];

static inline int gbk_is_lead(uint8_t b)
{
    return b >= 0x81 && b <= 0xFE;
}

/* GBK 双字节 → Unicode（非法返回 0） */
uint16_t gbk_lookup(uint8_t lead, uint8_t trail);

/* 单个 Unicode → UTF-8，返回字节数（1~4） */
int utf8_encode(uint32_t cp, char *out);

/* GBK 字节流转 UTF-8，返回写入字节数；非法字节输出 '?' */
int gbk_to_utf8(const uint8_t *in, size_t n, char *out, size_t osz);