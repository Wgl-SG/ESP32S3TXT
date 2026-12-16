#pragma once

#include <stdint.h>
#include <stdbool.h>

/* 五子棋纯逻辑：不依赖 LVGL / 硬件，可在电脑上单测。
 * 坐标约定：x = 列(0..GK_N-1)，y = 行(0..GK_N-1)，棋盘 b[y*GK_N+x] */

#define GK_N      15
#define GK_EMPTY  0
#define GK_HUMAN  1      /* 黑，玩家先手 */
#define GK_AI     2      /* 白 */

void gk_reset(uint8_t *b);

/* (x,y) 刚落下一子后，该子所在横竖斜是否已五连（含长连） */
bool gk_win_at(const uint8_t *b, int x, int y);

/* 棋盘是否已满（平局） */
bool gk_full(const uint8_t *b);

/* 为白方挑一个点；没有可下点返回 false */
bool gk_ai_best(const uint8_t *b, int *px, int *py);

/* 打分函数（单测用）：在 (x,y) 放 who 的子，五个一组的窗口得分之和 */
int  gk_eval(const uint8_t *b, int x, int y, int who);