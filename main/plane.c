#include "plane.h"
#include "game.h"
#include "ui.h"
#include "cvdraw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "nvs.h"
#include "esp_heap_caps.h"
#include "esp_random.h"

LV_FONT_DECLARE(lv_font_reader16);
LV_FONT_DECLARE(lv_font_reader12);

#define F_BIG    (&lv_font_reader16)
#define F_SMALL  (&lv_font_reader12)

#define COL_TXT   lv_color_hex(0xe8e8e8)
#define COL_DIM   lv_color_hex(0x8c8c8c)
#define COL_BTN   lv_color_hex(0x2b2b2b)
#define COL_ACC   lv_color_hex(0x3f7fd0)
#define COL_ERR   lv_color_hex(0xff6b6b)

#define PW 320
#define PH 240

#define MAXB   24          /* 玩家子弹 */
#define MAXEB  14          /* 敌机子弹 */
#define MAXE   10          /* 敌机 */
#define MAXS   36          /* 星空 */

/* 画布配色 */
#define C_SKY   0x0861
#define C_STAR  0xCE79
#define C_MY    0x07FF
#define C_MY2   0xF7DE
#define C_EN    0xF9A6
#define C_EN2   0xC104
#define C_BUL   0xFFE0
#define C_EBUL  0xF800

typedef struct { int x, y; bool on; } shot_t;
typedef struct { int x, y, w, h, hp, sp, shoot; bool on; } foe_t;
typedef struct { int x, y, sp; } star_t;

static uint16_t *s_cv;
static lv_obj_t *s_cvobj;
static lv_obj_t *s_hud;
static lv_obj_t *s_over_box;
static lv_obj_t *s_over_lbl;
static lv_timer_t *s_timer;

static shot_t s_pb[MAXB];
static shot_t s_eb[MAXEB];
static foe_t  s_foe[MAXE];
static star_t s_star[MAXS];

static int s_mx = PW / 2, s_my = PH - 40;      /* 玩家位置 */
static int  s_score, s_lives, s_tick, s_inv;
static bool s_dead;
static uint32_t s_best;

/* ---------------- HUD / 存档 ---------------- */

static void best_load(void)
{
    s_best = 0;
    nvs_handle_t h;
    if (nvs_open("lctxt", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "planebest", &s_best);
        nvs_close(h);
    }
}

static void best_save(void)
{
    nvs_handle_t h;
    if (nvs_open("lctxt", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, "planebest", s_best);
    nvs_commit(h);
    nvs_close(h);
}

static void hud_refresh(void)
{
    if (!s_hud) return;
    char b[48];
    snprintf(b, sizeof(b), "分 %d   命 %d   最高 %u", s_score, s_lives, (unsigned)s_best);
    lv_label_set_text(s_hud, b);
}

/* ---------------- 绘制 ---------------- */

static void draw_plane(int cx, int cy, bool blink)
{
    if (blink) return;
    /* 机身：从上到下逐渐变宽 */
    for (int i = 0; i < 14; i++) {
        int half = i / 3;                          /* 0,0,0,1,1,1,2,2,2,3,3,3,4,4 */
        cv_hline(s_cv, PW, PH, cx - half, cx + half, cy - 7 + i, C_MY);
    }
    /* 机翼 */
    cv_hline(s_cv, PW, PH, cx - 8, cx + 8, cy + 1, C_MY2);
    cv_hline(s_cv, PW, PH, cx - 6, cx + 6, cy + 2, C_MY2);
    /* 尾焰 */
    cv_hline(s_cv, PW, PH, cx - 1, cx + 1, cy + 8, C_BUL);
}

static void draw_foe(const foe_t *f)
{
    cv_rect(s_cv, PW, PH, f->x - f->w / 2, f->y - f->h / 2, f->w, f->h, C_EN);
    cv_rect(s_cv, PW, PH, f->x - f->w / 2 + 2, f->y - f->h / 2 + 2, f->w - 4, 4, C_EN2);
    if (f->hp > 1) {
        cv_rect(s_cv, PW, PH, f->x - f->w / 2 + 2, f->y + f->h / 2 - 4, f->w - 4, 2, C_EN2);
    }
}

static void redraw(void)
{
    cv_fill(s_cv, PW, PH, C_SKY);

    for (int i = 0; i < MAXS; i++) {
        cv_rect(s_cv, PW, PH, s_star[i].x, s_star[i].y, 1, 1, C_STAR);
    }
    for (int i = 0; i < MAXB; i++) {
        if (s_pb[i].on) cv_rect(s_cv, PW, PH, s_pb[i].x, s_pb[i].y, 2, 6, C_BUL);
    }
    for (int i = 0; i < MAXEB; i++) {
        if (s_eb[i].on) cv_rect(s_cv, PW, PH, s_eb[i].x, s_eb[i].y, 3, 5, C_EBUL);
    }
    for (int i = 0; i < MAXE; i++) {
        if (s_foe[i].on) draw_foe(&s_foe[i]);
    }
    draw_plane(s_mx, s_my, (s_inv > 0) && ((s_tick / 4) & 1));

    if (s_cvobj) lv_obj_invalidate(s_cvobj);
}

/* ---------------- 逻辑 ---------------- */

static void reset_world(void)
{
    memset(s_pb, 0, sizeof(s_pb));
    memset(s_eb, 0, sizeof(s_eb));
    memset(s_foe, 0, sizeof(s_foe));
    for (int i = 0; i < MAXS; i++) {
        s_star[i].x = (int)(esp_random() % PW);
        s_star[i].y = (int)(esp_random() % PH);
        s_star[i].sp = 1 + (int)(esp_random() % 3);
    }
    s_mx = PW / 2;
    s_my = PH - 40;
    s_score = 0;
    s_lives = 3;
    s_tick = 0;
    s_inv = 0;
    s_dead = false;
    if (s_over_box) lv_obj_add_flag(s_over_box, LV_OBJ_FLAG_HIDDEN);
    hud_refresh();
}

static void spawn_foe(void)
{
    for (int i = 0; i < MAXE; i++) {
        if (s_foe[i].on) continue;
        bool big = (esp_random() % 100) < 22;
        s_foe[i].on = true;
        s_foe[i].w  = big ? 24 : 14;
        s_foe[i].h  = big ? 18 : 12;
        s_foe[i].hp = big ? 3 : 1;
        s_foe[i].sp = big ? 1 : 2 + (int)(esp_random() % 2);
        s_foe[i].x  = (int)(esp_random() % (PW - 30)) + 15;
        s_foe[i].y  = -10;
        s_foe[i].shoot = 30 + (int)(esp_random() % 60);
        return;
    }
}

static void spawn_ebullet(int x, int y)
{
    for (int i = 0; i < MAXEB; i++) {
        if (s_eb[i].on) continue;
        s_eb[i].on = true;
        s_eb[i].x = x;
        s_eb[i].y = y;
        return;
    }
}

static void game_over(void)
{
    s_dead = true;
    if (s_score > (int)s_best) { s_best = (uint32_t)s_score; best_save(); }
    hud_refresh();
    if (s_over_lbl) {
        char b[48];
        snprintf(b, sizeof(b), "游戏结束  得分 %d", s_score);
        lv_label_set_text(s_over_lbl, b);
    }
    if (s_over_box) lv_obj_clear_flag(s_over_box, LV_OBJ_FLAG_HIDDEN);
}

static void hit_player(void)
{
    if (s_inv > 0 || s_dead) return;
    s_lives--;
    s_inv = 70;
    hud_refresh();
    if (s_lives <= 0) game_over();
}

static void tick_cb(lv_timer_t *t);

static void tick(void)
{
    if (s_dead) { redraw(); return; }

    s_tick++;
    if (s_inv > 0) s_inv--;

    /* 星空往下流 */
    for (int i = 0; i < MAXS; i++) {
        s_star[i].y += s_star[i].sp;
        if (s_star[i].y >= PH) {
            s_star[i].y = 0;
            s_star[i].x = (int)(esp_random() % PW);
        }
    }

    /* 自动开火 */
    if ((s_tick % 7) == 0) {
        for (int i = 0; i < MAXB; i++) {
            if (s_pb[i].on) continue;
            s_pb[i].on = true;
            s_pb[i].x = s_mx - 1;
            s_pb[i].y = s_my - 10;
            break;
        }
    }
    for (int i = 0; i < MAXB; i++) {
        if (!s_pb[i].on) continue;
        s_pb[i].y -= 7;
        if (s_pb[i].y < -6) s_pb[i].on = false;
    }

    /* 敌机 */
    int interval = 30 - s_score / 160;            /* 越打越密 */
    if (interval < 12) interval = 12;
    if ((s_tick % interval) == 0) spawn_foe();

    for (int i = 0; i < MAXE; i++) {
        foe_t *f = &s_foe[i];
        if (!f->on) continue;
        f->y += f->sp;
        if (f->y > PH + 12) {                     /* 飞出去了，算它逃走 */
            f->on = false;
            continue;
        }
        if (f->shoot > 0) f->shoot--;
        else if (f->y > 10) {
            f->shoot = 50 + (int)(esp_random() % 70);
            if ((esp_random() % 100) < 55) spawn_ebullet(f->x - 1, f->y + f->h / 2);
        }

        /* 撞机 */
        if (abs(f->x - s_mx) < (f->w / 2 + 6) && abs(f->y - s_my) < (f->h / 2 + 7)) {
            f->on = false;
            hit_player();
        }
    }

    /* 玩家子弹 × 敌机 */
    for (int i = 0; i < MAXB; i++) {
        if (!s_pb[i].on) continue;
        for (int j = 0; j < MAXE; j++) {
            foe_t *f = &s_foe[j];
            if (!f->on) continue;
            if (abs(s_pb[i].x - f->x) < f->w / 2 + 1 &&
                abs(s_pb[i].y - f->y) < f->h / 2 + 3) {
                s_pb[i].on = false;
                f->hp--;
                if (f->hp <= 0) {
                    f->on = false;
                    s_score += (f->w > 14) ? 30 : 10;
                    hud_refresh();
                }
                break;
            }
        }
    }

    /* 敌弹 */
    for (int i = 0; i < MAXEB; i++) {
        if (!s_eb[i].on) continue;
        s_eb[i].y += 3;
        if (s_eb[i].y > PH) { s_eb[i].on = false; continue; }
        if (abs(s_eb[i].x + 1 - s_mx) < 8 && abs(s_eb[i].y - s_my) < 9) {
            s_eb[i].on = false;
            hit_player();
        }
    }

    redraw();
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    tick();
}

/* ---------------- 事件 ---------------- */

static void plane_touch(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (s_dead) return;
    if (c != LV_EVENT_PRESSED && c != LV_EVENT_PRESSING) return;

    lv_indev_t *in = lv_indev_get_act();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);

    s_mx = p.x;
    s_my = p.y;
    if (s_mx < 10) s_mx = 10;
    if (s_mx > PW - 10) s_mx = PW - 10;
    if (s_my < 90) s_my = 90;                     /* 手指别挡住自己的飞机 */
    if (s_my > PH - 10) s_my = PH - 10;
}

static void plane_back(void)
{
    if (s_timer) { lv_timer_del(s_timer); s_timer = NULL; }
    /* 画布缓冲保留：退出瞬间屏幕还没清，free 会让 LVGL 读到已释放内存 */
    s_cvobj = NULL;
    s_hud = NULL;
    s_over_box = NULL;
    s_over_lbl = NULL;
    game_open();
}

static void cb_back(lv_event_t *e) { (void)e; plane_back(); }
static void cb_again(lv_event_t *e)
{
    (void)e;
    reset_world();
    redraw();
}

void plane_open(void)
{
    lv_obj_t *s = ui_screen_begin();

    if (!s_cv) {
        s_cv = (uint16_t *)heap_caps_malloc((size_t)PW * PH * 2,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_cv) s_cv = (uint16_t *)malloc((size_t)PW * PH * 2);
    }
    if (!s_cv) {
        lv_obj_t *l = lv_label_create(s);
        lv_label_set_text(l, "内存不足");
        lv_obj_set_style_text_color(l, COL_ERR, 0);
        lv_obj_center(l);
        return;
    }

    s_cvobj = lv_canvas_create(s);
    lv_canvas_set_buffer(s_cvobj, s_cv, PW, PH, LV_IMG_CF_TRUE_COLOR);
    lv_obj_set_pos(s_cvobj, 0, 0);
    lv_obj_add_flag(s_cvobj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_cvobj, plane_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_cvobj, plane_touch, LV_EVENT_PRESSING, NULL);

    s_hud = lv_label_create(s);
    lv_obj_set_style_text_font(s_hud, F_SMALL, 0);
    lv_obj_set_style_text_color(s_hud, COL_TXT, 0);
    lv_obj_set_style_bg_color(s_hud, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_hud, LV_OPA_50, 0);
    lv_obj_set_style_pad_all(s_hud, 2, 0);
    lv_obj_set_style_radius(s_hud, 4, 0);
    lv_obj_set_pos(s_hud, 4, 4);

    lv_obj_t *bk = lv_btn_create(s);
    lv_obj_set_pos(bk, PW - 48, 4);
    lv_obj_set_size(bk, 44, 20);
    lv_obj_set_style_bg_color(bk, COL_BTN, 0);
    lv_obj_set_style_bg_opa(bk, LV_OPA_70, 0);
    lv_obj_set_style_radius(bk, 5, 0);
    lv_obj_set_style_border_width(bk, 0, 0);
    lv_obj_add_event_cb(bk, cb_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bl = lv_label_create(bk);
    lv_label_set_text(bl, "返回");
    lv_obj_set_style_text_font(bl, F_SMALL, 0);
    lv_obj_set_style_text_color(bl, COL_TXT, 0);
    lv_obj_center(bl);

    /* 结束遮罩 */
    s_over_box = lv_obj_create(s);
    lv_obj_set_size(s_over_box, 240, 110);
    lv_obj_center(s_over_box);
    lv_obj_set_style_bg_color(s_over_box, lv_color_hex(0x1d1d1d), 0);
    lv_obj_set_style_bg_opa(s_over_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_over_box, lv_color_hex(0x3a3a3a), 0);
    lv_obj_set_style_border_width(s_over_box, 1, 0);
    lv_obj_set_style_radius(s_over_box, 8, 0);
    lv_obj_set_style_pad_all(s_over_box, 0, 0);
    lv_obj_clear_flag(s_over_box, LV_OBJ_FLAG_SCROLLABLE);

    s_over_lbl = lv_label_create(s_over_box);
    lv_label_set_text(s_over_lbl, "游戏结束");
    lv_obj_set_style_text_font(s_over_lbl, F_BIG, 0);
    lv_obj_set_style_text_color(s_over_lbl, COL_TXT, 0);
    lv_obj_align(s_over_lbl, LV_ALIGN_TOP_MID, 0, 14);

    lv_obj_t *b1 = lv_btn_create(s_over_box);
    lv_obj_set_pos(b1, 14, 58);
    lv_obj_set_size(b1, 100, 34);
    lv_obj_set_style_bg_color(b1, COL_ACC, 0);
    lv_obj_set_style_bg_opa(b1, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b1, 6, 0);
    lv_obj_set_style_border_width(b1, 0, 0);
    lv_obj_add_event_cb(b1, cb_again, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l1 = lv_label_create(b1);
    lv_label_set_text(l1, "再来一局");
    lv_obj_set_style_text_font(l1, F_SMALL, 0);
    lv_obj_set_style_text_color(l1, COL_TXT, 0);
    lv_obj_center(l1);

    lv_obj_t *b2 = lv_btn_create(s_over_box);
    lv_obj_set_pos(b2, 126, 58);
    lv_obj_set_size(b2, 100, 34);
    lv_obj_set_style_bg_color(b2, COL_BTN, 0);
    lv_obj_set_style_bg_opa(b2, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(b2, 6, 0);
    lv_obj_set_style_border_width(b2, 0, 0);
    lv_obj_add_event_cb(b2, cb_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l2 = lv_label_create(b2);
    lv_label_set_text(l2, "返回");
    lv_obj_set_style_text_font(l2, F_SMALL, 0);
    lv_obj_set_style_text_color(l2, COL_TXT, 0);
    lv_obj_center(l2);

    best_load();
    reset_world();
    redraw();

    if (s_timer) { lv_timer_del(s_timer); s_timer = NULL; }
    s_timer = lv_timer_create(tick_cb, 33, NULL);
}