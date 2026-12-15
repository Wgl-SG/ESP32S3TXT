#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define BM_MAX_ITEM 32
#define BM_NAME_LEN 64

void bookmark_init(void);
int  bookmark_count(void);

/* 读取第 i 条：文件名 / 页内偏移 / 百分比 */
bool bookmark_get(int i, char *name, size_t nsz, uint32_t *off, uint16_t *pct);

/* 添加（同文件同偏移去重）；满了丢最旧的一条 */
bool bookmark_add(const char *name, uint32_t off, uint16_t pct);

/* 阅读进度：退出到书架时保存，重新打开这本书自动回到上次位置 */
bool progress_save(const char *name, uint32_t off);
bool progress_load(const char *name, uint32_t *off);

/* 删除第 i 条书签（列表里的“删”按钮） */
bool bookmark_del(int i);

/* 删除当前文件当前偏移处的书签（若存在） */
bool bookmark_remove_at(const char *name, uint32_t off);

bool bookmark_exists(const char *name, uint32_t off);

/* 书名比较（按 BM_NAME_LEN 截断后比，长书名不会因截断而永远不相等） */
bool bookmark_name_eq(const char *a, const char *b);