#pragma once

#include <stdint.h>
#include <stdbool.h>

/* 2048 的纯逻辑：不依赖 LVGL，可以在电脑上单测 */

#define G_SIZE  4
#define G_CELLS (G_SIZE * G_SIZE)

/* 方向 */
#define G_UP    0
#define G_DOWN  1
#define G_LEFT  2
#define G_RIGHT 3

void g2048_reset(uint32_t *b, uint32_t *seed);
int  g2048_spawn_one(uint32_t *b, uint32_t *seed);        /* 随机空位落 2/4，落不下返回 0 */
bool g2048_move(uint32_t *b, int dir, uint32_t *gain);   /* 有格子变化才返回 true */
bool g2048_can_move(const uint32_t *b);
bool g2048_won(const uint32_t *b);