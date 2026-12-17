#pragma once

#include <stdint.h>
#include <stdbool.h>

/* 加密相册区：直接占用 factory 应用分区尾部 2 MB（分区内偏移 0x300000，绝对 0x320000）。
 * 不进 littlefs，所以擦除时可以把这块区域整段抹掉，书库不会受牵连。
 *
 * 格式 v2（小端）：
 *   0x000  头 64B：魔数 "VLT2" / u16 版本=2 / u16 张数 / u32 迭代次数 /
 *                  u8 salt[16] / u16 条目上限 / u8 rsv[34]
 *   0x040  条目表 32 × 72B：off(4) len(4) w(2) h(2) fmt(2) iv[16] mac[32] name[10]
 *   0x1000 密文，每张按 4 KB 对齐
 *
 * 一张图 = 压缩后的 JPEG（fmt=1）或裸 RGB565（fmt=0），密文长度一定是 16 的整数倍。
 * 头的 rsv[34] 用来做设备绑定：rsv[0]=1 表示绑定，rsv[1..8] 是 device_fp() 的 8 字节；
 * 旧包这里全 0（未绑定），行为与以前完全一致。
 * 密钥 = PBKDF2-HMAC-SHA256(字母密钥, salt, iters, 64B)；前 32B 做 AES-256-CBC，
 * 后 32B 做 HMAC-SHA256，验签通过才解密。固件里没有任何密码或哈希。 */

void vault_init(void);

int  vault_count(void);
const char *vault_name(int i);
bool vault_has_data(void);

/* 设备信息页用：张数 / 迭代次数 / 是否绑定设备 / 绑定到的 8 字节指纹 */
void vault_meta(int *count, int *iters, bool *bound, uint8_t fp[8]);

/* 这份相册在头部声明绑定到了另一台设备（指纹不符）→ 不解密、不销毁 */
bool vault_wrong_device(void);

/* 校验字母密钥；成功则把派生密钥缓存在 RAM 里供本轮会话使用 */
bool vault_unlock(const char *pw);
void vault_lock(void);
bool vault_unlocked(void);

/* 取第 i 张：读密文 → 验签 → AES 解密 → JPEG 解码，返回 RGB565 源图（w×h）；
 * 失败返回 NULL。用完必须 vault_free。 */
uint8_t *vault_image(int i, int *w, int *h);
void vault_free(uint8_t *p);

/* 整段擦除：先擦成 0xFF 再用随机数据覆盖一遍，范围严格等于 VAULT_SIZE。
 * 跑在独立任务里，0~90 是真实进度 */
void vault_wipe_start(void);
int  vault_wipe_pct(void);        /* -1 未开始，0~90 真实擦除，之后由 UI 走动画 */
bool vault_wipe_finished(void);

/* 擦除完成标记存 NVS，重启后开机自检用 */
bool vault_wipe_flag_get(void);
void vault_wipe_flag_set(bool v);

/* 开机自检：区域里已经没有有效头部 → 说明擦干净了 */
bool vault_check_wiped(void);
bool vault_wiped_ok(void);        /* 擦除完成后复查：头部魔数是否真的没了 */

/* 开机后（不显示任何页面）复查一遍：上次销毁没擦干净就静默接着擦完 */
void vault_wipe_resume(void);