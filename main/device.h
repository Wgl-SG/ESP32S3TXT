#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* 设备身份：只读、不可伪造地取两样东西
 *   1) 芯片出厂 MAC（eFuse BLK1，厂商烧死，改不了）
 *   2) SPI flash 的 64 位唯一 ID（0x4B 命令读出，同型号不同片也不一样）
 * 两者哈希出 8 字节「设备指纹」，用来判断一份 vault.bin 是不是本机打的包。
 * 注意：这是「可读身份」，不是「不可提取的密钥」——拿到整机的人能读出指纹，
 * 它的作用是让拷走的 vault.bin 在别的机器上直接失效，而不是让爆破变慢。 */

/* 8 字节设备指纹（SHA256 前缀） */
void device_fp(uint8_t out[8]);

/* 原样返回 MAC(6) 与 flash 唯一 ID(8)，取不到时返回 false */
bool device_ids(uint8_t mac[6], uint8_t flash_id[8]);

/* flash 容量（MB），取不到返回 0 */
int device_flash_mb(void);

/* 多行文本：芯片 / 核数 / 主频 / Flash / MAC / 唯一 ID / 指纹 */
void device_info_text(char *buf, size_t n);