# LCTXT-Reader v3（立创·实战派 ESP32-S3 / ESP-IDF 5.4）

精简版 TXT 阅读器固件源码。只保留五个部件：**开机 LOGO → 六位数字密码 → 离线文件选择 → 阅读器 → 字体切换**。
**不含**设置页、字母键盘、Wi-Fi、时间同步、网络下载。

## 一、编译

```bash
# ESP-IDF v5.4.x
idf.py set-target esp32s3
idf.py build
```

首次编译会自动拉取组件（用 `main/idf_component.yml`）：

| 组件 | 版本 |
|---|---|
| lvgl/lvgl | ~8.3.0 |
| espressif/esp_lvgl_port | ~1.4.0 |
| espressif/esp_lcd_touch_ft5x06 | ~1.0.6 |
| joltwallet/littlefs | ~1.14.0 |

## 二、烧录

```
bootloader.bin          @0x0
partition-table.bin     @0x8000
lctxt_reader.bin        @0x20000
littlefs 镜像            @0x520000
```

```bash
idf.py -p /dev/ttyACM0 flash monitor
# 或只刷 App
esptool.py --chip esp32s3 -p /dev/ttyACM0 -b 460800 write_flash 0x20000 build/lctxt_reader.bin
```

**注意**：只刷 App 不刷 storage 分区时，若 littlefs 未格式化，固件会自动格式化一次（书库变空）。

想顺带把两本书打进镜像，在 `main/CMakeLists.txt` 末尾加一行（`books/` 放你的 txt）：

```cmake
littlefs_create_partition_image(storage ../books FLASH_IN_PROJECT)
```

`idf.py build` 会生成 `build/storage.bin`，烧到 `0x520000` 即可。

## 三、界面与操作

| 部件 | 说明 |
|---|---|
| **1. 开机** | 黑色底 + 160×160 LOGO，**严格 2 秒**；这 2 秒里后台挂载 littlefs 并扫描 `.txt`。即使首次格式化书库超过 2 秒也照样进密码页，文件页会显示「正在扫描书库…」并在扫完后自动刷新 |
| **2. 密码** | 六位数字键（1–9 / 清空 / 0 / 删除），输满 6 位自动校验，正确 = `201306`；密码错误时原地变红字「密码错误」（不与圆点叠字），0.9 秒后恢复 |
| **3. 文件选择** | 列出 `STORAGE_ROOT`（`/littlefs`）下全部 `.txt`（按文件名排序，每次开机顺序一致），显示文件名 + 大小，点击进入；挂载失败会提示「书库挂载失败」而不是假装没书 |
| **4. 阅读** | 右侧正文；左侧竖排七个按钮：书签、跳转、字号、全屏、**亮度**、返回、**翻页/滚动**（两种阅读方式都在，按钮上显示当前切过去的那一种） |
| **5. 字体** | 字号按钮在 16 px（17 字 × 10 行）与 12 px（22 字 × 13 行）之间切换，切完保持当前阅读进度 |

两种阅读方式（第 5 个按钮切换，切换时保持当前进度，可随时来回切）：

- **翻页模式**（按钮显示「翻页」）：一屏一页。顶部中间有 **「上页」「下页」两个按钮**，往回翻页直接点「上页」；此外上下滑动也能翻页，点左半屏上一页、右半屏下一页。
- **滚动模式**（按钮显示「滚动」）：正文连续排版，手指跟手上下滚动，滚到底自动续载、滚到顶自动补前文，不跳屏也不卡。
  常驻 320 行（约 30 屏）在 PSRAM，缓冲区约 50 KB，内存恒定；每行都记了文件偏移，所以滚动中百分比实时变、书签精确到行。

阅读器细节：
- **书签**：弹窗列出全部书签（百分比 + 书名），点当前书的书签直接跳转；顶部「+ 当前位置」添加。存 NVS，掉电不丢，最多 32 条。
- **跳转**：弹出数字键盘（1–100），面板 292×226 居中，**不会超出 320×240 屏幕**；确认后按文件字节百分比定位并自动对齐到行首，不会切半个汉字。
- **全屏**：隐藏顶部书名/百分比与左侧按钮栏，正文居中（版式不变，因此不会重新分页）；两种模式都支持。**全屏时长按正文任意位置退全屏**（按钮栏已隐藏，这是唯一出口）。
- **亮度**：左侧「亮度」按钮弹出面板，拖动滑块或用 30% / 60% / 80% / 100% 四个快捷档调背光（LEDC PWM）。**下限锁在 10%**，防止调到全黑看不见界面；松手才写 NVS，开机按上次的亮度点亮。
- **返回**：回到文件列表重新选书，不需要重启；退出时自动记住这本书读到哪儿，下次打开直接续读（无 UI，纯 NVS 记录）。

## 四、实现要点

- **分页不建页表**：当前页就是一个文件字节偏移 `s_off`。`reader_render()` 从该偏移读最多 `rows` 行、每行 `cols` 字，行间插 `\n`，同时记下页尾偏移供「下一页」用；「上一页」优先走 64 级历史栈（零 IO），栈空才向后扫描最近的 `rows` 个换行。所以 6 MB 的书打开是毫秒级，RAM 占用恒定。
- **滚动模式**：正文放进可滚动的容器，`reader_flow()` 按同一套折行规则（每行 `cols` 字）批量产出多行并记录每行字节偏移；滚到边界时由 20 ms 一次性定时器续载，不在 LVGL 滚动回调里改控件，避免重入花屏。行数超过 320 行时回收顶部（记录的偏移保证不会串页），向上补内容时若空间不够则裁掉底部，下次往下滚会重新读到，内容不丢。
- **编码**：先用严格 UTF-8 校验（逐字节验证长度、范围、代理区）判断 UTF-8，校验不过才按 GBK 处理，GBK 走 `gbk_table.c` 查表转 UTF-8；这样 GBK 小说里偶然出现的「像 UTF-8 的字节对」不会把整本判成 UTF-8 变乱码。
- **字库位图是 lv_font_conv 的 RLE 压缩格式**（`bitmap_format = 1`），必须 `CONFIG_LV_USE_FONT_COMPRESSED=y`（已写进 `sdkconfig.defaults`）。**关掉这个选项会让整屏一个字都不显示**——LVGL 在 `lv_font_fmt_txt.c` 里对压缩字形直接 `return NULL`，界面只剩色块。
- **字库**：16 px / 12 px 均为 GB2312 汉字 + 全套中文标点（`，。、；：？！“”‘’（）《》【】…—％` 等，来自 GB2312 符号区），行高 20 / 16 与 `config.h` 一致，`adv_w` 分别 16 / 12 px，所以「每行 N 字」在屏幕上正好排满 N 字、不会提前折行。
- **亮度**：背光走 LEDC PWM（`LEDC_TIMER_0`/`LEDC_CHANNEL_0`，10 bit、5 kHz、反相输出），`bsp_backlight_set(10~100)` 直接映射占空比；亮度存 NVS 键 `bright`，开机在 LOGO 首帧刷完、点背光时就用上次的值，所以不会先闪一下 100% 再变暗。
- **线程安全**：界面全部在 LVGL 锁内创建（`app_main` 用 `lvgl_port_lock`），背光在首帧刷完才点亮。
- **数据安全**：书库挂载失败时只在分区仍是空白（全 0xFF）的情况下格式化，绝不清掉已有书。
- **硬件参数**（与官方例程 `08-lcd_lvgl` 一致）：ST7789 320×240、SPI3、MOSI=40 / CLK=41 / DC=39 / BL=42、CS 走 PCA9557 bit0；`swap_xy + mirror_x`、`invert_color`；触摸 FT5x06 同样 `swap_xy + mirror_x`；LVGL 缓冲放 PSRAM（`buff_spiram=1`、`buff_dma=0`）。

## 五、文件清单

```
CMakeLists.txt
partitions.csv            16 MB Flash：app 5 MB @0x20000，storage 10.9 MB @0x520000
sdkconfig.defaults
main/
  CMakeLists.txt
  idf_component.yml
  app_main.c              仅做硬件初始化 + 启动 UI
  config.h                全部可调参数（密码、引脚、版式、上限）
  bsp.c / bsp.h           I2C / PCA9557 / 背光 / LCD / LVGL 移植
  storage.c / storage.h   littlefs 挂载、枚举、删除
  reader.c / reader.h     分页渲染引擎（偏移分页）
  bookmark.c / bookmark.h 书签（NVS）
  gbk.c / gbk.h / gbk_table.c   GBK→Unicode 表
  ui.c / ui.h             全部界面与交互
  font16.c / font12.c     4bpp 字库（GB2312 汉字 6763 + 标点符号 374，共 7137 字形）
  logo.c                  160×160 LOGO
.github/
  workflows/build.yml     GitHub Actions：推 main 自动编译并上传 firmware-bin
```

## 六、可调项

`main/config.h`：

```c
#define PWD_TEXT    "201306"  // 改密码（位数由 PWD_LEN 决定，config.h 里同步改）
#define PWD_LEN     6         // 密码位数
#define FONT_BIG_COLS 17      // 16 px 每行字数
#define FONT_BIG_ROWS 10      // 16 px 每页行数
#define FONT_SMALL_COLS 22    // 12 px
#define FONT_SMALL_ROWS 13    // 行高 16，改字库要同步改这里
#define BM_MAX      32        // 书签条数
```

## 七、边界说明

- 代码按 ESP-IDF v5.4.1 的 API 编写，各源文件已通过 `xtensa-esp32s3-elf-gcc` 语法检查；整包 `idf.py build` 请在你本机执行（首次会下载 4 个组件）。
- 未做实机验证的部分：显示/触摸时序来自官方例程，若屏幕仍有偏色或花屏，先确认屏体型号与本工程 `bsp.c` 的初始化序列是否一致。
- 单页字符数固定（按字号），因此「百分比」是**文件字节百分比**，与页码不是严格线性关系（换行、编码差异会造成小幅偏差）。
- 全书 0.27 MB～2.7 MB 的两本小说已用分页引擎做过离线回归：每行 22 / 17 字不溢出、滚动模式分段拼接与实际行序完全一致、100% 跳转落在最后一页。
- 已知限制：只支持 UTF-8 / GBK 编码的 `.txt`；书库上限 16 本、书签 32 条；进度只在「返回书架」时写一次 NVS，直接断电会丢最后一段进度（书签不受影响）。