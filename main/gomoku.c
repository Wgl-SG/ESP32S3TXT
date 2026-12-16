#include "gomoku.h"

#include <string.h>

/* 五连窗口的权重：越接近成五越贵，成五直接给一个压过一切的分 */
static int win_val(int cnt)
{
    switch (cnt) {
    case 5:  return 1000000;
    case 4:  return 20000;
    case 3:  return 1200;
    case 2:  return 90;
    case 1:  return 6;
    default: return 0;
    }
}

void gk_reset(uint8_t *b)
{
    memset(b, GK_EMPTY, (size_t)GK_N * GK_N);
}

static bool inb(int x, int y)
{
    return x >= 0 && y >= 0 && x < GK_N && y < GK_N;
}

/* 四个方向：横、竖、撇、捺 */
static const int DX[4] = { 1, 0, 1, 1 };
static const int DY[4] = { 0, 1, 1, -1 };

bool gk_win_at(const uint8_t *b, int x, int y)
{
    if (!inb(x, y)) return false;
    uint8_t me = b[y * GK_N + x];
    if (me == GK_EMPTY) return false;

    for (int d = 0; d < 4; d++) {
        int cnt = 1;
        for (int s = 1; s < 5; s++) {
            int nx = x + s * DX[d], ny = y + s * DY[d];
            if (!inb(nx, ny) || b[ny * GK_N + nx] != me) break;
            cnt++;
        }
        for (int s = 1; s < 5; s++) {
            int nx = x - s * DX[d], ny = y - s * DY[d];
            if (!inb(nx, ny) || b[ny * GK_N + nx] != me) break;
            cnt++;
        }
        if (cnt >= 5) return true;
    }
    return false;
}

bool gk_full(const uint8_t *b)
{
    for (int i = 0; i < GK_N * GK_N; i++) {
        if (b[i] == GK_EMPTY) return false;
    }
    return true;
}

/* 假设 (x,y) 已放 who 的子，统计所有“包含该点的 5 连窗口”；
 * 窗口里只要出现对方棋子就作废，否则按自己棋数给分。 */
int gk_eval(const uint8_t *b, int x, int y, int who)
{
    int total = 0;
    int opp = (who == GK_HUMAN) ? GK_AI : GK_HUMAN;

    for (int d = 0; d < 4; d++) {
        for (int s = -4; s <= 0; s++) {
            int cnt = 0, bad = 0;
            for (int k = 0; k < 5; k++) {
                int nx = x + (s + k) * DX[d];
                int ny = y + (s + k) * DY[d];
                if (!inb(nx, ny)) { bad = 1; break; }
                if (nx == x && ny == y) { cnt++; continue; }
                uint8_t v = b[ny * GK_N + nx];
                if (v == opp) { bad = 1; break; }
                if (v == who) cnt++;
            }
            if (!bad) total += win_val(cnt);
        }
    }
    return total;
}

bool gk_ai_best(const uint8_t *b, int *px, int *py)
{
    int any = 0;
    for (int i = 0; i < GK_N * GK_N; i++) {
        if (b[i] != GK_EMPTY) { any = 1; break; }
    }

    int best_x = -1, best_y = -1;
    long best = -1;

    if (!any) {                       /* 空盘：占天元 */
        *px = GK_N / 2;
        *py = GK_N / 2;
        return true;
    }

    for (int y = 0; y < GK_N; y++) {
        for (int x = 0; x < GK_N; x++) {
            if (b[y * GK_N + x] != GK_EMPTY) continue;

            /* 只考虑已有棋子两格内的空点，省时间也更像人 */
            int near = 0;
            for (int dy = -2; dy <= 2 && !near; dy++) {
                for (int dx = -2; dx <= 2; dx++) {
                    int nx = x + dx, ny = y + dy;
                    if (!inb(nx, ny)) continue;
                    if (b[ny * GK_N + nx] != GK_EMPTY) { near = 1; break; }
                }
            }
            if (!near) continue;

            long atk = gk_eval(b, x, y, GK_AI);
            long def = gk_eval(b, x, y, GK_HUMAN);
            /* 自己的进攻优先，但对方成四/成五必须挡 */
            long sc = atk * 2 + def;
            /* 同分时靠中心一点点，开局不至于贴边 */
            sc += (GK_N - (x > GK_N / 2 ? x - GK_N / 2 : GK_N / 2 - x));
            sc += (GK_N - (y > GK_N / 2 ? y - GK_N / 2 : GK_N / 2 - y));

            if (sc > best) { best = sc; best_x = x; best_y = y; }
        }
    }

    if (best_x < 0) {                 /* 理论上不会，兜底找任意空点 */
        for (int i = 0; i < GK_N * GK_N; i++) {
            if (b[i] == GK_EMPTY) {
                *px = i % GK_N;
                *py = i / GK_N;
                return true;
            }
        }
        return false;
    }
    *px = best_x;
    *py = best_y;
    return true;
}