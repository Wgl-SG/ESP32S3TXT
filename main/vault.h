#pragma once

#include <stdint.h>
#include <stdbool.h>

/* 加密相册区：直接占用 factory 应用分区尾部 1 MB（app 镜像 1.97 MB，尾部从 3 MB 起）。
 * 不进 littlefs，所以擦除时可以把这块区域整段抹掉，书库不会受牵连。
 * 格式（小端）：
 *   0x000  魔数 "VLT1" / u16 版本 / u16 张数 / u32 迭代次数 / salt[16]
 *   0x040  条目表 8 × 72B：off,len,w,h,iv[16],mac[32],name[12]
 *   0x1000 密文，每张按 4 KB 对齐
 * 密钥 = PBKDF2(字母密钥, salt, iters, 64B)；前 32B AES-256-CBC，后 32B HMAC-SHA256。
 * 固件里没有任何密码或哈希，解不开就是解不开。 */

void vault_init(void);

int  vault_count(void);
const char *vault_name(int i);
bool vault_has_data(void);

/* 校验字母密钥；成功则把派生密钥缓存在 RAM 里供本轮会话使用 */
bool vault_unlock(const char *pw);
void vault_lock(void);
bool vault_unlocked(void);

/* 解密第 i 张到 PSRAM（RGB565 小端），失败返回 NULL；用完调 vault_free */
uint8_t *vault_image(int i, int *w, int *h);
void vault_free(uint8_t *p);

/* 整段擦除：先擦成 0xFF 再用随机数据覆盖一遍。跑在独立任务里，0~90 是真实进度 */
void vault_wipe_start(void);
int  vault_wipe_pct(void);        /* -1 未开始，0~90 真实擦除，之后由 UI 走动画 */
bool vault_wipe_finished(void);

/* 擦除完成标记存 NVS，重启后开机自检用 */
bool vault_wipe_flag_get(void);
void vault_wipe_flag_set(bool v);

/* 开机自检：区域里已经没有有效头部 → 说明擦干净了 */
bool vault_check_wiped(void);