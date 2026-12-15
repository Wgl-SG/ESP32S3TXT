/* app_main.c —— 只做硬件初始化与启动 UI，业务都在 ui.c 里 */
#include "bsp.h"
#include "ui.h"
#include "bookmark.h"
#include "config.h"

#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_lvgl_port.h"

static const char *TAG = "main";

void app_main(void)
{
    bsp_backlight_early_off();      /* 第一件事：拉灭背光，别把未初始化的面板照出来 */

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    ESP_LOGI(TAG, "%s V%s boot", FW_NAME, FW_VERSION);   /* 串口日志与开机页一致：LCTXT-Reader V1.0 */

    bsp_i2c_init();
    bsp_pca9557_init();
    bookmark_init();
    bsp_display_start();      /* LCD + 触摸 + LVGL，背光仍关着，等首帧画完再开 */

    /* LVGL 不是线程安全的，界面必须在 LVGL 锁内创建 */
    if (lvgl_port_lock(0)) {
        ui_start();
        lvgl_port_unlock();
    }
}