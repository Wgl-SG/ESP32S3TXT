/*
 * ui.c —— 全部界面（LVGL 8.3）
 *
 * 画面流转：
 *   LOGO(2s，后台挂载 storage 并扫描 txt) → 密码(201306) → 文件列表 → 阅读
 * 阅读界面：左侧功能栏「书签 / 跳转 / 字号 / 阅读方式 / 全屏 / 亮度 / 返回」，按钮 42×58、
 *          栏内上下滑动（7 个按钮共 434 px，一屏放不下，滑动找）；
 *          右侧正文，点左半屏上一页、右半屏下一页，上下滑动也能翻页。
 *          顶栏只有书名和百分比，不放翻页按钮，书名不再被挤成半截。
 *          全屏时长按正文退出，无按钮。
 *          字号、阅读方式（整页 / 滚动）、亮度都存 NVS，开机/重开书都还原上次那套。
 */
#include "ui.h"
#include "config.h"
#include "bsp.h"
#include "storage.h"
#include "bookmark.h"
#include "reader.h"
#include "vault.h"
#include "device.h"
#include "game.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"

LV_FONT_DECLARE(lv_font_reader16);
LV_FONT_DECLARE(lv_font_reader12);
LV_IMG_DECLARE(logo_s3);

#define F_BIG    (&lv_font_reader16)
#define F_SMALL  (&lv_font_reader12)

#define COL_BG      lv_color_hex(0x000000)
#define COL_PANEL   lv_color_hex(0x151515)
#define COL_BTN     lv_color_hex(0x2b2b2b)
#define COL_BTN2    lv_color_hex(0x3a3a3a)
#define COL_TXT     lv_color_hex(0xe8e8e8)
#define COL_DIM     lv_color_hex(0x8c8c8c)
#define COL_ACC     lv_color_hex(0x3f7fd0)
#define COL_ERR     lv_color_hex(0xff6b6b)

static const char *TAG = "ui";

/* ---------------- 全局状态 ---------------- */
static char     s_fname[LIB_MAX][80];
/* 后台扫描先写暂存区，再由 LVGL 任务整体搬进 s_fname，避免边写边读 */
static char     t_fname[LIB_MAX][80];
static uint32_t t_fsize[LIB_MAX];
static int      t_fcnt;
static uint32_t s_fsize[LIB_MAX];
static int      s_fcnt;
static bool     s_list_ready;
static bool     s_time_ready;

static int      s_pwd_n;
static char     s_pwd[PWD_LEN + 2];
static lv_obj_t *s_pwd_dots;

static lv_obj_t *s_txt;
static lv_obj_t *s_hdr_l;
static lv_obj_t *s_hdr_r;
static lv_obj_t *s_strip;
static char      s_rbuf[4096];
static int       s_px = FONT_BIG_PX;
static bool      s_full;
static lv_obj_t *s_tip;          /* 全屏提示条：定时器要删它，必须能被清屏同步作废 */
static lv_obj_t *s_modal;
static lv_timer_t *s_pwd_timer;   /* 密码错误提示的定时器，清屏时要一起作废 */
static int      s_stage;      /* 0=LOGO 1=密码 2=文件 3=阅读 4=字母密钥 5=相册 6=擦除 7=自检 */

/* ---- 加密相册 / 小游戏入口 ---- */
static int        s_vidx;
static uint8_t   *s_vsrc;                 /* 解密 + JPEG 解码后的源图 RGB565（PSRAM） */
static uint8_t   *s_vshow;                /* 320×240 显示缓冲（缩放后） */
static int        s_vw, s_vh;             /* 源图尺寸 */
static lv_img_dsc_t s_vdsc;               /* 必须常驻，lv_img 只存指针 */
static lv_obj_t  *s_vimg, *s_vcnt, *s_vmsg, *s_vzoom_lbl, *s_vhint;
static int        s_vzoom = 1;            /* 1× / 2× / 3× */
static int        s_vox, s_voy;           /* 源图里可见窗口的左上角 */
static int        s_vsx0, s_vsy0;
static lv_point_t s_vp0;
static bool       s_vdrag;
static uint32_t   s_vtap_t;               /* 上次轻点时刻，判双击 */
static int        s_vtap_x, s_vtap_y;
static int        s_lk_n, s_lk_fail;
static char       s_lk_pw[VAULT_KEY_MAX + 1];
static lv_obj_t  *s_lk_dots, *s_lk_msg;
static int        s_wanim;
static int        s_wtry_ui;           /* 擦完校验没通过时自动重擦的次数 */
static lv_obj_t  *s_wbar, *s_wpct, *s_wmsg;

/* ---- 屏幕亮度：10~100，存 NVS，开机还原 ---- */
#define BR_MIN      10            /* 下限 10%：调到 0 会黑屏看不到界面，等于把自己锁在外面 */
#define NVS_NS_UI   "lctxt"
static int       s_bright = 100;
static lv_obj_t *s_br_lbl;
static lv_obj_t *s_br_slider;
static lv_obj_t *s_num_lbl;

/* ---- 阅读方式：0 = 整页翻页，1 = 连续滚动 ---- */
#define SC_MAX_LINES   320                 /* 常驻行数上限（320*20 = 6400 px，远小于 int16 上限） */
#define SC_BUF_SZ      (34 * 1024)
#define SC_TMP_SZ      (16 * 1024)
#define SC_LO_MAX      384

static int        s_mode;
static lv_obj_t  *s_view;                  /* 滚动容器（仅滚动模式） */
static lv_obj_t  *s_mode_lbl;
static int        s_lh_cur = FONT_BIG_LH;
static int        s_rows_cur = FONT_BIG_ROWS;
static char      *s_sc_buf;                /* 常驻文本段 */
static char      *s_sc_tmp;                /* 续载暂存 */
static uint32_t  *s_sc_lo;                 /* 每行文件偏移 */
static uint32_t  *s_tmp_lo;
static int        s_sc_lines;              /* 当前行数 */
static int        s_sc_chunk;              /* 每次续载行数 = 3 屏 */
static uint32_t   s_sc_start, s_sc_end;
static bool       s_sc_busy;
static lv_timer_t *s_sc_timer;

static void ui_password(void);
static void ui_files(void);
static void ui_vault_key(void);
static void cb_vback(lv_event_t *e);
static void ui_vault_view(void);
static void ui_wipe(void);
static void ui_test_result(void);
static void ui_devinfo(void);
static void cb_devinfo_long(lv_event_t *e);
static void first_frame_show(void);
static void reader_build(void);
static void reader_show(void);
static void hdr_refresh(void);
static void open_modal_bookmark(void);
static void open_modal_jump(void);
static void open_modal_bright(void);
static void bright_apply(int v);
static void cb_font(lv_event_t *e);
static void cb_full(lv_event_t *e);
static void sc_load(uint32_t off);
static void sc_update_pos(void);

/* ---------------- 通用小部件 ---------------- */

static lv_obj_t *scr_new(void)
{
    lv_obj_t *s = lv_scr_act();
    lv_obj_clean(s);
    /* 清屏会把所有子对象一起删掉，这里同步让指针失效，避免换页后用到野指针 */
    s_txt = NULL;      s_hdr_l = NULL;   s_hdr_r = NULL;   s_strip = NULL;
    s_view = NULL;
    s_modal = NULL;    s_mode_lbl = NULL; s_pwd_dots = NULL;
    s_num_lbl = NULL;  s_br_lbl = NULL;  s_br_slider = NULL;
    s_tip = NULL;
    s_vimg = NULL;     s_vcnt = NULL;    s_vmsg = NULL;
    s_vzoom_lbl = NULL; s_vhint = NULL;
    s_lk_dots = NULL;  s_lk_msg = NULL;
    s_wbar = NULL;     s_wpct = NULL;    s_wmsg = NULL;
    if (s_vsrc) { vault_free(s_vsrc); s_vsrc = NULL; }   /* 换屏就把明文图清掉 */
    if (s_vshow) { free(s_vshow); s_vshow = NULL; }
    s_vzoom = 1; s_vox = s_voy = 0; s_vtap_t = 0; s_vdrag = false;
    memset(&s_vdsc, 0, sizeof(s_vdsc));
    if (s_pwd_timer) { lv_timer_del(s_pwd_timer); s_pwd_timer = NULL; }
    lv_obj_set_style_bg_color(s, COL_BG, 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s, 0, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

static lv_obj_t *mk_label(lv_obj_t *p, int x, int y, const char *txt,
                          const lv_font_t *f, lv_color_t c)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_line_space(l, 0, 0);
    lv_obj_set_style_text_letter_space(l, 0, 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static void btn_style(lv_obj_t *b, lv_color_t bg)
{
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, COL_ACC, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
}

static lv_obj_t *mk_btn(lv_obj_t *p, int x, int y, int w, int h, const char *txt,
                        const lv_font_t *f, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_btn_create(p);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    btn_style(b, COL_BTN);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    if (txt && *txt) {
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, txt);
        lv_obj_set_style_text_font(l, f, 0);
        lv_obj_set_style_text_color(l, COL_TXT, 0);
        lv_obj_center(l);
    }
    return b;
}

static lv_obj_t *modal_begin(int w, int h, const char *title)
{
    if (s_modal) { lv_obj_del(s_modal); s_modal = NULL; }

    lv_obj_t *bg = lv_obj_create(lv_scr_act());
    lv_obj_set_size(bg, 320, 240);
    lv_obj_set_pos(bg, 0, 0);
    lv_obj_set_style_bg_color(bg, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_60, 0);
    lv_obj_set_style_border_width(bg, 0, 0);
    lv_obj_set_style_radius(bg, 0, 0);
    lv_obj_set_style_pad_all(bg, 0, 0);
    lv_obj_clear_flag(bg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);       /* 吃掉点击，防止穿透 */
    s_modal = bg;

    lv_obj_t *box = lv_obj_create(bg);
    lv_obj_set_size(box, w, h);
    lv_obj_center(box);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x1d1d1d), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(0x3a3a3a), 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_radius(box, 8, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    if (title) mk_label(box, 8, 5, title, F_SMALL, COL_DIM);
    return box;
}

static void modal_close(void)
{
    if (s_modal) { lv_obj_del(s_modal); s_modal = NULL; }
}

static void cb_modal_close(lv_event_t *e)
{
    (void)e;
    modal_close();
}

/* ---------------- 背光亮度（LEDC PWM，10%~100%，掉电记忆） ---------------- */

static void bright_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_UI, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "bright", (int32_t)s_bright);
    nvs_commit(h);
    nvs_close(h);
}

static void bright_load(void)
{
    s_bright = 100;
    nvs_handle_t h;
    if (nvs_open(NVS_NS_UI, NVS_READONLY, &h) == ESP_OK) {
        int32_t v = 100;
        if (nvs_get_i32(h, "bright", &v) == ESP_OK) s_bright = (int)v;
        nvs_close(h);
    }
    if (s_bright < BR_MIN) s_bright = BR_MIN;      /* 存坏了也不会黑屏 */
    if (s_bright > 100) s_bright = 100;
}

static void bright_apply(int v)
{
    if (v < BR_MIN) v = BR_MIN;
    if (v > 100) v = 100;
    s_bright = v;
    bsp_backlight_set(s_bright);
    if (s_br_lbl && lv_obj_is_valid(s_br_lbl)) {
        char b[8];
        snprintf(b, sizeof(b), "%d%%", s_bright);
        lv_label_set_text(s_br_lbl, b);
    }
}

static void br_slider_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    bright_apply((int)lv_slider_get_value(sl));
    /* 松手才落盘：拖动过程中不写 NVS，免得频繁擦写 */
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) bright_save();
}

static void br_preset_cb(lv_event_t *e)
{
    int v = (int)(intptr_t)lv_event_get_user_data(e);
    bright_apply(v);
    bright_save();
    if (s_br_slider && lv_obj_is_valid(s_br_slider)) {
        lv_slider_set_value(s_br_slider, v, LV_ANIM_OFF);
    }
}

static void open_modal_bright(void)
{
    static const int  preset[4] = {30, 60, 80, 100};
    static const char *ptxt[4]  = {"30%", "60%", "80%", "100%"};

    lv_obj_t *box = modal_begin(276, 140, "屏幕亮度");
    mk_btn(box, 224, 2, 46, 20, "关闭", F_SMALL, cb_modal_close, NULL);

    s_br_lbl = mk_label(box, 8, 24, "", F_BIG, COL_ACC);

    s_br_slider = lv_slider_create(box);
    lv_obj_t *sl = s_br_slider;
    lv_obj_set_pos(sl, 10, 58);
    lv_obj_set_size(sl, 256, 8);
    lv_obj_set_style_radius(sl, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, COL_BTN2, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(sl, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(sl, 4, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, COL_ACC, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(sl, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_bg_color(sl, COL_TXT, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 4, LV_PART_KNOB);
    lv_obj_set_style_border_width(sl, 0, LV_PART_KNOB);
    lv_obj_set_ext_click_area(sl, 10);            /* 手指点偏一点也能抓住 */
    lv_slider_set_range(sl, BR_MIN, 100);
    lv_slider_set_value(sl, s_bright, LV_ANIM_OFF);
    lv_obj_add_event_cb(sl, br_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl, br_slider_cb, LV_EVENT_RELEASED, NULL);

    for (int i = 0; i < 4; i++) {
        lv_obj_t *b = mk_btn(box, 8 + i * 66, 92, 58, 30, ptxt[i], F_BIG, br_preset_cb,
                             (void *)(intptr_t)preset[i]);
        if (preset[i] == s_bright) btn_style(b, COL_BTN2);
    }
    bright_apply(s_bright);        /* 同步标签 */
}

/* ---------------- 1. LOGO 启动页 ---------------- */

static void maybe_next_stage(void)
{
    if (s_stage != 0) return;                 /* 已经离开 LOGO 页就不要再跳 */
    if (s_time_ready) ui_password();           /* 严格 2 秒，书库扫描在后台继续 */
}

static void on_list_ready(void *arg)
{
    (void)arg;
    s_fcnt = 0;
    for (int i = 0; i < t_fcnt && i < LIB_MAX; i++) {
        memcpy(s_fname[i], t_fname[i], sizeof(s_fname[0]));
        s_fsize[i] = t_fsize[i];
        s_fcnt++;
    }
    s_list_ready = true;
    if (s_stage == 2) ui_files();              /* 正停在文件页：补刷一次列表 */
}

static void list_cb(const char *name, uint32_t size, void *ud)
{
    (void)ud;
    if (t_fcnt >= LIB_MAX) return;
    snprintf(t_fname[t_fcnt], sizeof(t_fname[0]), "%s", name);
    t_fsize[t_fcnt] = size;
    t_fcnt++;
}

static void load_task(void *arg)
{
    (void)arg;
    esp_err_t err = storage_init();
    if (err != ESP_OK) {
        /* 只有空白分区才格式化；已有书库挂载失败时绝不清盘 */
        if (storage_partition_blank()) {
            ESP_LOGW(TAG, "storage blank, format it");
            if (storage_format() != ESP_OK) ESP_LOGE(TAG, "format fail");
        } else {
            ESP_LOGE(TAG, "storage mount fail, keep data (no format)");
        }
    }
    t_fcnt = 0;
    storage_list_txt(list_cb, NULL);
    for (int i = 1; i < t_fcnt; i++) {          /* 按文件名插入排序 */
        char nm[sizeof(t_fname[0])];
        memcpy(nm, t_fname[i], sizeof(nm));
        uint32_t sz = t_fsize[i];
        int j = i - 1;
        while (j >= 0 && strcmp(t_fname[j], nm) > 0) {
            memcpy(t_fname[j + 1], t_fname[j], sizeof(t_fname[0]));
            t_fsize[j + 1] = t_fsize[j];
            j--;
        }
        memcpy(t_fname[j + 1], nm, sizeof(nm));
        t_fsize[j + 1] = sz;
    }
    ESP_LOGI(TAG, "found %d txt", t_fcnt);
    /* lv_async_call 会改 LVGL 内部的 async 链表，不能在别的任务里裸调 */
    if (lvgl_port_lock(0)) {
        lv_async_call(on_list_ready, NULL);
        lvgl_port_unlock();
    }
    vTaskDelete(NULL);
}

static void splash_timeout(lv_timer_t *t)
{
    lv_timer_del(t);
    s_time_ready = true;
    maybe_next_stage();
}

/* esp_lvgl_port 的刷屏是异步的：flush_cb 把像素丢给 SPI 就返回，真正的完成在
 * on_color_trans_done 回调里调 lv_disp_flush_ready。lv_refr_now() 返回时最后一条
 * 320×20 的传输可能还在空中，此时点亮背光就会提前露出半帧上一屏的内容。
 * 这里等 draw_buf->flushing 归零（最后一笔真的写进 GRAM 了）再开显示。 */
static void wait_flush_done(uint32_t timeout_ms)
{
    lv_disp_t *d = lv_disp_get_default();
    if (!d || !d->driver || !d->driver->draw_buf) return;
    uint32_t t0 = lv_tick_get();
    while (d->driver->draw_buf->flushing) {
        if (lv_tick_elaps(t0) >= timeout_ms) break;
        vTaskDelay(1);
    }
}

/* 第一帧完整刷进 GRAM 之后再开显示、点背光：LOGO 页和擦除自检页都走这里 */
static void first_frame_show(void)
{
    lv_refr_now(NULL);
    wait_flush_done(60);
    bsp_lcd_display_on();
    bsp_backlight_set(s_bright);          /* 用上次存的亮度，没有就是 100% */
}

static void ui_splash(void)
{
    lv_obj_t *s = scr_new();

    lv_obj_t *img = lv_img_create(s);
    lv_img_set_src(img, &logo_s3);
    lv_obj_align(img, LV_ALIGN_TOP_MID, 0, 22);

    lv_obj_t *l = mk_label(s, 0, 196, "正在加载…", F_BIG, COL_DIM);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 196);

    lv_obj_t *v = mk_label(s, 0, 220, FW_NAME " V" FW_VERSION, F_SMALL, lv_color_hex(0x555555));
    lv_obj_align(v, LV_ALIGN_TOP_MID, 0, 220);

    s_time_ready = false;
    s_list_ready = false;
    lv_timer_create(splash_timeout, 2000, NULL);

    /* 顺序很重要：先把 LOGO 页整帧刷进 GRAM（此时面板还是 DISPOFF），
     * 确认最后一笔 SPI 传输落地，再打开显示、点亮背光。
     * 这样上电后屏幕第一次亮起来看到的一定是这张 LOGO 页，
     * 不会先闪一屏未初始化的乱码。 */
    first_frame_show();
    xTaskCreatePinnedToCore(load_task, "load", 8192, NULL, 4, NULL, 1);

    /* 上次的销毁流程要是被中途打断（NVS wipe=1），现在才在后台接着擦：
     * LOGO 已经整帧进 GRAM、背光也亮了，擦除再占 flash 也不会让人以为死机。 */
    if (vault_wipe_flag_get()) vault_wipe_resume();
}

/* ---------------- 2. 密码 ---------------- */

static void pwd_dots_refresh(void)
{
    char b[PWD_LEN * 2 + 1];
    for (int i = 0; i < PWD_LEN; i++) {
        b[i * 2]     = (i < s_pwd_n) ? '*' : '-';
        b[i * 2 + 1] = ' ';
    }
    b[PWD_LEN * 2] = '\0';
    if (s_pwd_dots) lv_label_set_text(s_pwd_dots, b);
}

static void pwd_err_clear(lv_timer_t *t)
{
    lv_timer_del(t);
    if (t == s_pwd_timer) s_pwd_timer = NULL;
    if (!s_pwd_dots || !lv_obj_is_valid(s_pwd_dots)) return;
    lv_obj_set_style_text_color(s_pwd_dots, COL_ACC, 0);
    pwd_dots_refresh();
}

static void pwd_key_cb(lv_event_t *e)
{
    int d = (int)(intptr_t)lv_event_get_user_data(e);

    if (d == 10) {                       /* 清空 */
        s_pwd_n = 0;
        pwd_dots_refresh();
        return;
    }
    if (d == 11) {                       /* 删除 */
        if (s_pwd_n > 0) s_pwd_n--;
        pwd_dots_refresh();
        return;
    }
    if (s_pwd_n < PWD_LEN) {
        s_pwd[s_pwd_n++] = (char)('0' + d);
        pwd_dots_refresh();
    }
    if (s_pwd_n == PWD_LEN) {
        s_pwd[PWD_LEN] = '\0';

        /* 一组密码一个去处：阅读 / 小游戏 / 加密相册 */
        if (strcmp(s_pwd, PWD_READER) == 0) {
            ui_files();
            return;
        }
        if (strcmp(s_pwd, PWD_GAME) == 0) {
            game_open();
            return;
        }
        if (strcmp(s_pwd, PWD_VAULT) == 0) {
#if FEATURE_VAULT
            ui_vault_key();
            return;
#else
            /* main 分支：没有相册模块，只提示一句 */
            (void)ui_vault_key;      /* 本分支用不到，避免 -Wunused-function */
            s_pwd_n = 0;
            if (s_pwd_dots && lv_obj_is_valid(s_pwd_dots)) {
                lv_obj_set_style_text_color(s_pwd_dots, COL_DIM, 0);
                lv_label_set_text(s_pwd_dots, "本版本无相册");
                if (s_pwd_timer) lv_timer_del(s_pwd_timer);
                s_pwd_timer = lv_timer_create(pwd_err_clear, 900, NULL);
            }
            return;
#endif
        }

        s_pwd_n = 0;
        if (s_pwd_dots && lv_obj_is_valid(s_pwd_dots)) {
            /* 用同一行显示错误，不和密码圆点叠字 */
            lv_obj_set_style_text_color(s_pwd_dots, COL_ERR, 0);
            lv_label_set_text(s_pwd_dots, "密码错误");
            if (s_pwd_timer) lv_timer_del(s_pwd_timer);
            s_pwd_timer = lv_timer_create(pwd_err_clear, 900, NULL);
        } else {
            pwd_dots_refresh();
        }
    }
}

static void ui_password(void)
{
    s_stage = 1;
    lv_obj_t *s = scr_new();

    lv_obj_t *t = mk_label(s, 0, 6, "请输入密码", F_BIG, COL_TXT);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 6);

    s_pwd_dots = mk_label(s, 0, 32, "", F_BIG, COL_ACC);
    lv_obj_align(s_pwd_dots, LV_ALIGN_TOP_MID, 0, 32);

    s_pwd_n = 0;
    pwd_dots_refresh();

    const char *keys[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "清空", "0", "删除" };
    for (int i = 0; i < 12; i++) {
        int r = i / 3, c = i % 3;
        int x = 20 + c * 96;
        int y = 62 + r * 42;
        /* 0-8 → 数字 1-9；9 → 删除(10)；10 → 数字 0；11 → 确定(11) */
        int code = (i == 9) ? 10 : (i == 10) ? 0 : (i == 11) ? 11 : i + 1;
        mk_btn(s, x, y, 88, 36, keys[i], (i >= 9 ? F_SMALL : F_BIG),
               pwd_key_cb, (void *)(intptr_t)code);
    }
}

/* ---------------- 3. 文件列表 ---------------- */

static void file_item_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= s_fcnt) return;

    char path[STORAGE_PATH_MAX];
    snprintf(path, sizeof(path), STORAGE_ROOT "/%s", s_fname[i]);

    int cols = (s_px == FONT_BIG_PX) ? FONT_BIG_COLS : FONT_SMALL_COLS;
    int rows = (s_px == FONT_BIG_PX) ? FONT_BIG_ROWS : FONT_SMALL_ROWS;

    if (!reader_open(path, cols, rows)) {
        ESP_LOGE(TAG, "open book fail");
        return;
    }
    s_full = false;              /* 新书从带按钮的正常视图进入，避免全屏下找不到按钮 */

    /* 上次读到哪儿就回到哪儿；没记录才从头读 */
    uint32_t last = 0;
    if (progress_load(s_fname[i], &last) && last > 0 && (long)last < reader_size()) {
        reader_seek_offset(last);
    }
    reader_build();
}

static void ui_files(void)
{
    s_stage = 2;
    lv_obj_t *s = scr_new();
    modal_close();

    lv_obj_t *t = mk_label(s, 6, 4, "选择文件", F_SMALL, COL_DIM);
    (void)t;
    char cnt[16];
    snprintf(cnt, sizeof(cnt), "%d 本", s_fcnt);
    lv_obj_t *c = mk_label(s, 0, 4, cnt, F_SMALL, COL_DIM);
    lv_obj_align(c, LV_ALIGN_TOP_RIGHT, -6, 4);

    if (!s_list_ready) {
        lv_obj_t *em = mk_label(s, 0, 110, "正在扫描书库…", F_BIG, COL_DIM);
        lv_obj_align(em, LV_ALIGN_TOP_MID, 0, 110);
        return;
    }

    if (!storage_ready()) {
        lv_obj_t *em = mk_label(s, 0, 100, "书库挂载失败", F_BIG, COL_ERR);
        lv_obj_align(em, LV_ALIGN_TOP_MID, 0, 100);
        lv_obj_t *t2 = mk_label(s, 0, 126, "需要重新刷入 littlefs 书库镜像", F_SMALL, COL_DIM);
        lv_obj_align(t2, LV_ALIGN_TOP_MID, 0, 126);
        return;
    }

    if (s_fcnt == 0) {
        lv_obj_t *em = mk_label(s, 0, 110, "没有找到 txt 文件", F_BIG, COL_DIM);
        lv_obj_align(em, LV_ALIGN_TOP_MID, 0, 110);
        return;
    }

    lv_obj_t *list = lv_obj_create(s);
    lv_obj_set_pos(list, 0, 22);
    lv_obj_set_size(list, 320, 218);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 2, 0);
    lv_obj_set_style_pad_row(list, 4, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

    for (int i = 0; i < s_fcnt; i++) {
        lv_obj_t *b = lv_btn_create(list);
        lv_obj_set_size(b, 300, 46);
        btn_style(b, COL_PANEL);
        lv_obj_add_event_cb(b, file_item_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *nm = lv_label_create(b);
        lv_label_set_text(nm, s_fname[i]);
        lv_obj_set_style_text_font(nm, F_SMALL, 0);
        lv_obj_set_style_text_color(nm, COL_TXT, 0);
        lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
        lv_obj_set_width(nm, 288);
        lv_obj_set_pos(nm, 6, 3);

        char sz[32];
        if (s_fsize[i] >= 1024 * 1024)
            snprintf(sz, sizeof(sz), "%.1f MB", (double)s_fsize[i] / (1024.0 * 1024.0));
        else
            snprintf(sz, sizeof(sz), "%u KB", (unsigned)(s_fsize[i] / 1024));
        lv_obj_t *sl = lv_label_create(b);
        lv_label_set_text(sl, sz);
        lv_obj_set_style_text_font(sl, F_SMALL, 0);
        lv_obj_set_style_text_color(sl, COL_DIM, 0);
        lv_obj_set_pos(sl, 6, 24);
    }
}

/* ---------------- 4. 阅读 ---------------- */

static void grid_of(int px, int *cols, int *rows, int *lh)
{
    if (px == FONT_BIG_PX) {
        *cols = FONT_BIG_COLS; *rows = FONT_BIG_ROWS; *lh = FONT_BIG_LH;
    } else {
        *cols = FONT_SMALL_COLS; *rows = FONT_SMALL_ROWS; *lh = FONT_SMALL_LH;
    }
}

static void hdr_refresh(void)
{
    if (s_hdr_l) lv_label_set_text(s_hdr_l, reader_name());
    if (s_hdr_r) {
        char b[24];
        int pm = reader_permille();
        snprintf(b, sizeof(b), "%d.%d%%", pm / 10, pm % 10);
        /* 滚动时每个滚动事件都会走到这里，文字没变就别再 set（省一次重排 + 重绘）。
         * 比较对象必须是这个 label 现在的文字：以前用一个 static last 缓存，换书 /
         * 换字号 / 进出全屏时 label 是新建的（空字符串），只要百分比和缓存相同就被
         * 跳过，右上角百分比一直空着，直到翻页才出现。 */
        if (strcmp(b, lv_label_get_text(s_hdr_r)) != 0) lv_label_set_text(s_hdr_r, b);
    }
}

static void reader_show(void)
{
    if (s_mode == 1) {
        sc_load(reader_offset());
        hdr_refresh();
        return;
    }

    int n = reader_render(s_rbuf, sizeof(s_rbuf));
    lv_label_set_text(s_txt, (n > 0) ? s_rbuf : "");
    lv_obj_scroll_to(s_txt, 0, 0, LV_ANIM_OFF);
    hdr_refresh();
}

static void go_next(void)
{
    if (reader_next()) reader_show();
}

static void go_prev(void)
{
    if (reader_prev()) reader_show();
}

static void cb_gesture(lv_event_t *e)
{
    (void)e;
    lv_indev_t *in = lv_indev_get_act();
    /* lv_indev_get_gesture_dir() 内部不判空（8.3 的 lv_indev.c 直接 indev->proc...），
     * 事件不是由输入设备派发时 act 可能为 NULL，先挡一下，别让它直接崩 */
    if (!in) return;
    lv_dir_t d = lv_indev_get_gesture_dir(in);
    if (d == LV_DIR_TOP) go_next();
    else if (d == LV_DIR_BOTTOM) go_prev();
}

/* 全屏没有按钮，进全屏时给一句 2 秒就消失的提示，避免“不知道怎么退出去” */
static void full_tip_clear(lv_timer_t *t)
{
    lv_obj_t *l = (lv_obj_t *)t->user_data;
    lv_timer_del(t);
    /* 中途退出全屏会重建界面，提示条早被删掉；s_tip 一并在 scr_new 里清空，
     * 所以这里只删“还是自己那一条”的对象，绝不会误删重建后的同名控件 */
    if (l && l == s_tip) {
        s_tip = NULL;
        lv_obj_del(l);
    }
}

static void cb_long_press(lv_event_t *e)
{
    (void)e;
    if (!s_full) return;             /* 全屏时功能栏不可见，长按任意正文退全屏 */
    s_full = false;
    reader_build();
}

static void cb_text_click(lv_event_t *e)
{
    (void)e;
    lv_indev_t *in = lv_indev_get_act();
    lv_point_t p;
    lv_indev_get_point(in, &p);
    if (p.x < 160) go_prev();
    else go_next();
}

/* ---------------- 4b. 滚动模式（连续滚动） ---------------- */

/*
 * 正文放进一个上下可滚动的容器里，一次常驻 SC_MAX_LINES 行（约 30 屏）：
 *  - 滚到底部 → 从 s_sc_end 续载 3 屏；
 *  - 滚到顶部 → 从 s_sc_start 往前补 3 屏，并把滚动位置下移，画面不跳；
 *  - 行数超过上限 → 回收顶部若干行，内存恒定（约 60 KB PSRAM）。
 * 每行都记了文件偏移，所以百分比、书签都精确到行，切回整页模式也从当前行开始。
 */

static bool sc_mem(void)
{
    if (s_sc_buf) return true;

    s_sc_buf = heap_caps_malloc(SC_BUF_SZ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_sc_tmp = heap_caps_malloc(SC_TMP_SZ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_sc_lo  = heap_caps_malloc(SC_LO_MAX * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_tmp_lo = heap_caps_malloc(SC_LO_MAX * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_sc_buf) s_sc_buf = malloc(SC_BUF_SZ);
    if (!s_sc_tmp) s_sc_tmp = malloc(SC_TMP_SZ);
    if (!s_sc_lo)  s_sc_lo  = malloc(SC_LO_MAX * sizeof(uint32_t));
    if (!s_tmp_lo) s_tmp_lo = malloc(SC_LO_MAX * sizeof(uint32_t));
    if (!s_sc_buf || !s_sc_tmp || !s_sc_lo || !s_tmp_lo) {
        ESP_LOGE(TAG, "scroll buffer alloc fail");
        return false;
    }
    s_sc_buf[0] = '\0';
    return true;
}

/* 装载一段（进入滚动模式 / 跳转 / 换字号 / 切换模式都走这里） */
static void sc_load(uint32_t off)
{
    if (!s_view || !sc_mem()) return;

    s_sc_busy = true;
    s_sc_lines = 0;
    s_sc_start = off;
    s_sc_end   = off;

    uint32_t end = off;
    int n = reader_flow(off, SC_MAX_LINES, s_sc_buf, SC_BUF_SZ, s_sc_lo, SC_LO_MAX, &end);
    if (n > SC_LO_MAX) n = SC_LO_MAX;
    if (n < 0) n = 0;

    s_sc_lines = n;
    s_sc_end   = (n > 0) ? end : off;
    if (n == 0) s_sc_buf[0] = '\0';

    lv_label_set_text(s_txt, s_sc_buf);
    lv_obj_update_layout(s_view);
    lv_obj_scroll_to_y(s_view, 0, LV_ANIM_OFF);
    reader_mark(s_sc_start);
    s_sc_busy = false;
}

/* 丢掉顶部 k 行，*px 返回丢掉的像素高度 */
static int sc_drop_top(int k, int *px)
{
    if (k <= 0 || k >= s_sc_lines) return 0;

    int idx = 0, pos = 0;
    while (idx < k) {
        char *p = strchr(s_sc_buf + pos, '\n');
        if (!p) break;
        pos = (int)(p - s_sc_buf) + 1;
        idx++;
    }
    if (idx <= 0) return 0;

    size_t rest = strlen(s_sc_buf + pos);
    memmove(s_sc_buf, s_sc_buf + pos, rest + 1);
    memmove(s_sc_lo, s_sc_lo + idx, (size_t)(s_sc_lines - idx) * sizeof(uint32_t));
    s_sc_lines -= idx;
    s_sc_start = s_sc_lo[0];
    if (px) *px = idx * s_lh_cur;
    return idx;
}

/* 丢掉底部 k 行（向上补内容腾地方时用）。丢掉的下次还能从 s_sc_end 重新读到，不会丢内容 */
static int sc_drop_bottom(int k)
{
    if (k <= 0 || k >= s_sc_lines) return 0;
    int idx = s_sc_lines - k;
    int pos = 0, i = 0;
    while (i < idx) {
        char *p = strchr(s_sc_buf + pos, '\n');
        if (!p) break;
        pos = (int)(p - s_sc_buf) + 1;
        i++;
    }
    if (i < idx) return 0;
    s_sc_end = s_sc_lo[idx];
    s_sc_buf[pos] = '\0';
    s_sc_lines = idx;
    return k;
}

/* 向下续载 */
static void sc_append(void)
{
    long sz = reader_size();
    if (sz <= 0 || (long)s_sc_end + 1 >= sz) return;
    if (!sc_mem()) return;

    s_sc_busy = true;
    int top = lv_obj_get_scroll_top(s_view);
    int dropped_px = 0;

    if (s_sc_lines + s_sc_chunk > SC_MAX_LINES) sc_drop_top(s_sc_chunk, &dropped_px);

    uint32_t end = s_sc_end;
    int n = reader_flow(s_sc_end, s_sc_chunk, s_sc_tmp, SC_TMP_SZ, s_tmp_lo, SC_LO_MAX, &end);
    if (n <= 0 || n > SC_LO_MAX || end <= s_sc_end) {
        s_sc_busy = false;
        return;
    }

    size_t old = strlen(s_sc_buf);
    size_t add = strlen(s_sc_tmp);
    if (old + add + 1 >= SC_BUF_SZ || s_sc_lines + n > SC_MAX_LINES) {
        s_sc_busy = false;
        return;
    }

    memcpy(s_sc_buf + old, s_sc_tmp, add + 1);
    memcpy(s_sc_lo + s_sc_lines, s_tmp_lo, (size_t)n * sizeof(uint32_t));
    s_sc_lines += n;
    s_sc_end = end;

    lv_label_set_text(s_txt, s_sc_buf);
    lv_obj_update_layout(s_view);
    int keep = top - dropped_px;
    if (keep < 0) keep = 0;
    lv_obj_scroll_to_y(s_view, keep, LV_ANIM_OFF);
    s_sc_busy = false;
}

/* 向上补内容 */
static void sc_prepend(void)
{
    if (s_sc_start == 0) return;
    if (!sc_mem()) return;

    s_sc_busy = true;

    uint32_t p = reader_back_lines(s_sc_start, s_sc_chunk);
    /* 整段没有换行的极端文本，回退会落到 0，此时宁可不补也不能串内容 */
    if (p >= s_sc_start || (p == 0 && s_sc_start > 4096)) {
        s_sc_busy = false;
        return;
    }

    uint32_t end = p;
    int n = reader_flow(p, s_sc_chunk + s_rows_cur, s_sc_tmp, SC_TMP_SZ, s_tmp_lo, SC_LO_MAX, &end);
    if (n <= 0 || n > SC_LO_MAX) {
        s_sc_busy = false;
        return;
    }

    /* 只保留“起始偏移 < 当前段首行”的部分，和已有内容严丝合缝 */
    int take = 0;
    while (take < n && s_tmp_lo[take] < s_sc_start) take++;
    if (take <= 0) {
        s_sc_busy = false;
        return;
    }

    int cut = 0, idx = 0;
    while (idx < take) {
        char *q = strchr(s_sc_tmp + cut, '\n');
        if (!q) break;
        cut = (int)(q - s_sc_tmp) + 1;
        idx++;
    }
    if (cut <= 0 || idx < take) {
        s_sc_busy = false;
        return;
    }

    /* 常驻行数快满了：按“刚好够用 + 一点余量”裁掉底部（下次往下滚会重新读到，不丢内容）。
       以前固定裁 3 屏，装不下就直接放弃，导致在顶部一直补不进内容、等于卡死 */
    if (s_sc_lines + take > SC_MAX_LINES) {
        int need = s_sc_lines + take - SC_MAX_LINES + s_sc_chunk;
        if (need >= s_sc_lines) need = s_sc_lines - 1;
        sc_drop_bottom(need);
    }
    if (s_sc_lines + take > SC_MAX_LINES) {
        s_sc_busy = false;
        return;
    }

    int top = lv_obj_get_scroll_top(s_view);
    size_t old = strlen(s_sc_buf);
    if (old + (size_t)cut + 1 >= SC_BUF_SZ) {
        s_sc_busy = false;
        return;
    }

    memmove(s_sc_buf + cut, s_sc_buf, old + 1);
    memcpy(s_sc_buf, s_sc_tmp, (size_t)cut);
    memmove(s_sc_lo + take, s_sc_lo, (size_t)s_sc_lines * sizeof(uint32_t));
    memcpy(s_sc_lo, s_tmp_lo, (size_t)take * sizeof(uint32_t));
    s_sc_lines += take;
    s_sc_start = s_sc_lo[0];

    lv_label_set_text(s_txt, s_sc_buf);
    lv_obj_update_layout(s_view);
    lv_obj_scroll_to_y(s_view, top + take * s_lh_cur, LV_ANIM_OFF);
    s_sc_busy = false;
}

/* 用当前滚动位置同步“读到哪儿”（百分比、书签都用它） */
static void sc_update_pos(void)
{
    if (!s_view || s_sc_lines <= 0 || s_lh_cur <= 0) return;
    int top = lv_obj_get_scroll_top(s_view);
    int idx = top / s_lh_cur;
    if (idx < 0) idx = 0;
    if (idx >= s_sc_lines) idx = s_sc_lines - 1;
    reader_mark(s_sc_lo[idx]);
}

/* 续载放到定时器里做：LVGL 正在处理滚动事件时不动控件，避免重入 */
static void sc_task_cb(lv_timer_t *t)
{
    lv_timer_del(t);
    s_sc_timer = NULL;
    if (s_sc_busy || s_stage != 3 || !s_view || !s_txt) return;

    int lh = s_lh_cur;
    if (lv_obj_get_scroll_bottom(s_view) < lh * 2) sc_append();
    else if (lv_obj_get_scroll_top(s_view) < lh * 2) sc_prepend();
}

static void cb_view_scroll(lv_event_t *e)
{
    (void)e;
    if (s_sc_busy) return;

    sc_update_pos();
    hdr_refresh();
    if (!s_sc_timer) s_sc_timer = lv_timer_create(sc_task_cb, 20, NULL);
}

/* --- 弹窗：数字键盘（百分比跳转，支持一位小数，最小 0.1%） --- */

static char      s_num[8];
static int       s_num_n;

static void num_refresh(void)
{
    if (!s_num_lbl) return;
    if (s_num_n == 0) {
        lv_label_set_text(s_num_lbl, "--");
    } else {
        char b[12];
        snprintf(b, sizeof(b), "%s%%", s_num);
        lv_label_set_text(s_num_lbl, b);
    }
}

/* 输入规则：整数最多 3 位且不超过 100；只允许一个小数点；小数点后最多 1 位 */
static bool num_accept(char ch)
{
    if (s_num_n >= 6) return false;
    if (ch == '.') {
        if (s_num_n == 0) return false;
        if (strchr(s_num, '.') != NULL) return false;
        return true;
    }
    const char *dot = strchr(s_num, '.');
    if (dot) return (strlen(dot + 1) < 1);
    if (s_num_n >= 3) return false;
    char t[16];
    snprintf(t, sizeof(t), "%s%c", s_num, ch);
    return atoi(t) <= 100;
}

static void num_push(char ch)
{
    if (!num_accept(ch)) return;
    s_num[s_num_n++] = ch;
    s_num[s_num_n] = '\0';
    num_refresh();
}

static void num_key_cb(lv_event_t *e)
{
    int d = (int)(intptr_t)lv_event_get_user_data(e);
    if (d == 10) {                     /* 删除 */
        if (s_num_n > 0) s_num[--s_num_n] = '\0';
        num_refresh();
        return;
    }
    if (d == 11) return;               /* 确定，单独处理 */
    if (d == 12) { num_push('.'); return; }
    num_push((char)('0' + d));
}

static void num_ok_cb(lv_event_t *e)
{
    (void)e;
    double v = (s_num_n > 0) ? atof(s_num) : 1.0;
    if (v < 0.1) v = 0.1;
    if (v > 100.0) v = 100.0;
    int pm = (int)(v * 10.0 + 0.5);    /* 千分比，0.1% 精度 */
    if (pm < 1) pm = 1;
    if (pm > 1000) pm = 1000;
    modal_close();
    reader_seek_permille(pm);
    reader_show();
}

static void open_modal_jump(void)
{
    /* 3 列 × 4 行：1-9 / 「.」「0」「删除」，底部整条「确定」 */
    static const char *keys[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", ".", "0", "删除" };

    lv_obj_t *box = modal_begin(292, 232, "跳转到百分比（0.1-100.0）");

    mk_btn(box, 240, 2, 46, 20, "取消", F_SMALL, cb_modal_close, NULL);

    s_num_n = 0;
    s_num[0] = '\0';

    s_num_lbl = mk_label(box, 0, 24, "--", F_BIG, COL_ACC);
    lv_obj_set_width(s_num_lbl, 292);
    lv_obj_set_style_text_align(s_num_lbl, LV_TEXT_ALIGN_CENTER, 0);

    for (int i = 0; i < 12; i++) {
        int r = i / 3, c = i % 3;
        int x = 8 + c * 94;
        int y = 48 + r * 38;
        /* 0-8 → 1-9；9 → 小数点(12)；10 → 0；11 → 删除(10) */
        int code = (i == 9) ? 12 : (i == 10) ? 0 : (i == 11) ? 10 : i + 1;
        mk_btn(box, x, y, 88, 32, keys[i], F_BIG, num_key_cb, (void *)(intptr_t)code);
    }

    lv_obj_t *ok = mk_btn(box, 8, 202, 276, 26, "确定", F_BIG, num_ok_cb, NULL);
    btn_style(ok, COL_ACC);

    num_refresh();
}

/* --- 弹窗：书签 --- */

static void bm_add_cb(lv_event_t *e)
{
    (void)e;
    bool added = bookmark_add(reader_name(), reader_offset(), (uint16_t)reader_permille());
    ESP_LOGI(TAG, "bookmark add %d", added ? 1 : 0);
    open_modal_bookmark();     /* 刷新列表 */
}

static void bm_item_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    char nm[BM_NAME_LEN];
    uint32_t off;
    uint16_t pct;
    if (!bookmark_get(i, nm, sizeof(nm), &off, &pct)) return;
    if (!bookmark_name_eq(nm, reader_name())) return;  /* 别的书的书签，只展示 */
    modal_close();
    if (reader_seek_offset(off)) reader_show();
}

static void bm_del_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    bookmark_del(i);
    open_modal_bookmark();     /* 删完刷新列表 */
}

static void open_modal_bookmark(void)
{
    lv_obj_t *box = modal_begin(300, 222, "书签");

    mk_btn(box, 232, 2, 62, 20, "关闭", F_SMALL, cb_modal_close, NULL);
    mk_btn(box, 8, 26, 140, 26, "+ 当前位置", F_SMALL, bm_add_cb, NULL);

    lv_obj_t *list = lv_obj_create(box);
    lv_obj_set_pos(list, 6, 58);
    lv_obj_set_size(list, 288, 158);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 3, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

    int n = bookmark_count();
    if (n == 0) {
        lv_obj_t *em = lv_label_create(list);
        lv_label_set_text(em, "还没有书签");
        lv_obj_set_style_text_font(em, F_SMALL, 0);
        lv_obj_set_style_text_color(em, COL_DIM, 0);
        return;
    }

    for (int i = 0; i < n; i++) {
        char nm[BM_NAME_LEN];
        uint32_t off;
        uint16_t pct;
        if (!bookmark_get(i, nm, sizeof(nm), &off, &pct)) continue;
        bool same = bookmark_name_eq(nm, reader_name());

        /* 一行 = 书签本体（点击跳转） + 右侧「删」按钮，删按钮在父容器里另放一个按钮 */
        lv_obj_t *row = lv_obj_create(list);
        lv_obj_set_size(row, 284, 30);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *b = lv_btn_create(row);
        lv_obj_set_pos(b, 0, 0);
        lv_obj_set_size(b, 240, 30);
        btn_style(b, same ? COL_BTN2 : COL_PANEL);
        if (same) lv_obj_add_event_cb(b, bm_item_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        char txt[96];
        snprintf(txt, sizeof(txt), "%u.%u%%  %s", (unsigned)(pct / 10), (unsigned)(pct % 10), nm);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, txt);
        lv_obj_set_style_text_font(l, F_SMALL, 0);
        lv_obj_set_style_text_color(l, same ? COL_TXT : COL_DIM, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, 228);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 6, 0);

        lv_obj_t *d = mk_btn(row, 244, 1, 40, 28, "删", F_BIG, bm_del_cb, (void *)(intptr_t)i);
        btn_style(d, lv_color_hex(0x5a2a2a));
    }
}

/* --- 弹窗：字号（按百分比的字库档位选择，掉电记忆） --- */

/* 阅读方式也掉电记忆：以前只记字号和位置，重开书又被拉回整页，得重新点一次 */
static void view_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_UI, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "view", (int32_t)s_mode);
    nvs_commit(h);
    nvs_close(h);
}

static void view_load(void)
{
    s_mode = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS_UI, NVS_READONLY, &h) == ESP_OK) {
        int32_t v = 0;
        if (nvs_get_i32(h, "view", &v) == ESP_OK && (v == 0 || v == 1)) s_mode = (int)v;
        nvs_close(h);
    }
}

static void font_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_UI, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "font", (int32_t)s_px);
    nvs_commit(h);
    nvs_close(h);
}

static void font_load(void)
{
    s_px = FONT_BIG_PX;
    nvs_handle_t h;
    if (nvs_open(NVS_NS_UI, NVS_READONLY, &h) == ESP_OK) {
        int32_t v = FONT_BIG_PX;
        if (nvs_get_i32(h, "font", &v) == ESP_OK &&
            (v == FONT_BIG_PX || v == FONT_SMALL_PX)) {
            s_px = (int)v;
        }
        nvs_close(h);
    }
}

static void font_set(int px)
{
    if (px != FONT_BIG_PX && px != FONT_SMALL_PX) px = FONT_BIG_PX;
    modal_close();
    if (px == s_px) return;
    s_px = px;
    font_save();
    int cols, rows, lh;
    grid_of(s_px, &cols, &rows, &lh);
    reader_set_grid(cols, rows);
    reader_build();
}

static void font_opt_cb(lv_event_t *e)
{
    font_set((int)(intptr_t)lv_event_get_user_data(e));
}

static void open_modal_font(void)
{
    lv_obj_t *box = modal_begin(248, 146, "字号");

    mk_btn(box, 196, 2, 46, 20, "关闭", F_SMALL, cb_modal_close, NULL);

    lv_obj_t *b1 = mk_btn(box, 10, 30, 228, 46, "100%  16 像素", F_BIG, font_opt_cb,
                          (void *)(intptr_t)FONT_BIG_PX);
    lv_obj_t *b2 = mk_btn(box, 10, 82, 228, 46, "75%  12 像素", F_BIG, font_opt_cb,
                          (void *)(intptr_t)FONT_SMALL_PX);
    if (s_px == FONT_BIG_PX) btn_style(b1, COL_ACC);
    else btn_style(b2, COL_ACC);
}

/* --- 功能栏按钮 --- */

static void cb_font(lv_event_t *e)
{
    (void)e;
    open_modal_font();
}

static void cb_full(lv_event_t *e)
{
    (void)e;
    s_full = !s_full;
    reader_build();
}

static void cb_bm(lv_event_t *e)
{
    (void)e;
    if (s_mode == 1 && s_view) sc_update_pos();   /* 滚动模式下先同步到当前行再存书签 */
    open_modal_bookmark();
}

static void cb_jump(lv_event_t *e)
{
    (void)e;
    open_modal_jump();
}

static void cb_back(lv_event_t *e)
{
    (void)e;
    if (s_mode == 1 && s_view) sc_update_pos();   /* 滚动模式先同步到当前行 */
    modal_close();
    progress_save(reader_name(), reader_offset());/* 记住这本书读到哪儿 */
    s_sc_lines = 0;          /* 丢掉滚动段，避免下次进书串内容 */
    s_sc_start = s_sc_end = 0;
    reader_close();
    s_view = NULL;
    s_txt = NULL;
    ui_files();
}

static void cb_mode(lv_event_t *e)
{
    (void)e;
    if (s_mode == 1 && s_view) sc_update_pos();   /* 切走前先记住读到哪一行 */
    s_mode = s_mode ? 0 : 1;
    view_save();                                  /* 记住这次选的阅读方式 */
    reader_build();
}

static void cb_bright(lv_event_t *e)
{
    (void)e;
    open_modal_bright();
}

static void reader_build(void)
{
    /* 重建前先把滚动位置同步回阅读引擎，保证换字号/全屏/换模式不丢进度 */
    if (s_mode == 1 && s_view && s_txt) sc_update_pos();
    modal_close();               /* 清屏会连弹窗一起删掉，先让指针失效 */
    s_view = NULL;

    s_stage = 3;
    lv_obj_t *s = scr_new();

    int cols, rows, lh;
    grid_of(s_px, &cols, &rows, &lh);
    s_lh_cur = lh;
    s_rows_cur = rows;
    s_sc_chunk = rows * 3;

    int tw = cols * s_px;
    int th = rows * lh;

    /* 顶部状态：书名 + 百分比。翻页按钮已去掉（点左右半屏和上下滑动都能翻），
       书名因此可以占满到百分比左边，不再被两个小按钮挤成半截 */
    s_hdr_l = mk_label(s, 2, 3, "", F_SMALL, COL_DIM);
    lv_obj_set_width(s_hdr_l, 268);
    lv_label_set_long_mode(s_hdr_l, LV_LABEL_LONG_DOT);
    s_hdr_r = mk_label(s, 0, 3, "", F_SMALL, COL_DIM);
    lv_obj_align(s_hdr_r, LV_ALIGN_TOP_RIGHT, -2, 3);

    /* 左侧功能栏：7 个按钮，42×58（46 太短，两个字挤在窄条里容易点错）。
       7×(58+4) = 434 px 远超 216 px 可视区，所以在栏内上下滑动找按钮；
       滚动条关掉，44 px 栏宽一像素都不浪费 */
    s_strip = lv_obj_create(s);
    lv_obj_set_pos(s_strip, 0, 24);
    lv_obj_set_size(s_strip, RD_STRIP_W, 216);
    lv_obj_set_style_bg_opa(s_strip, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_strip, 0, 0);
    lv_obj_set_style_pad_all(s_strip, 1, 0);
    lv_obj_set_style_pad_row(s_strip, 4, 0);
    lv_obj_set_flex_flow(s_strip, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_strip, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_strip, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_strip, LV_OBJ_FLAG_SCROLL_ELASTIC);

    /* 顺序按用得多的在前：书签 / 跳转 / 字号 / 阅读方式 / 全屏 / 亮度 / 返回 */
    mk_btn(s_strip, 0, 0, 42, 58, "书签", F_BIG, cb_bm, NULL);
    mk_btn(s_strip, 0, 0, 42, 58, "跳转", F_BIG, cb_jump, NULL);
    mk_btn(s_strip, 0, 0, 42, 58, "字号", F_BIG, cb_font, NULL);

    lv_obj_t *mb = mk_btn(s_strip, 0, 0, 42, 58, "", F_BIG, cb_mode, NULL);
    s_mode_lbl = lv_label_create(mb);
    lv_label_set_text(s_mode_lbl, s_mode ? "滚动" : "翻页");
    lv_obj_set_style_text_font(s_mode_lbl, F_BIG, 0);
    lv_obj_set_style_text_color(s_mode_lbl, COL_TXT, 0);
    lv_obj_center(s_mode_lbl);

    mk_btn(s_strip, 0, 0, 42, 58, "全屏", F_BIG, cb_full, NULL);
    mk_btn(s_strip, 0, 0, 42, 58, "亮度", F_BIG, cb_bright, NULL);
    mk_btn(s_strip, 0, 0, 42, 58, "返回", F_BIG, cb_back, NULL);

    if (s_mode == 1) {
        /* 滚动模式：容器负责滚动，文本在容器里连续排布 */
        int vx = s_full ? 0 : RD_STRIP_W;
        int vy = s_full ? 0 : 24;                      /* 全屏铺满，顶上不再留空带 */
        int vw = s_full ? BSP_LCD_H_RES : RD_TEXT_W;
        int vh = s_full ? BSP_LCD_V_RES : RD_TEXT_H;

        s_view = lv_obj_create(s);
        lv_obj_set_pos(s_view, vx, vy);
        lv_obj_set_size(s_view, vw, vh);
        lv_obj_set_style_bg_opa(s_view, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_view, 0, 0);
        lv_obj_set_style_radius(s_view, 0, 0);
        lv_obj_set_style_pad_all(s_view, 0, 0);
        lv_obj_set_scroll_dir(s_view, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(s_view, LV_SCROLLBAR_MODE_OFF);
        lv_obj_clear_flag(s_view, LV_OBJ_FLAG_SCROLL_ELASTIC);
        lv_obj_add_event_cb(s_view, cb_view_scroll, LV_EVENT_SCROLL, NULL);
        lv_obj_add_event_cb(s_view, cb_long_press, LV_EVENT_LONG_PRESSED, NULL);

        s_txt = lv_label_create(s_view);
        lv_obj_set_style_text_font(s_txt, (s_px == FONT_BIG_PX) ? F_BIG : F_SMALL, 0);
        lv_obj_set_style_text_color(s_txt, COL_TXT, 0);
        lv_obj_set_style_text_line_space(s_txt, 0, 0);
        lv_obj_set_style_text_letter_space(s_txt, 0, 0);
        lv_obj_set_style_pad_all(s_txt, 0, 0);
        lv_label_set_long_mode(s_txt, LV_LABEL_LONG_WRAP);
        lv_obj_set_size(s_txt, tw, LV_SIZE_CONTENT);
        /* 全屏贴左：17 字 = 272 px，屏宽 320，右侧 48 px 空档正好放百分比，不压字 */
        lv_obj_set_pos(s_txt, s_full ? 0 : (RD_TEXT_W - tw) / 2, 0);
        lv_obj_clear_flag(s_txt, LV_OBJ_FLAG_SCROLLABLE);
    } else {
        /* 整页模式：文字直接放屏幕上，滑动/点击翻页 */
        s_txt = lv_label_create(s);
        lv_obj_set_style_text_font(s_txt, (s_px == FONT_BIG_PX) ? F_BIG : F_SMALL, 0);
        lv_obj_set_style_text_color(s_txt, COL_TXT, 0);
        lv_obj_set_style_text_line_space(s_txt, 0, 0);
        lv_obj_set_style_text_letter_space(s_txt, 0, 0);
        lv_obj_set_style_pad_all(s_txt, 0, 0);
        lv_label_set_long_mode(s_txt, LV_LABEL_LONG_WRAP);
        lv_obj_set_size(s_txt, tw, th);
        if (s_full)
            lv_obj_set_pos(s_txt, 0,
                           (BSP_LCD_V_RES - th) / 2);              /* 全屏铺满：贴左、上下居中，右侧留白给百分比 */
        else
            lv_obj_set_pos(s_txt, RD_STRIP_W + (RD_TEXT_W - tw) / 2, 24 + (RD_TEXT_H - th) / 2);
        lv_obj_add_flag(s_txt, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_txt, cb_gesture, LV_EVENT_GESTURE, NULL);
        lv_obj_add_event_cb(s_txt, cb_text_click, LV_EVENT_SHORT_CLICKED, NULL);
        lv_obj_add_event_cb(s_txt, cb_long_press, LV_EVENT_LONG_PRESSED, NULL);
    }

    if (s_full) {
        lv_obj_add_flag(s_hdr_l, LV_OBJ_FLAG_HIDDEN);   /* 书名让位，百分比留着 */
        lv_obj_add_flag(s_strip, LV_OBJ_FLAG_HIDDEN);

        /* 全屏不放按钮：进来给一句 2.5 秒就消失的提示，之后长按正文退出 */
        lv_obj_t *tip = mk_label(s, 2, BSP_LCD_V_RES - 18, "长按正文可退出全屏", F_SMALL,
                                 lv_color_hex(0xE6E6E6));
        lv_obj_set_style_bg_color(tip, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(tip, LV_OPA_60, 0);
        lv_obj_set_style_pad_left(tip, 4, 0);
        lv_obj_set_style_pad_right(tip, 4, 0);
        lv_obj_set_style_pad_top(tip, 2, 0);
        lv_obj_set_style_pad_bottom(tip, 2, 0);
        lv_obj_set_style_radius(tip, 4, 0);
        s_tip = tip;
        lv_timer_create(full_tip_clear, 2500, tip);
    }

    reader_show();
}

/* ---------------- 4. 加密相册：字母密钥 ---------------- */

static void lk_dots_refresh(void)
{
    char b[VAULT_KEY_MAX * 2 + 1];
    for (int i = 0; i < VAULT_KEY_MAX; i++) {
        b[i * 2]     = (i < s_lk_n) ? '*' : '_';
        b[i * 2 + 1] = ' ';
    }
    b[VAULT_KEY_MAX * 2] = '\0';
    if (s_lk_dots) lv_label_set_text(s_lk_dots, b);
}

static void lk_set_msg(const char *t, lv_color_t c)
{
    if (!s_lk_msg) return;
    lv_obj_set_style_text_color(s_lk_msg, c, 0);
    lv_label_set_text(s_lk_msg, t);
}

/* 记下“最后一次输错的密钥”：相册销毁后，只有再输入这一串才显示测试页 */
#define NVS_KEY_BADPW "lkbad"

static void wrongpw_save(const char *k)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_UI, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, NVS_KEY_BADPW, k);
    nvs_commit(h);
    nvs_close(h);
}

static bool wrongpw_eq(const char *k)
{
    nvs_handle_t h;
    char b[VAULT_KEY_MAX + 1];
    size_t len = sizeof(b);
    bool hit = false;
    if (nvs_open(NVS_NS_UI, NVS_READONLY, &h) != ESP_OK) return false;
    if (nvs_get_str(h, NVS_KEY_BADPW, b, &len) == ESP_OK) hit = (strcmp(b, k) == 0);
    nvs_close(h);
    return hit;
}

/* 提交密钥：固件里没有正确答案可比，能不能解开只取决于密文本身 */
static void vault_try(void)
{
    if (s_lk_n < 4) {
        lk_set_msg("密钥至少 4 个字母", COL_DIM);
        return;
    }
    s_lk_pw[s_lk_n] = '\0';

    if (!vault_has_data()) {
        /* 相册已被擦除：只有当初输错的那串密钥能进“测试”页 */
        bool hit = wrongpw_eq(s_lk_pw);
        memset(s_lk_pw, 0, sizeof(s_lk_pw));
        s_lk_n = 0;
        lk_dots_refresh();
        if (hit) ui_test_result();               /* 输对＝当初那串错密钥，进测试页 */
        else lk_set_msg("密钥错误", COL_ERR);     /* 输别的：只显示错误，停在密钥页 */
        return;
    }

    lk_set_msg("正在校验…", COL_DIM);
    lv_refr_now(NULL);                    /* PBKDF2 要跑一两百毫秒，先把这句话刷上去 */

    char tried[VAULT_KEY_MAX + 1];        /* 先把这次输入的密钥留一份，清零后还要用 */
    memcpy(tried, s_lk_pw, sizeof(tried));

    bool ok = vault_unlock(s_lk_pw);

    memset(s_lk_pw, 0, sizeof(s_lk_pw));
    s_lk_n = 0;
    lk_dots_refresh();

    if (ok) {
        memset(tried, 0, sizeof(tried));
        s_lk_fail = 0;
        ui_vault_view();
        return;
    }

    if (vault_wrong_device()) {
        /* 头部声明绑定在别的机器上：钥匙根本不用对，也不该把别人的相册擦掉 */
        memset(tried, 0, sizeof(tried));
        lk_set_msg("该相册属于另一台设备", COL_ERR);
        return;
    }

    s_lk_fail++;
    if (s_lk_fail >= 2) {
        wrongpw_save(tried);              /* 记下这串错密钥，销毁后用它进测试页 */
        memset(tried, 0, sizeof(tried));
        ui_wipe();                        /* 第二次错，直接进销毁流程 */
        return;
    }
    memset(tried, 0, sizeof(tried));
    lk_set_msg("密钥错误", COL_ERR);          /* 第一次错只提示错误，不报 1/2 */
}

static void lk_key_cb(lv_event_t *e)
{
    int k = (int)(intptr_t)lv_event_get_user_data(e);

    if (k == 26) {                        /* 删除 */
        if (s_lk_n > 0) s_lk_n--;
        lk_dots_refresh();
        lk_set_msg("", COL_DIM);
        return;
    }
    if (k == 27) {                        /* 确认 */
        vault_try();
        return;
    }
    if (s_lk_n < VAULT_KEY_MAX) {
        s_lk_pw[s_lk_n++] = (char)('A' + k);
        lk_dots_refresh();
        lk_set_msg("", COL_DIM);
    }
}

static void ui_vault_key(void)
{
    s_stage = 4;
    lv_obj_t *s = scr_new();

    lv_obj_t *t = mk_label(s, 0, 2, "加密相册 · 字母密钥", F_SMALL, COL_DIM);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 2);

    s_lk_dots = mk_label(s, 0, 20, "", F_BIG, COL_ACC);
    lv_obj_align(s_lk_dots, LV_ALIGN_TOP_MID, 0, 20);

    s_lk_msg = mk_label(s, 0, 44, "", F_SMALL, COL_DIM);
    lv_obj_align(s_lk_msg, LV_ALIGN_TOP_MID, 0, 44);

    /* 相册被擦除后也不再提前提示：直接让用户输，输错才显示“密钥错误” */
    s_lk_n = 0;
    lk_dots_refresh();

    for (int i = 0; i < 26; i++) {
        int r = i / 7, c = i % 7;
        char txt[2] = { (char)('A' + i), '\0' };
        mk_btn(s, 7 + c * 44, 60 + r * 33, 42, 30, txt, F_BIG,
               lk_key_cb, (void *)(intptr_t)i);
    }
    /* 最后一行：V W X Y Z 删除 确认 */
    mk_btn(s, 7 + 5 * 44, 60 + 3 * 33, 42, 30, "删除", F_SMALL, lk_key_cb, (void *)(intptr_t)26);

    lv_obj_t *okb = mk_btn(s, 7 + 6 * 44, 60 + 3 * 33, 42, 30, "确认", F_SMALL, lk_key_cb, (void *)(intptr_t)27);
    lv_obj_set_style_bg_color(okb, COL_ACC, 0);

    /* 返回密码页：否则输错一次就再也退不出去，只能断电。
     * 注意不回退 s_lk_fail —— 出去再进来仍然算同一次会话，两次错照样销毁 */
    lv_obj_t *bk = mk_btn(s, 90, 198, 140, 30, "返回", F_SMALL, cb_vback, NULL);
    lv_obj_set_style_bg_opa(bk, LV_OPA_60, 0);
}

/* ---------------- 5. 加密相册：看图 ----------------
 * 源图是压缩过的 JPEG（通常 640×480），先解成 RGB565，再按 zoom 采到 320×240 的显示缓冲：
 *   1×  整张铺满（640→320 走 2×2 盒式平均）
 *   2×  取源图中 320×240 的一块放大
 *   3×  取源图中约 214×160 的一块放大
 * 双击在 1× → 2× → 3× → 1× 之间循环，并以双击点为锚；放大后按住拖动平移；
 * 1× 时左右滑切换上一张/下一张；长按返回密码页。 */

#define VW 320
#define VH 240

static void vault_render(void)
{
    if (!s_vsrc || !s_vshow || s_vw <= 0 || s_vh <= 0) return;

    int vw = s_vw / s_vzoom;          /* 可见源窗口 */
    int vh = s_vh / s_vzoom;
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;
    if (vw > s_vw) vw = s_vw;
    if (vh > s_vh) vh = s_vh;

    if (s_vox < 0) s_vox = 0;
    if (s_voy < 0) s_voy = 0;
    if (s_vox > s_vw - vw) s_vox = s_vw - vw;
    if (s_voy > s_vh - vh) s_voy = s_vh - vh;

    uint16_t *dst = (uint16_t *)s_vshow;
    const uint16_t *src = (const uint16_t *)s_vsrc;

    if (s_vzoom == 1 && s_vw == VW * 2 && s_vh == VH * 2) {
        /* 640×480 → 320×240：2×2 盒式平均。76,800 像素，S3 上约 3 ms */
        for (int y = 0; y < VH; y++) {
            const uint16_t *r0 = src + (size_t)(y * 2) * s_vw;
            const uint16_t *r1 = r0 + s_vw;
            uint16_t *d = dst + (size_t)y * VW;
            for (int x = 0; x < VW; x++) {
                uint32_t a = r0[2 * x], b = r0[2 * x + 1];
                uint32_t c = r1[2 * x], e = r1[2 * x + 1];
                uint32_t r = ((a >> 11 & 0x1Fu) + (b >> 11 & 0x1Fu) +
                              (c >> 11 & 0x1Fu) + (e >> 11 & 0x1Fu)) >> 2;
                uint32_t g = ((a >> 5 & 0x3Fu) + (b >> 5 & 0x3Fu) +
                              (c >> 5 & 0x3Fu) + (e >> 5 & 0x3Fu)) >> 2;
                uint32_t b2 = ((a & 0x1Fu) + (b & 0x1Fu) + (c & 0x1Fu) + (e & 0x1Fu)) >> 2;
                uint16_t v = (uint16_t)((r << 11) | (g << 5) | b2);
                d[x] = (uint16_t)((v >> 8) | (v << 8));   /* LV_COLOR_16_SWAP=y：高字节在前 */
            }
        }
    } else {
        /* 通用路径：最近邻（放大时就是它，不做插值，边缘更利落） */
        for (int y = 0; y < VH; y++) {
            int sy = s_voy + (int)((int64_t)y * vh / VH);
            if (sy >= s_vh) sy = s_vh - 1;
            const uint16_t *row = src + (size_t)sy * s_vw;
            uint16_t *d = dst + (size_t)y * VW;
            for (int x = 0; x < VW; x++) {
                int sx = s_vox + (int)((int64_t)x * vw / VW);
                if (sx >= s_vw) sx = s_vw - 1;
                uint16_t v = row[sx];
                d[x] = (uint16_t)((v >> 8) | (v << 8));   /* 同上，输出高字节在前 */
            }
        }
    }
    if (s_vimg) lv_obj_invalidate(s_vimg);
}

static void vault_zoom_refresh(void)
{
    if (!s_vzoom_lbl) return;
    char b[8];
    snprintf(b, sizeof(b), "%dX", s_vzoom);
    lv_label_set_text(s_vzoom_lbl, b);
}

static void vault_set_zoom(int z, int px, int py)
{
    if (z < 1) z = 1;
    if (z > 3) z = 3;

    /* 记下触摸点对应的源图坐标，换 zoom 后让它还留在指下 */
    int vw = s_vw / s_vzoom, vh = s_vh / s_vzoom;
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;
    int sx = s_vox + (int)((int64_t)px * vw / VW);
    int sy = s_voy + (int)((int64_t)py * vh / VH);

    s_vzoom = z;
    if (z == 1) {
        s_vox = 0;
        s_voy = 0;
    } else {
        vw = s_vw / z;
        vh = s_vh / z;
        s_vox = sx - (int)((int64_t)px * vw / VW);
        s_voy = sy - (int)((int64_t)py * vh / VH);
    }
    vault_render();
    vault_zoom_refresh();
}

static void vault_show(int i);

static void vault_ev(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_get_act();
    lv_point_t p = { 0, 0 };
    if (indev) lv_indev_get_point(indev, &p);

    if (c == LV_EVENT_PRESSED) {
        s_vp0 = p;
        s_vsx0 = s_vox;
        s_vsy0 = s_voy;
        s_vdrag = false;
        return;
    }

    if (c == LV_EVENT_PRESSING) {
        int dx = p.x - s_vp0.x, dy = p.y - s_vp0.y;
        if (dx > 6 || dx < -6 || dy > 6 || dy < -6) s_vdrag = true;
        if (s_vdrag && s_vzoom > 1) {
            int vw = s_vw / s_vzoom, vh = s_vh / s_vzoom;
            if (vw < 1) vw = 1;
            if (vh < 1) vh = 1;
            s_vox = s_vsx0 - (int)((int64_t)dx * vw / VW);
            s_voy = s_vsy0 - (int)((int64_t)dy * vh / VH);
            vault_render();
        }
        return;
    }

    if (c == LV_EVENT_RELEASED) {
        int dx = p.x - s_vp0.x, dy = p.y - s_vp0.y;
        if (!s_vdrag) {
            uint32_t now = lv_tick_get();
            bool near = (p.x - s_vtap_x) <= 40 && (s_vtap_x - p.x) <= 40 &&
                        (p.y - s_vtap_y) <= 40 && (s_vtap_y - p.y) <= 40;
            if (s_vtap_t && (now - s_vtap_t) < 380 && near) {
                int z = s_vzoom + 1;
                if (z > 3) z = 1;
                vault_set_zoom(z, p.x, p.y);
                s_vtap_t = 0;
            } else {
                s_vtap_t = now ? now : 1;
                s_vtap_x = p.x;
                s_vtap_y = p.y;
            }
        } else if (s_vzoom == 1 && (dx < -70 || dx > 70) && dy < 70 && dy > -70) {
            /* 1× 时左右滑切换：往左滑看下一张 */
            vault_show(dx < 0 ? s_vidx + 1 : s_vidx - 1);
        }
        return;
    }

    if (c == LV_EVENT_LONG_PRESSED) {
        if (!s_vdrag && s_vzoom == 1) ui_goto_password();
    }
}

static void vault_show(int i)
{
    int n = vault_count();
    if (n <= 0 || !s_vimg) return;

    if (i < 0) i = 0;
    if (i >= n) i = n - 1;
    s_vidx = i;

    if (s_vsrc) { vault_free(s_vsrc); s_vsrc = NULL; }

    if (s_vmsg) {
        lv_obj_clear_flag(s_vmsg, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_vmsg, "解密中…");
    }
    lv_refr_now(NULL);

    int w = 0, h = 0;
    s_vsrc = vault_image(i, &w, &h);
    if (!s_vsrc) {
        if (s_vmsg) lv_label_set_text(s_vmsg, "这张解不开");
        return;
    }
    s_vw = w;
    s_vh = h;

    if (s_vmsg) lv_obj_add_flag(s_vmsg, LV_OBJ_FLAG_HIDDEN);

    s_vzoom = 1;
    s_vox = s_voy = 0;
    s_vtap_t = 0;
    vault_render();
    vault_zoom_refresh();

    if (s_vcnt) {
        char b[24];
        snprintf(b, sizeof(b), "%d/%d", i + 1, n);
        lv_label_set_text(s_vcnt, b);
    }
    if (s_vhint) lv_obj_add_flag(s_vhint, LV_OBJ_FLAG_HIDDEN);
}

static void cb_vback(lv_event_t *e) { (void)e; ui_goto_password(); }

static void vault_hint_timer(lv_timer_t *t)
{
    lv_obj_t *o = (lv_obj_t *)t->user_data;
    if (o == s_vhint) {
        if (o) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
    lv_timer_del(t);
}

static void ui_vault_view(void)
{
    s_stage = 5;
    lv_obj_t *s = scr_new();

    if (!s_vshow) {
        s_vshow = (uint8_t *)heap_caps_malloc((size_t)VW * VH * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_vshow) s_vshow = (uint8_t *)malloc((size_t)VW * VH * 2);
    }
    if (!s_vshow) {
        mk_label(s, 0, 100, "内存不足", F_BIG, COL_ERR);
        return;
    }
    memset(s_vshow, 0, (size_t)VW * VH * 2);

    s_vdsc.header.always_zero = 0;
    s_vdsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    s_vdsc.header.w = VW;
    s_vdsc.header.h = VH;
    s_vdsc.data_size = (uint32_t)VW * VH * 2;
    s_vdsc.data = s_vshow;

    s_vimg = lv_img_create(s);
    lv_obj_set_pos(s_vimg, 0, 0);
    lv_img_set_src(s_vimg, &s_vdsc);
    lv_obj_add_flag(s_vimg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_vimg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_vimg, vault_ev, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_vimg, vault_ev, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_vimg, vault_ev, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_vimg, vault_ev, LV_EVENT_LONG_PRESSED, NULL);

    s_vmsg = mk_label(s, 0, 104, "解密中…", F_BIG, COL_TXT);
    lv_obj_align(s_vmsg, LV_ALIGN_TOP_MID, 0, 104);

    /* 左上：张数 + 倍率 */
    s_vcnt = mk_label(s, 6, 6, "", F_SMALL, lv_color_hex(0xffffff));
    /* 相册页左上「1/4」小标签：长按进设备信息页（要先进相册，等于多一道锁） */
    lv_obj_add_flag(s_vcnt, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_vcnt, cb_devinfo_long, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_set_style_bg_color(s_vcnt, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_vcnt, LV_OPA_60, 0);
    lv_obj_set_style_pad_all(s_vcnt, 3, 0);
    lv_obj_set_style_radius(s_vcnt, 4, 0);

    s_vzoom_lbl = mk_label(s, 6, 28, "1X", F_SMALL, lv_color_hex(0xffffff));
    lv_obj_set_style_bg_color(s_vzoom_lbl, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_vzoom_lbl, LV_OPA_60, 0);
    lv_obj_set_style_pad_all(s_vzoom_lbl, 3, 0);
    lv_obj_set_style_radius(s_vzoom_lbl, 4, 0);

    /* 右上：返回（半透明，不挡视线） */
    lv_obj_t *bk = mk_btn(s, 320 - 58 - 6, 6, 58, 24, "返回", F_SMALL, cb_vback, NULL);
    lv_obj_set_style_bg_opa(bk, LV_OPA_60, 0);

    /* 底部提示，2.5 秒后自己消失 */
    s_vhint = mk_label(s, 0, 210, "双击放大  左右滑切换  长按返回", F_SMALL, lv_color_hex(0xffffff));
    lv_obj_align(s_vhint, LV_ALIGN_TOP_MID, 0, 210);
    lv_obj_set_style_bg_color(s_vhint, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_vhint, LV_OPA_60, 0);
    lv_obj_set_style_pad_all(s_vhint, 3, 0);
    lv_obj_set_style_radius(s_vhint, 4, 0);

    vault_show(0);

    lv_timer_create(vault_hint_timer, 2500, s_vhint);
}

/* ---------------- 6. 销毁流程 ---------------- */

/* 跑到 100% 自动重启；重启后直接正常开机，擦除是否干净改由后台复查 */
static void wipe_reboot(lv_timer_t *t)
{
    lv_timer_del(t);
    esp_restart();
}
static void wipe_tick(lv_timer_t *t)
{
    int p = vault_wipe_pct();
    if (p < 0) p = 0;
    int show = p;

    if (p >= 90 && vault_wipe_finished()) {
        if (s_wanim < 20) s_wanim++;
        show = 90 + s_wanim / 2;              /* 90 → 100 纯动画，不再写盘 */
        if (show > 100) show = 100;

        if (s_wmsg && s_wanim == 1)
            lv_label_set_text(s_wmsg, "加载完成");

        if (show >= 100) {
            lv_bar_set_value(s_wbar, 100, LV_ANIM_OFF);
            lv_label_set_text(s_wpct, "100%");

            /* 不再无条件当成成功：擦完先回读头部，魔数还在就说明没擦掉 */
            if (!vault_wiped_ok()) {
                if (s_wtry_ui < 2) {
                    s_wtry_ui++;
                    s_wanim = 0;
                    if (s_wmsg) lv_label_set_text(s_wmsg, "校验未通过 · 重新擦除");
                    lv_bar_set_value(s_wbar, 0, LV_ANIM_OFF);
                    lv_label_set_text(s_wpct, "0%");
                    vault_wipe_start();       /* 擦除任务已退出，可以再起一次 */
                    return;                   /* 定时器留着继续刷进度 */
                }
                if (s_wmsg) lv_label_set_text(s_wmsg, "擦除未完成 · 断电重启后再试");
                lv_timer_del(t);              /* 不重启，把失败摆在屏幕上 */
                return;
            }

            if (s_wmsg) lv_label_set_text(s_wmsg, "已销毁");
            vault_wipe_flag_set(true);        /* 标记已销毁，重启后开机静默复查 */
            lv_timer_del(t);
            lv_timer_create(wipe_reboot, 400, NULL);   /* 到 100% 立刻重启 */
            return;
        }
    }

    lv_bar_set_value(s_wbar, show, LV_ANIM_OFF);
    char b[16];
    snprintf(b, sizeof(b), "%d%%", show);
    lv_label_set_text(s_wpct, b);
}

static void ui_wipe(void)
{
    s_stage = 6;
    lv_obj_t *s = scr_new();
    s_wanim = 0;
    s_wtry_ui = 0;

    lv_obj_t *t1 = mk_label(s, 0, 40, "安全擦除", F_BIG, COL_ERR);
    lv_obj_align(t1, LV_ALIGN_TOP_MID, 0, 40);

    lv_obj_t *t2 = mk_label(s, 0, 72, "两次密钥错误 · 已启动销毁", F_SMALL, COL_DIM);
    lv_obj_align(t2, LV_ALIGN_TOP_MID, 0, 72);

    s_wbar = lv_bar_create(s);
    lv_obj_set_pos(s_wbar, 30, 110);
    lv_obj_set_size(s_wbar, 260, 16);
    lv_bar_set_range(s_wbar, 0, 100);
    lv_bar_set_value(s_wbar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_wbar, lv_color_hex(0x2b2b2b), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_wbar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_wbar, 8, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_wbar, COL_ERR, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_wbar, 8, LV_PART_INDICATOR);

    s_wpct = mk_label(s, 0, 132, "0%", F_BIG, COL_TXT);
    lv_obj_align(s_wpct, LV_ALIGN_TOP_MID, 0, 132);

    s_wmsg = mk_label(s, 0, 166, "正在加载中", F_SMALL, COL_DIM);
    lv_obj_align(s_wmsg, LV_ALIGN_TOP_MID, 0, 166);

    /* 擦除会连续占用 flash 十几秒，先把这一页真正刷到屏上、并把背光抬到看得见的亮度：
     * 用户设过 20% 亮度时，擦除中黑着屏和“死机”根本分不出来。
     * 亮度不写回 NVS，重启后仍按原来的档位恢复。 */
    if (s_bright < 60) bsp_backlight_set(60);
    lv_refr_now(NULL);
    wait_flush_done(60);

    vault_wipe_start();
    lv_timer_create(wipe_tick, 90, NULL);
}

/* ---------------- 7.5 设备信息页（长按密码页标题进入） ---------------- */

static int s_dev_from = 0;              /* 1=密码页 5=相册页 */

static void cb_devinfo_back(lv_event_t *e)
{
    (void)e;
    if (s_dev_from == 5) ui_vault_view();     /* 从相册进来的，回相册（密钥还在内存里） */
    else ui_goto_password();
}

static void cb_devinfo_long(lv_event_t *e)
{
    (void)e;
    s_dev_from = s_stage;
    ui_devinfo();
}

static void ui_devinfo(void)
{
    s_stage = 9;
    lv_obj_t *s = scr_new();

    lv_obj_t *t = mk_label(s, 0, 4, "设备信息", F_BIG, COL_TXT);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 4);

    char b[640];
    device_info_text(b, sizeof(b));

    int cnt = 0, iters = 0;
    bool bound = false;
    uint8_t fp[8];
    vault_meta(&cnt, &iters, &bound, fp);

    size_t n = strlen(b);
    if (vault_has_data()) {
        if (bound) {
            snprintf(b + n, sizeof(b) - n, "\n相册 %d张 %d轮\n指纹 %02X%02X%02X%02X 本机%s",
                     cnt, iters, fp[0], fp[1], fp[2], fp[3],
                     vault_wrong_device() ? "否" : "是");
        } else {
            snprintf(b + n, sizeof(b) - n, "\n相册 %d张 %d轮\n绑定 未绑定", cnt, iters);
        }
    } else {
        snprintf(b + n, sizeof(b) - n, "\n相册 空");
    }

    lv_obj_t *l = mk_label(s, 8, 28, b, F_SMALL, COL_TXT);
    lv_obj_set_width(l, 304);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(l, 2, 0);

    lv_obj_t *bk = mk_btn(s, 0, 0, 96, 30, "返回", F_BIG, cb_devinfo_back, NULL);
    lv_obj_align(bk, LV_ALIGN_TOP_MID, 0, 204);
}

/* ---------------- 8. 销毁后再输错密钥：测试页 ---------------- */

static void ui_test_result(void)
{
    s_stage = 8;
    lv_obj_t *s = scr_new();

    lv_obj_t *t1 = mk_label(s, 0, 54, "测试", F_BIG, COL_TXT);
    lv_obj_align(t1, LV_ALIGN_TOP_MID, 0, 54);

    lv_obj_t *t2 = mk_label(s, 0, 100, "状态：成功", F_BIG, lv_color_hex(0x4cd47a));
    lv_obj_align(t2, LV_ALIGN_TOP_MID, 0, 100);

    /* 不自动返回：等用户点「返回」 */
    lv_obj_t *b = mk_btn(s, 0, 0, 120, 34, "返回", F_BIG, cb_vback, NULL);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 158);
    btn_style(b, COL_ACC);
}

/* ---------------- 入口 ---------------- */


void ui_start(void)
{
    s_fcnt = 0;
    font_load();              /* 用上次选的字号档位 */
    s_full = false;
    s_modal = NULL;
    s_stage = 0;
    view_load();              /* 上次选的是翻页还是滚动，开机就还原；以前这里写死 0，等于没记住 */
    s_view = NULL;
    s_sc_lines = 0;
    bright_load();            /* 先读出上次的亮度，LOGO 页点亮背光时直接用 */

    s_lk_n = 0;  s_lk_fail = 0;
    s_vsrc = NULL;  s_vshow = NULL;  s_vidx = 0;
    vault_init();             /* 找 factory 尾部那 2 MB 相册区，读头部 */

    /* 上次跑完了销毁流程（NVS wipe=1）：不显示任何回执页，直接正常开机。
       后台复查不放在这里 —— 必须在 LOGO 页刷完、背光点亮之后再起，
       否则擦除抢 flash 时用户只看到一块黑屏（见 ui_splash）。 */

    ui_splash();
}

/* 别的模块（游戏、相册）要清屏重建时走这里，保证野指针一起作废 */
lv_obj_t *ui_screen_begin(void)
{
    return scr_new();
}

/* 游戏 / 相册退出回密码页，换一组密码就能进别的功能 */
void ui_goto_password(void)
{
    ui_password();
}