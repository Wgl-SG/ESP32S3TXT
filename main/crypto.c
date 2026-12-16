#include "crypto.h"

#include <string.h>
#include <stdlib.h>
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "mbedtls/aes.h"
#include "mbedtls/md.h"

void crypto_random(uint8_t *buf, size_t n)
{
    if (!buf || !n) return;
    esp_fill_random(buf, n);
}

void crypto_hmac_sha256(const uint8_t *key, size_t keylen,
                        const uint8_t *data, size_t len, uint8_t out[32])
{
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info) { memset(out, 0, 32); return; }
    mbedtls_md_hmac(info, key, keylen, data, len, out);
}

/* PBKDF2-HMAC-SHA256（RFC 2898），只做一种 PRF，够用且省 flash */
void crypto_pbkdf2_sha256(const uint8_t *pw, size_t pwlen,
                          const uint8_t *salt, size_t saltlen,
                          uint32_t iters, uint8_t *out, size_t outlen)
{
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info || !outlen) return;
    if (iters == 0) iters = 1;
    if (saltlen > 96) saltlen = 96;

    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    if (mbedtls_md_setup(&ctx, info, 1) != 0) {
        mbedtls_md_free(&ctx);
        memset(out, 0, outlen);
        return;
    }

    uint8_t sbuf[100];
    uint8_t u[32], t[32];
    uint32_t blk = 1;

    while (outlen) {
        size_t take = outlen < 32 ? outlen : 32;

        memcpy(sbuf, salt, saltlen);
        sbuf[saltlen + 0] = (uint8_t)(blk >> 24);
        sbuf[saltlen + 1] = (uint8_t)(blk >> 16);
        sbuf[saltlen + 2] = (uint8_t)(blk >> 8);
        sbuf[saltlen + 3] = (uint8_t)(blk);

        mbedtls_md_hmac_starts(&ctx, pw, pwlen);
        mbedtls_md_hmac_update(&ctx, sbuf, saltlen + 4);
        mbedtls_md_hmac_finish(&ctx, u);

        memcpy(t, u, 32);
        for (uint32_t j = 1; j < iters; j++) {
            mbedtls_md_hmac_starts(&ctx, pw, pwlen);
            mbedtls_md_hmac_update(&ctx, u, 32);
            mbedtls_md_hmac_finish(&ctx, u);
            for (int k = 0; k < 32; k++) t[k] ^= u[k];
        }

        memcpy(out, t, take);
        out += take;
        outlen -= take;
        blk++;
    }

    memset(u, 0, sizeof(u));
    memset(t, 0, sizeof(t));
    mbedtls_md_free(&ctx);
}

/* 分块解密：AES 走的是 ESP32-S3 的硬件加速（IDF 把 mbedtls_aes_* 映射到 esp_aes_*），
 * 它的 DMA 对 PSRAM 要走 bounce buffer，而且要求原地读写时地址对齐。
 * 这里干脆用两块内部 RAM 的中转区按块解密，IV 由驱动自己往后滚，既稳又不吃大内存。 */
bool crypto_aes256_cbc_decrypt(const uint8_t key[32], const uint8_t iv[16],
                               const uint8_t *in, size_t len, uint8_t *out)
{
    if (!key || !iv || !in || !out) return false;
    if (len == 0 || (len % 16) != 0) return false;

    const size_t CH = 8192;
    uint8_t *bi = (uint8_t *)heap_caps_malloc(CH, MALLOC_CAP_DMA);
    uint8_t *bo = (uint8_t *)heap_caps_malloc(CH, MALLOC_CAP_DMA);
    if (!bi || !bo) {
        free(bi);
        free(bo);
        return false;
    }

    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);

    bool ok = (mbedtls_aes_setkey_dec(&ctx, key, 256) == 0);
    uint8_t ivc[16];
    memcpy(ivc, iv, 16);

    for (size_t off = 0; ok && off < len; off += CH) {
        size_t n = len - off;
        if (n > CH) n = CH;
        memcpy(bi, in + off, n);
        if (mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_DECRYPT, n, ivc, bi, bo) != 0) {
            ok = false;
            break;
        }
        memcpy(out + off, bo, n);
    }

    memset(ivc, 0, sizeof(ivc));
    mbedtls_aes_free(&ctx);
    memset(bi, 0, CH);
    memset(bo, 0, CH);
    free(bi);
    free(bo);
    return ok;
}

bool crypto_ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}