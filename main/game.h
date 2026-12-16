#pragma once

/* 打开游戏菜单（五子棋 / 飞机大战），退出时回密码页 */
void game_open(void);

/* 直接进入某个游戏（菜单按钮走这里） */
void gomoku_open(void);
void plane_open(void);