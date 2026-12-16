#include "game.h"
#include "game_logic.h"
#include "ui.h"
#include "config.h"

#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "nvs.h"

LV_FONT_DECLARE(lv_font_reader16);
LV_FONT_DECLARE(lv_font_reader12);

#define F_BIG    (&lv_font_reader16)
#define F_SMALL  (&lv_font_reader12)

#define COL_TXT   lv_color_hex(0xe8e8e8)
#define COL_DIM   lv_color_hex(0x8c8c8c)
#define COL_BTN   lv_color_hex(0x2b2b2b)
#define COL_ACC   lv_color_hex(0x3f7fd0)

#define CELL_W   46
#define CELL_GAP 6
#define BOARD_X  6
#define BOARD_Y  28

static uint32_t s_b[G_CELLS];
static uint32_t s_seed = 0x51ED3B7u;
static uint32_t s_score;
static uint32_t s_best;
static bool     s_dead;

static lv_obj_t *s_cell[G_CELLS];
static lv_obj_t *s_cell_lbl[G_CELLS];
static lv_obj_t *s_score_lbl;
static lv_obj_t *s_best_lbl;
static lv_obj_t *s_over;

/* ---------------- 小工具 ---------------- */

static lv_obj_t *mk_txt(lv_obj_t *p, int x, int y, const char *t,
                        const lv_font_t *f, lv_color_t c)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, t ? t : "");
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_line_space(l, 0, 0);
    lv_obj_set_style_text_letter_space(l, 0, 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static lv_obj_t *mk_key(lv_obj_t *p, int x, int y, int w, int h, const char *t,
                        lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_btn_create(p);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, COL_BTN, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, COL_ACC, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, t);
    lv_obj_set_style_text_font(l, F_BIG, 0);
    lv_obj_set_style_text_color(l, COL_TXT, 0);
    lv_obj_center(l);
    return b;
}

/* ---------------- 配色 ---------------- */

static lv_color_t tile_bg(uint32_t v)
{
    switch (v) {
    case 0:    return lv_color_hex(0x1d1d1d);
    case 2:    return lv_color_hex(0xeee4da);
    case 4:    return lv_color_hex(0xede0c8);
    case 8:    return lv_color_hex(0xf2b179);
    case 16:   return lv_color_hex(0xf59563);
    case 32:   return lv_color_hex(0xf67c5f);
    case 64:   return lv_color_hex(0xf65e3b);
    case 128:  return lv_color_hex(0xedcf72);
    case 256:  return lv_color_hex(0xedcc61);
    case 512:  return lv_color_hex(0xedc850);
    case 1024: return lv_color_hex(0xedc53f);
    case 2048: return lv_color_hex(0xedc22e);
    default:   return lv_color_hex(0x3c3a32);
    }
}

static lv_color_t tile_fg(uint32_t v)
{
    return (v == 2 || v == 4) ? lv_color_hex(0x5b5348) : lv_color_hex(0xffffff);
}

/* ---------------- 渲染 ---------------- */

static void game_sync(void)
{
    for (int i = 0; i < G_CELLS; i++) {
        uint32_t v = s_b[i];
        lv_obj_set_style_bg_color(s_cell[i], tile_bg(v), 0);
        if (v == 0) {
            lv_label_set_text(s_cell_lbl[i], "");
            continue;
        }
        char t[12];
        snprintf(t, sizeof(t), "%u", (unsigned)v);
        lv_label_set_text(s_cell_lbl[i], t);
        lv_obj_set_style_text_color(s_cell_lbl[i], tile_fg(v), 0);
        lv_obj_set_style_text_font(s_cell_lbl[i], v >= 1000 ? F_SMALL : F_BIG, 0);
    }

    char s[32];
    snprintf(s, sizeof(s), "分数 %u", (unsigned)s_score);
    lv_label_set_text(s_score_lbl, s);
    snprintf(s, sizeof(s), "最高 %u", (unsigned)s_best);
    lv_label_set_text(s_best_lbl, s);

    if (s_dead) lv_obj_clear_flag(s_over, LV_OBJ_FLAG_HIDDEN);
    else        lv_obj_add_flag(s_over, LV_OBJ_FLAG_HIDDEN);
}

/* ---------------- 存档最高分 ---------------- */

static uint32_t best_load(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open("lctxt", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "g2048", &v);
        nvs_close(h);
    }
    return v;
}

static void best_save(uint32_t v)
{
    nvs_handle_t h;
    if (nvs_open("lctxt", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, "g2048", v);
    nvs_commit(h);
    nvs_close(h);
}

/* ---------------- 操作 ---------------- */

static void try_move(int dir)
{
    if (s_dead) return;

    uint32_t gain = 0;
    if (!g2048_move(s_b, dir, &gain)) return;

    s_score += gain;
    if (s_score > s_best) {
        s_best = s_score;
        best_save(s_best);
    }

    g2048_spawn_one(s_b, &s_seed);      /* 每动一次落一个新格子 */

    if (!g2048_can_move(s_b)) s_dead = true;

    game_sync();
}

static void cb_dir(lv_event_t *e)
{
    try_move((int)(intptr_t)lv_event_get_user_data(e));
}

static void cb_restart(lv_event_t *e)
{
    (void)e;
    g2048_reset(s_b, &s_seed);
    s_score = 0;
    s_dead = false;
    game_sync();
}

static void cb_back(lv_event_t *e)
{
    (void)e;
    ui_goto_password();
}

/* ---------------- 建屏 ---------------- */

void game_open(void)
{
    lv_obj_t *s = ui_screen_begin();

    mk_txt(s, BOARD_X, 2, "2048", F_BIG, COL_ACC);

    s_score_lbl = mk_txt(s, 62, 5, "分数 0", F_SMALL, COL_TXT);
    s_best_lbl  = mk_txt(s, 62, 15, "最高 0", F_SMALL, COL_DIM);

    /* 棋盘 */
    for (int i = 0; i < G_CELLS; i++) {
        int r = i / 4, c = i % 4;
        lv_obj_t *cell = lv_obj_create(s);
        lv_obj_set_pos(cell, BOARD_X + c * (CELL_W + CELL_GAP),
                            BOARD_Y + r * (CELL_W + CELL_GAP));
        lv_obj_set_size(cell, CELL_W, CELL_W);
        lv_obj_set_style_bg_color(cell, tile_bg(0), 0);
        lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(cell, 6, 0);
        lv_obj_set_style_border_width(cell, 0, 0);
        lv_obj_set_style_pad_all(cell, 0, 0);
        lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
        s_cell[i] = cell;

        lv_obj_t *l = lv_label_create(cell);
        lv_label_set_text(l, "");
        lv_obj_set_style_text_font(l, F_BIG, 0);
        lv_obj_set_style_text_color(l, tile_fg(2), 0);
        lv_obj_center(l);
        s_cell_lbl[i] = l;
    }

    /* 右侧按键 */
    int bx = 214, bw = 100, bh = 31, by = 28;
    mk_key(s, bx, by + 0 * (bh + 3), bw, bh, "↑", cb_dir, (void *)(intptr_t)G_UP);
    mk_key(s, bx, by + 1 * (bh + 3), bw, bh, "↓", cb_dir, (void *)(intptr_t)G_DOWN);
    mk_key(s, bx, by + 2 * (bh + 3), bw, bh, "←", cb_dir, (void *)(intptr_t)G_LEFT);
    mk_key(s, bx, by + 3 * (bh + 3), bw, bh, "→", cb_dir, (void *)(intptr_t)G_RIGHT);
    mk_key(s, bx, by + 4 * (bh + 3), bw, bh, "重开", cb_restart, NULL);
    mk_key(s, bx, by + 5 * (bh + 3), bw, bh, "返回", cb_back, NULL);

    /* 结束遮罩 */
    s_over = lv_obj_create(s);
    lv_obj_set_pos(s_over, BOARD_X, BOARD_Y);
    lv_obj_set_size(s_over, CELL_W * 4 + CELL_GAP * 3, CELL_W * 4 + CELL_GAP * 3);
    lv_obj_set_style_bg_color(s_over, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_over, LV_OPA_80, 0);
    lv_obj_set_style_border_width(s_over, 0, 0);
    lv_obj_set_style_radius(s_over, 6, 0);
    lv_obj_clear_flag(s_over, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *o1 = lv_label_create(s_over);
    lv_label_set_text(o1, "游戏结束");
    lv_obj_set_style_text_font(o1, F_BIG, 0);
    lv_obj_set_style_text_color(o1, lv_color_hex(0xffffff), 0);
    lv_obj_align(o1, LV_ALIGN_CENTER, 0, -12);
    lv_obj_t *o2 = lv_label_create(s_over);
    lv_label_set_text(o2, "点「重开」再来一局");
    lv_obj_set_style_text_font(o2, F_SMALL, 0);
    lv_obj_set_style_text_color(o2, COL_DIM, 0);
    lv_obj_align(o2, LV_ALIGN_CENTER, 0, 12);

    s_best = best_load();
    s_score = 0;
    s_dead = false;
    g2048_reset(s_b, &s_seed);
    game_sync();
}