// 板级驱动：I2C / PCA9557 / ST7789 / FT6336 / LVGL 移植
// 引脚与时序取自官方例程 06-lcd、08-lcd_lvgl（IDF 5.4 包），已核对原理图
#include "bsp.h"
#include "config.h"
#include <string.h>
#include "esp_log.h"
#include "esp_check.h"
#include "driver/i2c.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch_ft5x06.h"
#include "freertos/FreeRTOS.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"

static const char *TAG = "bsp";

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_touch_handle_t s_tp;

/* ---------------- I2C ---------------- */
esp_err_t bsp_i2c_init(void)
{
    i2c_config_t c = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = BSP_I2C_SDA,
        .scl_io_num = BSP_I2C_SCL,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = BSP_I2C_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_param_config(BSP_I2C_NUM, &c), TAG, "i2c param");
    return i2c_driver_install(BSP_I2C_NUM, c.mode, 0, 0, 0);
}

/* ---------------- PCA9557 ---------------- */
static esp_err_t pca_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_write_to_device(BSP_I2C_NUM, PCA9557_ADDR, buf, 2, pdMS_TO_TICKS(50));
}

static esp_err_t pca_read(uint8_t reg, uint8_t *val)
{
    return i2c_master_write_read_device(BSP_I2C_NUM, PCA9557_ADDR, &reg, 1, val, 1, pdMS_TO_TICKS(50));
}

void bsp_pca9557_init(void)
{
    /* CS=1 PA_EN=0 DVP_PWDN=1；低三位设为输出 */
    pca_write(PCA9557_OUT, DVP_PWDN_BIT | LCD_CS_BIT);
    pca_write(PCA9557_CFG, 0xF8);
}

void bsp_lcd_cs(int level)
{
    uint8_t v = 0;
    if (pca_read(PCA9557_OUT, &v) != ESP_OK) {
        return;
    }
    v = level ? (v | LCD_CS_BIT) : (v & ~LCD_CS_BIT);
    pca_write(PCA9557_OUT, v);
}

/* ---------------- 背光 ---------------- */
/* 板上背光是低有效（LEDC 反相，duty=0 → 引脚高 → 灭）。
 * app_main 第一句就调用它，避免从复位到 LEDC 初始化之间这几百毫秒里
 * 引脚处于浮空/高阻状态，把面板上电时的随机 GRAM 内容照出来。 */
void bsp_backlight_early_off(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BSP_LCD_BL,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(BSP_LCD_BL, 1);          /* 高电平 = 灭 */
}

esp_err_t bsp_backlight_init(void)
{
    const ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t ch = {
        .gpio_num = BSP_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
        .flags.output_invert = true,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&t), TAG, "ledc timer");
    return ledc_channel_config(&ch);
}

esp_err_t bsp_backlight_set(int percent)
{
    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    uint32_t duty = (1023 * percent) / 100;
    ESP_RETURN_ON_ERROR(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty), TAG, "set duty");
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

/* ---------------- 显示屏 ---------------- */
static esp_err_t lcd_panel_new(void)
{
    const spi_bus_config_t bus = {
        .sclk_io_num = BSP_LCD_CLK,
        .mosi_io_num = BSP_LCD_MOSI,
        .miso_io_num = GPIO_NUM_NC,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = BSP_LCD_H_RES * BSP_LCD_BUF_H * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BSP_LCD_SPI, &bus, SPI_DMA_CH_AUTO), TAG, "spi bus");

    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = BSP_LCD_DC,
        .cs_gpio_num = GPIO_NUM_NC,      /* CS 走 PCA9557 */
        .pclk_hz = BSP_LCD_PCLK,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 2,
        .trans_queue_depth = 10,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BSP_LCD_SPI, &io_cfg, &s_io),
                        TAG, "panel io");

    const esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = GPIO_NUM_NC,   /* RST 接板级 EN */
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(s_io, &dev, &s_panel), TAG, "panel st7789");

    esp_lcd_panel_reset(s_panel);
    bsp_lcd_cs(0);                        /* 必须先拉低 CS 才能写屏 */
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true);
    esp_lcd_panel_swap_xy(s_panel, true);
    esp_lcd_panel_mirror(s_panel, true, false);
    /* 上电时 ST7789 的 GRAM 是随机数据。以前这里直接 DISPON，面板立刻开始
     * 扫描这块随机内存；只要背光在那一瞬间亮着（复位后引脚浮空、或背光还
     * 没被拉灭），屏幕上就会先闪过一屏乱码——看起来像一堆英文字母。
     * 现在改成：先保持 DISPOFF，把 GRAM 整屏刷黑，等 UI 第一帧刷完再开显示。 */
    esp_lcd_panel_disp_on_off(s_panel, false);
    bsp_lcd_fill(0x0000);
    return ESP_OK;
}

void bsp_lcd_display_on(void)
{
    if (s_panel) {
        esp_lcd_panel_disp_on_off(s_panel, true);
    }
}

void bsp_lcd_fill(unsigned short color)
{
    static unsigned short line[BSP_LCD_H_RES];
    for (int i = 0; i < BSP_LCD_H_RES; i++) {
        line[i] = color;
    }
    for (int y = 0; y < BSP_LCD_V_RES; y++) {
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, BSP_LCD_H_RES, y + 1, line);
    }
}

/* ---------------- 触摸 ---------------- */
static esp_err_t touch_new(esp_lcd_touch_handle_t *out)
{
    esp_lcd_touch_config_t cfg = {
        .x_max = BSP_LCD_V_RES,
        .y_max = BSP_LCD_H_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
        .levels = {.reset = 0, .interrupt = 0},
        .flags = {.swap_xy = 1, .mirror_x = 1, .mirror_y = 0},
    };
    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c((esp_lcd_i2c_bus_handle_t)BSP_I2C_NUM, &tp_io_cfg, &tp_io),
                        TAG, "touch io");
    return esp_lcd_touch_new_i2c_ft5x06(tp_io, &cfg, out);
}

/* ---------------- LVGL 启动 ---------------- */
void bsp_display_start(void)
{
    ESP_ERROR_CHECK(bsp_backlight_init());
    ESP_ERROR_CHECK(bsp_backlight_set(0));

    lvgl_port_cfg_t port = ESP_LVGL_PORT_INIT_CONFIG();
    port.task_stack = 8192;      /* 中文字库渲染较吃栈 */
    port.task_priority = 4;
    ESP_ERROR_CHECK(lvgl_port_init(&port));

    ESP_ERROR_CHECK(lcd_panel_new());

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = s_io,
        .panel_handle = s_panel,
        .buffer_size = BSP_LCD_H_RES * BSP_LCD_BUF_H,
        .double_buffer = false,
        .hres = BSP_LCD_H_RES,
        .vres = BSP_LCD_V_RES,
        .monochrome = false,
        .rotation = {.swap_xy = true, .mirror_x = true, .mirror_y = false},
        .flags = {.buff_dma = false, .buff_spiram = true},
    };
    lv_disp_t *disp = lvgl_port_add_disp(&disp_cfg);
    ESP_ERROR_CHECK(disp ? ESP_OK : ESP_FAIL);

    ESP_ERROR_CHECK(touch_new(&s_tp));
    const lvgl_port_touch_cfg_t touch_cfg = {.disp = disp, .handle = s_tp};
    lvgl_port_add_touch(&touch_cfg);

    /* 背光保持关闭，等 UI 画出第一帧再点亮，避免上电白闪 */
    ESP_LOGI(TAG, "display ready");
}