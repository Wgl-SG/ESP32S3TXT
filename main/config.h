#pragma once

#include <stdint.h>
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "driver/spi_master.h"

/* ================= 固件信息 ================= */
#define FW_NAME        "LCTXT-Reader"
#define FW_VERSION     "1.0"
#define BUILD_TAG      "V1.0-20261216-r2"

/* ================= 解锁密码（6 位数字，输入哪组进哪个功能） ================= */
#define PWD_LEN        6
#define PWD_READER     "201306"     /* 阅读器 */
#define PWD_GAME       "888888"     /* 游戏菜单（五子棋 / 飞机大战） */
#define PWD_VAULT      "999999"     /* 加密相册（还要再输字母密钥） */

/* ================= 加密相册区（factory 分区尾部的 2 MB） =================
 * app 镜像约 2.0 MB，factory 分区有 5 MB。相册区从分区内偏移 3 MB 起占 2 MB，
 * 正好到 0x500000，与 littlefs（0x520000）之间还留 128 KB 空档，谁都不碰谁。
 * 擦除只擦这 2 MB，「浪费设备」不存在，书库和 NVS 一点都不动。 */
#define VAULT_PART_OFF 0x300000     /* factory 内偏移 → 绝对地址 0x320000 */
/* 1 = 带加密相册（副分支）；0 = 只有阅读 + 游戏（main 分支） */
#define FEATURE_VAULT  1

#define VAULT_SIZE     0x200000     /* 2 MB，压缩后够放 20 张以上 */
#define VAULT_MAX_IMG  32           /* 条目表上限 */
#define VAULT_KEY_MAX  12           /* 字母密钥最长 12 位 */
#define VAULT_SRC_MAX_W 800         /* 解码后源图上限，防止坏文件把 PSRAM 吃光 */
#define VAULT_SRC_MAX_H 800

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