#pragma once

/* 画布小工具：给五子棋和飞机大战共用。
 * 注意：本工程 LV_COLOR_16_SWAP=y，图像/画布缓冲要求**高字节在前**，
 * 所以这里统一在写入时做字节交换，颜色值按普通 RGB565 传即可。 */

#include <stdint.h>

static inline void cv_put(uint16_t *buf, int w, int h, int x, int y, uint16_t c)
{
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    buf[y * w + x] = (uint16_t)((c >> 8) | (c << 8));
}

static inline void cv_fill(uint16_t *buf, int w, int h, uint16_t c)
{
    for (int i = 0; i < w * h; i++) buf[i] = (uint16_t)((c >> 8) | (c << 8));
}

static inline void cv_rect(uint16_t *buf, int w, int h, int x, int y, int rw, int rh, uint16_t c)
{
    for (int j = 0; j < rh; j++) {
        for (int i = 0; i < rw; i++) cv_put(buf, w, h, x + i, y + j, c);
    }
}

static inline void cv_hline(uint16_t *buf, int w, int h, int x0, int x1, int y, uint16_t c)
{
    if (x0 > x1) { int t = x0; x0 = x1; x1 = t; }
    for (int x = x0; x <= x1; x++) cv_put(buf, w, h, x, y, c);
}

static inline void cv_vline(uint16_t *buf, int w, int h, int x, int y0, int y1, uint16_t c)
{
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    for (int y = y0; y <= y1; y++) cv_put(buf, w, h, x, y, c);
}

static inline void cv_circle(uint16_t *buf, int w, int h, int cx, int cy, int r, uint16_t c)
{
    for (int dy = -r; dy <= r; dy++) {
        int dx = 0;
        /* 半径太小时不用开方，够用就行 */
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r) dx++;
        for (int x = cx - dx; x <= cx + dx; x++) cv_put(buf, w, h, x, cy + dy, c);
    }
}