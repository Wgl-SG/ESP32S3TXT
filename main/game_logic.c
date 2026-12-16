#include "game_logic.h"
#include <stddef.h>
#include <string.h>

/* 自己一个 xorshift32，种子里程碑可注入，方便主机单测跑出可复现的盘面 */
static uint32_t rnd_next(uint32_t *s)
{
    uint32_t x = *s ? *s : 0x2545F491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static int spawn(uint32_t *b, uint32_t *seed)
{
    int empty[G_CELLS];
    int n = 0;
    for (int i = 0; i < G_CELLS; i++)
        if (b[i] == 0) empty[n++] = i;
    if (!n) return 0;

    int idx = empty[rnd_next(seed) % (uint32_t)n];
    /* 10% 出 4 */
    b[idx] = ((rnd_next(seed) % 10u) == 0u) ? 4u : 2u;
    return 1;
}

int g2048_spawn_one(uint32_t *b, uint32_t *seed)
{
    return spawn(b, seed);
}

void g2048_reset(uint32_t *b, uint32_t *seed)
{
    memset(b, 0, sizeof(uint32_t) * G_CELLS);
    if (seed && *seed == 0) *seed = 0x9E3779B9u;
    spawn(b, seed);
    spawn(b, seed);
}

static void idx_of(int dir, int line, int k, int *r, int *c)
{
    switch (dir) {
    case G_UP:    *r = k;     *c = line;  break;
    case G_DOWN:  *r = 3 - k; *c = line;  break;
    case G_LEFT:  *r = line;  *c = k;     break;
    default:      *r = line;  *c = 3 - k; break;
    }
}

bool g2048_move(uint32_t *b, int dir, uint32_t *gain)
{
    bool moved = false;
    uint32_t add = 0;

    for (int line = 0; line < 4; line++) {
        uint32_t v[4];
        int n = 0;

        for (int k = 0; k < 4; k++) {
            int r, c;
            idx_of(dir, line, k, &r, &c);
            uint32_t x = b[r * 4 + c];
            if (x) v[n++] = x;
        }
        if (n == 0) continue;

        /* 合并：相邻相同且本格没被合并过就翻倍 */
        uint32_t out[4];
        int m = 0;
        for (int i = 0; i < n; i++) {
            if (i + 1 < n && v[i] == v[i + 1]) {
                uint32_t nv = v[i] * 2u;
                out[m++] = nv;
                add += nv;
                i++;                 /* 吃掉下一个，防止连环合并 */
            } else {
                out[m++] = v[i];
            }
        }
        while (m < 4) out[m++] = 0;

        for (int k = 0; k < 4; k++) {
            int r, c;
            idx_of(dir, line, k, &r, &c);
            if (b[r * 4 + c] != out[k]) moved = true;
            b[r * 4 + c] = out[k];
        }
    }

    if (moved && gain) *gain += add;
    return moved;
}

bool g2048_can_move(const uint32_t *b)
{
    for (int i = 0; i < G_CELLS; i++)
        if (b[i] == 0) return true;

    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            uint32_t x = b[r * 4 + c];
            if (c + 1 < 4 && b[r * 4 + c + 1] == x) return true;
            if (r + 1 < 4 && b[(r + 1) * 4 + c] == x) return true;
        }
    }
    return false;
}

bool g2048_won(const uint32_t *b)
{
    for (int i = 0; i < G_CELLS; i++)
        if (b[i] >= 2048u) return true;
    return false;
}