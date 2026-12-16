#pragma once

#include "lvgl.h"

/* 启动 UI（LOGO → 密码 → 文件选择 → 阅读 / 2048 / 加密相册） */
void ui_start(void);

/* 清屏并作废所有旧控件指针：游戏、相册这类自带屏幕的模块用它开头 */
lv_obj_t *ui_screen_begin(void);

/* 回密码页（换一组密码进别的功能） */
void ui_goto_password(void);
