> 本分支目的：屏幕触摸层物理损坏后，用板载 BOOT 键（GPIO0）也能读书。
> 只做这一件事：不加相册入口（`FEATURE_VAULT=0`），不加游戏入口（游戏只能从密码页进，本分支没有密码页）。

## 行为

| 场景 | 短按 BOOT | 长按 BOOT（≥700 ms） |
|---|---|---|
| 书架 | 高亮换到下一本 | 打开高亮的那一本 |
| 阅读 | 下一页，并**立即**把进度写入 NVS | 保存进度并回书架 |

- 开机跳过密码页，LOGO 2 秒后直接进书架。
- 强制翻页模式（无触摸滚不动），字号沿用 NVS 里上次那一档。
- 每翻一页写一次 `progress_save()`，断电最多丢当前未翻的那一页。

## 开关

`main/config.h`：

```c
#define FEATURE_KEYONLY 1     /* 1 = 只用 BOOT 键（本分支），0 = 正常触摸版 */
#define KEYONLY_GPIO     0    /* 板载 BOOT 键 */
#define KEYONLY_LONG_MS  700
#define FEATURE_VAULT  0      /* 本分支不带相册 */
```

`main/ui.c` 里所有按键相关代码都在 `#if FEATURE_KEYONLY` 里，正式版（`FEATURE_KEYONLY 0`）编译时全部被排除，不影响触摸版。

## 实现

- `ko_poll()` 20 ms 轮询 + 边沿判断（不用 GPIO 中断），短按在抬起时触发，长按到点只触发一次。
- 文件列表把原来的 `file_item_cb()` 拆出 `open_book_at(int)`，触摸点击和按键打开共用同一条路径。
- `ko_leave_reader()` 与「返回」按钮同一套收尾：`progress_save()` → 关书 → 回书架。

## 产物

`lctxt_reader_keyonly.bin` 1,980,448 B，MD5 `70d612495c60c1d339b00942945bf681`，烧到 `0x020000`（与正式固件同一个位置，二选一）。
