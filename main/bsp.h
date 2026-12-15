#pragma once

#include <stdbool.h>
#include "esp_err.h"

/* I2C 总线（触摸、PCA9557、姿态传感器共用） */
esp_err_t bsp_i2c_init(void);

/* PCA9557 IO 扩展 */
void bsp_pca9557_init(void);
void bsp_lcd_cs(int level);

/* 背光（LEDC PWM，板上反相驱动） */
void bsp_backlight_early_off(void);   /* app_main 第一句就把背光拉灭，别等 LEDC 初始化 */
esp_err_t bsp_backlight_init(void);
esp_err_t bsp_backlight_set(int percent);

/* 显示屏 + 触摸 + LVGL 整体启动 */
void bsp_display_start(void);

/* 面板显示开关：启动时先保持 DISPOFF，等第一帧完整刷进 GRAM 再打开 */
void bsp_lcd_display_on(void);

/* 清屏为纯色（RGB565） */
void bsp_lcd_fill(unsigned short color);