#include "game.h"
#include "gomoku.h"
#include "plane.h"
#include "ui.h"
#include "config.h"
#include "cvdraw.h"

#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "esp_heap_caps.h"

LV_FONT_DECLARE(lv_font_reader16);
LV_FONT_DECLARE(lv_font_reader12);

#define F_BIG    (&lv_font_reader16)
#define F_SMALL  (&lv_font_reader12)

#define COL_BG    lv_color_hex(0x000000)
#define COL_TXT   lv_color_hex(0xe8e8e8)
#define COL_DIM   lv_color_hex(0x8c8c8c)
#define COL_BTN   lv_color_hex(0x2b2b2b)
#define COL_ACC   lv_color_hex(0x3f7fd0)
#define COL_OK    lv_color_hex(0x4cd47a)
#define COL_ERR   lv_color_hex(0xff6b6b)

/* ---- 棋盘尺寸：15 路 × 14 px；四周各留 7 px，别让最外圈棋子被画布边缘裁掉 ---- */
#define GK_CELL 15
#define GK_MARGIN 7
#define GK_BW   (GK_CELL * (GK_N - 1) + 1 + 2 * GK_MARGIN)      /* 211 + 14 = 225 px */
#define GK_X0   3
#define GK_Y0   12

/* 画布配色（RGB565 原值，cv_* 里再交换字节） */
#define C_BOARD 0x18C3
#define C_LINE  0x7BCF
#define C_STAR  0x9DF3
#define C_BLACK 0x0000
#define C_WHITE 0xF7DE

static uint8_t   s_b[GK_N * GK_N];
static uint8_t   s_hx[GK_N * GK_N], s_hy[GK_N * GK_N];
static int       s_hn;
static uint16_t *s_cv;
static lv_obj_t *s_cvobj;
static lv_obj_t *s_status;
static bool      s_over;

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

static lv_obj_t *mk_btn(lv_obj_t *p, int x, int y, int w, int h, const char *t,
                        const lv_font_t *f, lv_event_cb_t cb, void *ud)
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
    lv_label_set_text(l, t ? t : "");
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, COL_TXT, 0);
    lv_obj_center(l);
    return b;
}

/* ================= 1. 游戏菜单 ================= */

static void menu_gomoku(lv_event_t *e) { (void)e; gomoku_open(); }
static void menu_plane(lv_event_t *e)  { (void)e; plane_open(); }
static void menu_back(lv_event_t *e)   { (void)e; ui_goto_password(); }

void game_open(void)
{
    lv_obj_t *s = ui_screen_begin();
    lv_obj_set_style_bg_color(s, COL_BG, 0);

    lv_obj_t *t = mk_txt(s, 0, 18, "游戏", F_BIG, COL_TXT);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 18);

    mk_btn(s, 30, 58, 260, 44, "五子棋（人机）", F_BIG, menu_gomoku, NULL);
    mk_btn(s, 30, 112, 260, 44, "飞机大战", F_BIG, menu_plane, NULL);
    mk_btn(s, 30, 166, 260, 40, "返回密码页", F_BIG, menu_back, NULL);
}

/* ================= 2. 五子棋 ================= */

static void gk_status(const char *txt, lv_color_t c)
{
    if (!s_status) return;
    lv_obj_set_style_text_color(s_status, c, 0);
    lv_label_set_text(s_status, txt);
}

static void gk_draw(void)
{
    if (!s_cv) return;

    cv_fill(s_cv, GK_BW, GK_BW, C_BOARD);

    for (int i = 0; i < GK_N; i++) {
        int p = GK_MARGIN + i * GK_CELL;
        cv_hline(s_cv, GK_BW, GK_BW, GK_MARGIN, GK_BW - 1 - GK_MARGIN, p, C_LINE);
        cv_vline(s_cv, GK_BW, GK_BW, p, GK_MARGIN, GK_BW - 1 - GK_MARGIN, C_LINE);
    }
    /* 星位：天元 + 四角 */
    const int sp[5][2] = { {7,7}, {3,3}, {3,11}, {11,3}, {11,11} };
    for (int i = 0; i < 5; i++) {
        cv_circle(s_cv, GK_BW, GK_BW,
                  GK_MARGIN + sp[i][0] * GK_CELL, GK_MARGIN + sp[i][1] * GK_CELL, 2, C_STAR);
    }

    for (int y = 0; y < GK_N; y++) {
        for (int x = 0; x < GK_N; x++) {
            uint8_t v = s_b[y * GK_N + x];
            if (v == GK_EMPTY) continue;
            int cx = GK_MARGIN + x * GK_CELL, cy = GK_MARGIN + y * GK_CELL;
            if (v == GK_HUMAN) {                       /* 黑子，白圈描边 */
                cv_circle(s_cv, GK_BW, GK_BW, cx, cy, 6, C_WHITE);
                cv_circle(s_cv, GK_BW, GK_BW, cx, cy, 5, C_BLACK);
            } else {                                   /* 白子，灰圈描边 */
                cv_circle(s_cv, GK_BW, GK_BW, cx, cy, 6, C_LINE);
                cv_circle(s_cv, GK_BW, GK_BW, cx, cy, 5, C_WHITE);
            }
        }
    }
    if (s_cvobj) lv_obj_invalidate(s_cvobj);
}

static void gk_ai_turn(void)
{
    int ax = 0, ay = 0;
    if (!gk_ai_best(s_b, &ax, &ay)) {
        s_over = true;
        gk_status("棋盘满了，平局", COL_DIM);
        return;
    }
    s_b[ay * GK_N + ax] = GK_AI;
    if (s_hn < GK_N * GK_N) { s_hx[s_hn] = (uint8_t)ax; s_hy[s_hn] = (uint8_t)ay; s_hn++; }
    gk_draw();

    if (gk_win_at(s_b, ax, ay)) {
        s_over = true;
        gk_status("电脑赢了", COL_ERR);
        return;
    }
    if (gk_full(s_b)) {
        s_over = true;
        gk_status("棋盘满了，平局", COL_DIM);
        return;
    }
    gk_status("轮到你（黑）", COL_TXT);
}

static void gk_click(lv_event_t *e)
{
    (void)e;
    if (s_over) return;

    lv_indev_t *in = lv_indev_get_act();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);

    int gx = p.x - GK_X0 - GK_MARGIN, gy = p.y - GK_Y0 - GK_MARGIN;
    if (gx < -GK_CELL / 2 || gy < -GK_CELL / 2) return;
    if (gx > GK_CELL * (GK_N - 1) + GK_CELL / 2 ||
        gy > GK_CELL * (GK_N - 1) + GK_CELL / 2) return;

    int col = (gx + GK_CELL / 2) / GK_CELL;
    int row = (gy + GK_CELL / 2) / GK_CELL;
    if (col < 0) col = 0;
    if (row < 0) row = 0;
    if (col >= GK_N) col = GK_N - 1;
    if (row >= GK_N) row = GK_N - 1;

    if (s_b[row * GK_N + col] != GK_EMPTY) return;   /* 这点有子，忽略 */

    s_b[row * GK_N + col] = GK_HUMAN;
    if (s_hn < GK_N * GK_N) { s_hx[s_hn] = (uint8_t)col; s_hy[s_hn] = (uint8_t)row; s_hn++; }
    gk_draw();

    if (gk_win_at(s_b, col, row)) {
        s_over = true;
        gk_status("你赢了！", COL_OK);
        return;
    }
    if (gk_full(s_b)) {
        s_over = true;
        gk_status("棋盘满了，平局", COL_DIM);
        return;
    }

    gk_status("电脑思考…", COL_DIM);
    lv_refr_now(NULL);
    gk_ai_turn();
}

static void gk_restart_cb(lv_event_t *e)
{
    (void)e;
    gk_reset(s_b);
    s_hn = 0;
    s_over = false;
    gk_draw();
    gk_status("轮到你（黑）", COL_TXT);
}

static void gk_undo_cb(lv_event_t *e)
{
    (void)e;
    if (s_over || s_hn <= 0) return;
    /* 先撤电脑最后一手（如果最后一步是它），再撤自己最后一手 */
    int n = s_hn;
    if (n >= 1) {
        int i = n - 1;
        if (s_b[s_hy[i] * GK_N + s_hx[i]] == GK_AI) {
            s_b[s_hy[i] * GK_N + s_hx[i]] = GK_EMPTY;
            s_hn--;
            n--;
        }
    }
    if (n >= 1) {
        int i = n - 1;
        s_b[s_hy[i] * GK_N + s_hx[i]] = GK_EMPTY;
        s_hn--;
    }
    gk_draw();
    gk_status("已悔棋，轮到你（黑）", COL_TXT);
}

static void gk_back_cb(lv_event_t *e)
{
    (void)e;
    /* 画布缓冲不释放：退出时屏幕还没清，先 free 会让 LVGL 读到已释放的内存；
       留着下次进来直接用（PSRAM 里 88 KB） */
    s_cvobj = NULL;
    s_status = NULL;
    game_open();
}

void gomoku_open(void)
{
    lv_obj_t *s = ui_screen_begin();
    lv_obj_set_style_bg_color(s, COL_BG, 0);

    if (!s_cv) {
        s_cv = (uint16_t *)heap_caps_malloc((size_t)GK_BW * GK_BW * 2,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_cv) s_cv = (uint16_t *)malloc((size_t)GK_BW * GK_BW * 2);
    }
    if (!s_cv) {
        mk_txt(s, 0, 100, "内存不足", F_BIG, COL_ERR);
        return;
    }

    s_cvobj = lv_canvas_create(s);
    lv_canvas_set_buffer(s_cvobj, s_cv, GK_BW, GK_BW, LV_IMG_CF_TRUE_COLOR);
    lv_obj_set_pos(s_cvobj, GK_X0, GK_Y0);
    lv_obj_add_flag(s_cvobj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_cvobj, gk_click, LV_EVENT_CLICKED, NULL);

    /* 右侧按钮栏 */
    int bx = GK_X0 + GK_BW + 6;
    int bw = 320 - bx - 4;
    mk_btn(s, bx, 12, bw, 34, "重开", F_BIG, gk_restart_cb, NULL);
    mk_btn(s, bx, 50, bw, 34, "悔棋", F_BIG, gk_undo_cb, NULL);
    mk_btn(s, bx, 88, bw, 34, "返回", F_BIG, gk_back_cb, NULL);

    s_status = mk_txt(s, bx, 130, "轮到你（黑）", F_SMALL, COL_TXT);
    lv_obj_set_width(s_status, bw);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_WRAP);

    gk_reset(s_b);
    s_hn = 0;
    s_over = false;
    gk_draw();
}