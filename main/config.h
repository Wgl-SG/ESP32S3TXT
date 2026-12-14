#pragma once

#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "driver/spi_master.h"

/* ================= 固件信息 ================= */
#define FW_NAME        "LCTXT-Reader"
#define FW_VERSION     "3.0"

/* ================= 解锁密码（3 位数字） ================= */
#define PWD_TEXT       "619"
#define PWD_LEN        3

/* ================= I2C ================= */
#define BSP_I2C_NUM    I2C_NUM_0
#define BSP_I2C_SDA    GPIO_NUM_1
#define BSP_I2C_SCL    GPIO_NUM_2
#define BSP_I2C_HZ     100000

/* ================= PCA9557 ================= */
#define PCA9557_ADDR   0x19
#define PCA9557_OUT    0x01
#define PCA9557_CFG    0x03
#define LCD_CS_BIT     (1u << 0)
#define PA_EN_BIT      (1u << 1)
#define DVP_PWDN_BIT   (1u << 2)

/* ================= LCD (ST7789 320x240) ================= */
#define BSP_LCD_SPI    SPI3_HOST
#define BSP_LCD_MOSI   GPIO_NUM_40
#define BSP_LCD_CLK    GPIO_NUM_41
#define BSP_LCD_DC     GPIO_NUM_39
#define BSP_LCD_BL     GPIO_NUM_42
#define BSP_LCD_H_RES  320
#define BSP_LCD_V_RES  240
#define BSP_LCD_PCLK   (80 * 1000 * 1000)
#define BSP_LCD_BUF_H  20

/* ================= 版式 ================= */
/* 左侧功能栏 44 px，正文区宽 272 px */
#define RD_STRIP_W     44
#define RD_TEXT_W      272
#define RD_TEXT_H      216          /* 240 - 顶部状态栏 24 */

#define FONT_BIG_PX    16           /* 行高 20：17 字 × 10 行 */
#define FONT_BIG_LH    20
#define FONT_BIG_COLS  17
#define FONT_BIG_ROWS  10

#define FONT_SMALL_PX  12           /* 行高 16：22 字 × 13 行（行高取自字库 metric，勿随意改） */
#define FONT_SMALL_LH  16
#define FONT_SMALL_COLS 22
#define FONT_SMALL_ROWS 13

/* ================= 上限 ================= */
#define LIB_MAX        16
#define BM_MAX         32

/* 构建标记：2026-12-14 CI 构建触发，仅注释，不影响固件 */
#define BUILD_TAG      "2026-12-14"
