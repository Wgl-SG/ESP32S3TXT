#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* 打开文件（UTF-8 自动识别，GBK 自动转码），cols/rows 为版式 */
bool reader_open(const char *path, int cols, int rows);
void reader_close(void);

/* 版式变化（字号切换）时更新网格，保持当前进度 */
void reader_set_grid(int cols, int rows);

const char *reader_name(void);

/* 渲染当前页到 out（UTF-8），返回写入字节数；0 表示读到末尾 */
int reader_render(char *out, size_t sz);

bool reader_next(void);          /* 下一页 */
bool reader_prev(void);          /* 上一页 */
bool reader_can_prev(void);

int  reader_percent(void);                    /* 0~100 */
int  reader_permille(void);                   /* 0~1000，即 0.0%~100.0% */
bool reader_seek_percent(int pct);            /* 百分比跳转（整数） */
bool reader_seek_permille(int pm);            /* 千分比跳转：0~1000，即 0.0%~100.0% */
uint32_t reader_offset(void);                 /* 当前页起始偏移 */
bool reader_seek_offset(uint32_t off);        /* 按偏移跳转（书签用） */

/* ---------------- 滚动模式（连续滚动）用的流式接口 ---------------- */

long reader_size(void);                       /* 文件字节数 */

/* 从 off 起按当前 cols 折行，最多 max_lines 行，写入 out（UTF-8，每行结尾 '\n'）。
 * line_off[] 记录每行在文件中的起始偏移（最多 max_lo 项）。
 * end_off 返回最后一行的结束偏移（下次从这里继续）。
 * 返回实际写出的行数，0 表示没有内容。 */
int reader_flow(uint32_t off, int max_lines, char *out, size_t cap,
                uint32_t *line_off, int max_lo, uint32_t *end_off);

/* 向前回退约 lines 行，返回新的起始偏移（用于向上滚动时补内容） */
uint32_t reader_back_lines(uint32_t off, int lines);

/* 只更新“当前位置”，不做 IO（滚动时实时同步百分比/书签位置） */
void reader_mark(uint32_t off);