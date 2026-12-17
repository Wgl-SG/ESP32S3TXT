> 本分支目的：屏幕触摸层物理损坏后，用板载 BOOT 键（GPIO0）也能读书。
> 只做这一件事：不加相册入口（`FEATURE_VAULT=0`），不加游戏入口（游戏只能从密码页进，本分支没有密码页）。

## 按键

| 场景 | 单击 | 双击 | 长按 0.7 s | 按住 2 s |
|---|---|---|---|---|
| 书架 | 高亮换到下一本 | 打开高亮那本 | 打开高亮那本 | — |
| 阅读 | 下一页 | 上一页 | 亮度切到 20%（已 20% 则回 100%） | 保存进度并回书架 |

- 翻页与翻回都**立即** `progress_save()`，断电最多丢当前未翻的那一页。
- 单击有 `KEYONLY_DBL_MS`(350 ms) 等待窗口用于分辨双击，因此单击翻页会慢半拍；双击不会“先翻过去再翻回来”。
- 开机跳过密码页，LOGO 2 秒后直接进书架；强制翻页模式（无触摸滚不动），字号沿用 NVS 上次储存。

## 开关

`main/config.h`：

```c
#define FEATURE_KEYONLY  1    /* 1 = 只用 BOOT 键（本分支），0 = 正常触摸版 */
#define KEYONLY_GPIO     0    /* 板载 BOOT 键，按下为低 */
#define KEYONLY_LONG_MS  700  /* 长按阈值 = 亮度 20% */
#define KEYONLY_DBL_MS   350  /* 双击窗口 */
#define KEYONLY_BACK_MS  2000 /* 阅读页按住 2 s = 回书架 */
#define FEATURE_VAULT    0    /* 本分支不带相册 */
```

`main/ui.c` 里按键相关代码全部在 `#if FEATURE_KEYONLY` 内，正式版（`FEATURE_KEYONLY 0`）编译时完全排除。

## 实现要点

- `ko_poll()` 20 ms 轮询 + 边沿判断，不用 GPIO 中断；长按在到达阈值时就触发，短按在抬起时处理。
- 单击通过 `lv_timer` 延迟 350 ms 发出，第二下到来就删掉定时器改走双击。
- `s_key_back_done` 独立标志防止“按住 2 秒回书架后又被同一次按住重新打开”。
- 文件列表把 `file_item_cb()` 拆出 `open_book_at(int)`，触摸与按键共用。

## 产物

`lctxt_reader_keyonly.bin` 1,980,736 B，MD5 `499839bfa6f951dea9d9588ebb420ec9`，烧到 `0x020000`（与正式固件同一个位置，二选一）。
