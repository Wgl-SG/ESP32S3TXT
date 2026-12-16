#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* 固件侧密码学：只用 mbedTLS 的基础件
 *   - PBKDF2-HMAC-SHA256 派生 64 字节（前 32 AES 密钥 / 后 32 MAC 密钥）
 *   - AES-256-CBC 解密
 *   - HMAC-SHA256 验签
 * 固件里不存任何密钥常量：密钥只由用户输入的字母串 + 分区里公开的 salt 派生。 */

void crypto_random(uint8_t *buf, size_t n);

void crypto_pbkdf2_sha256(const uint8_t *pw, size_t pwlen,
                          const uint8_t *salt, size_t saltlen,
                          uint32_t iters, uint8_t *out, size_t outlen);

void crypto_hmac_sha256(const uint8_t *key, size_t keylen,
                        const uint8_t *data, size_t len, uint8_t out[32]);

/* len 必须是 16 的倍数；in/out 可以指向同一块内存 */
bool crypto_aes256_cbc_decrypt(const uint8_t key[32], const uint8_t iv[16],
                               const uint8_t *in, size_t len, uint8_t *out);

/* 常数时间比较，避免验签被时间侧信道 */
bool crypto_ct_equal(const uint8_t *a, const uint8_t *b, size_t n);