/*
 * reader.c —— 纯偏移分页阅读引擎
 *
 * 设计要点：
 *  1) 不做全文扫描、不建页表。当前页只用“文件字节偏移 s_off”表示，
 *     所以 6 MB 的长篇打开是毫秒级的，也不会吃 RAM。
 *  2) 每页渲染时把最多 rows 行、每行 cols 个字符拼出来，行间插 '\n'，
 *     同时记下页尾偏移 s_next，供“下一页”使用。
 *  3) 上一页优先走历史栈（无 IO），栈空时向后扫描最近的 rows 个换行。
 *  4) 百分比跳转 = 按文件字节比例定位，再回退对齐到行首，避免半个汉字。
 */
#include "reader.h"
#include "gbk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "reader";

#define HIST_MAX 64
#define WIN_MAX  (64 * 1024)
#define HEAD_MAX (64 * 1024)      /* 编码探测窗口：纯 ASCII 开头也不会误判 */

typedef struct {
    FILE *f;
    unsigned char buf[4096];
    int len;
    int pos;
    long base;
    int push;
} rdr_t;

static FILE *s_f;
static rdr_t s_rdr;                 /* 单线程使用（都在 LVGL 任务里），不放栈上，省 4 KB 栈 */
static long  s_size;
static int   s_cols = 17, s_rows = 10;
static long  s_off;
static long  s_next;
static bool  s_utf8;
static bool  s_last_eof;
static char  s_name[96];

static long s_hist[HIST_MAX];
static int  s_hist_n;

/* ---------------- 带缓冲的顺序读 ---------------- */

static int rb_raw(rdr_t *r)
{
    if (r->pos >= r->len) {
        r->base += r->len;
        r->len = (int)fread(r->buf, 1, sizeof(r->buf), r->f);
        r->pos = 0;
        if (r->len <= 0) {
            r->len = 0;
            return -1;
        }
    }
    return r->buf[r->pos++];
}

static int rb_get(rdr_t *r)
{
    if (r->push >= 0) {
        int c = r->push;
        r->push = -1;
        return c;
    }
    return rb_raw(r);
}

static void rb_unget(rdr_t *r, int c)
{
    if (c >= 0) r->push = c;
}

static long rb_tell(rdr_t *r)
{
    return r->base + r->pos + (r->push >= 0 ? -1 : 0);
}

static void rb_seek(rdr_t *r, long off)
{
    if (off < 0) off = 0;
    fseek(r->f, off, SEEK_SET);
    r->base = off;
    r->len = 0;
    r->pos = 0;
    r->push = -1;
}

/* 解码一个字符：返回 0 = 成功，-1 = 文件结束 */
static int decode_char(rdr_t *r, uint32_t *cp)
{
    int b1 = rb_get(r);
    if (b1 < 0) return -1;

    if (s_utf8) {
        if (b1 < 0x80) { *cp = (uint32_t)b1; return 0; }
        int need = (b1 & 0xE0) == 0xC0 ? 1 : (b1 & 0xF0) == 0xE0 ? 2 : (b1 & 0xF8) == 0xF0 ? 3 : -1;
        if (need < 0) { *cp = '?'; return 0; }
        uint32_t v = b1 & (0xFF >> (need + 2));
        for (int i = 0; i < need; i++) {
            int b = rb_get(r);
            if (b < 0) { *cp = '?'; return 0; }
            if ((b & 0xC0) != 0x80) { rb_unget(r, b); *cp = '?'; return 0; }
            v = (v << 6) | (uint32_t)(b & 0x3F);
        }
        *cp = v;
        return 0;
    }

    if (b1 < 0x80) { *cp = (uint32_t)b1; return 0; }
    int b2 = rb_get(r);
    if (b2 < 0) { *cp = '?'; return 0; }
    uint16_t u = gbk_lookup((uint8_t)b1, (uint8_t)b2);
    *cp = u ? u : '?';
    return 0;
}

/* ---------------- 工具 ---------------- */

/* 严格校验一段字节是否是 UTF-8：GBK 文本里的“合法三字节”巧合骗不过去 */
static bool looks_utf8(const unsigned char *b, size_t n)
{
    size_t i = 0;
    int bad = 0, multi = 0;

    while (i < n) {
        unsigned char c = b[i];
        if (c < 0x80) { i++; continue; }

        int need;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) { need = 1; cp = c & 0x1Fu; }
        else if ((c & 0xF0) == 0xE0) { need = 2; cp = c & 0x0Fu; }
        else if ((c & 0xF8) == 0xF0) { need = 3; cp = c & 0x07u; }
        else { bad++; i++; continue; }

        if (i + (size_t)need >= n) break;      /* 缓冲区尾部截断，不算错 */
        bool ok = true;
        for (int k = 1; k <= need; k++) {
            if ((b[i + k] & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (uint32_t)(b[i + k] & 0x3F);
        }
        if (!ok || (need == 1 && cp < 0x80) || (need == 2 && cp < 0x800) ||
            (need == 3 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            bad++;
            i++;
            continue;
        }
        multi++;
        i += (size_t)need + 1;
    }
    return bad == 0;
}

/* 只跳过页首的空行/回车：段首的「　　」是排版缩进，必须保留，
 * 否则这一页的每个折行点都会比别的页错两格，看起来像另排了一版 */
static void skip_blank(rdr_t *r)
{
    for (;;) {
        long before = rb_tell(r);
        uint32_t cp;
        if (decode_char(r, &cp) < 0) return;
        if (cp == '\n' || cp == '\r' || cp == '\t') continue;
        rb_seek(r, before);
        return;
    }
}

static unsigned char *win_get(void);      /* 定义在后面，供 align_to_line_start 复用 */

static long align_to_line_start(long off)
{
    if (off <= 0) return 0;
    if (off >= s_size) return s_size;

    unsigned char *win = win_get();
    if (!win) return off;

    /* 先向前（往文件头方向）找最近的换行：跳转 = 落到这一行的行首，不切句子 */
    for (long w = 2048; w <= WIN_MAX; w *= 2) {
        long start = off - w;
        if (start < 0) start = 0;
        long want = off - start;
        if (want <= 0) break;
        fseek(s_f, start, SEEK_SET);
        long n = (long)fread(win, 1, (size_t)want, s_f);
        for (long i = n - 1; i >= 0; i--) {
            if (win[i] == '\n') return start + i + 1;
        }
        if (start == 0) break;
    }

    /* 前面整段没有换行（超长段）：向后找最近的换行，宁愿少显示几行也不能从半个字开始 */
    for (long w = 2048; w <= WIN_MAX; w *= 2) {
        fseek(s_f, off, SEEK_SET);
        long n = (long)fread(win, 1, (size_t)w, s_f);
        for (long i = 0; i < n; i++) {
            if (win[i] == '\n') return off + i + 1;
        }
        if (off + n >= s_size) break;
    }
    return off;
}

/* 回扫窗口只申请一次：滚动到顶时会被反复调用，避免 64 KB 反复申请/释放 */
static unsigned char *s_win;

static unsigned char *win_get(void)
{
    if (s_win) return s_win;
    s_win = heap_caps_malloc(WIN_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_win) s_win = heap_caps_malloc(WIN_MAX, MALLOC_CAP_8BIT);
    return s_win;
}

/* 从 off 向前找上一页起点 */
static long back_page_start(long off)
{
    if (off <= 0) return 0;
    unsigned char *win = win_get();
    if (!win) return 0;

    long w = 4096;
    long ret = 0;
    while (w <= WIN_MAX) {
        long start = off - w;
        if (start < 0) start = 0;
        fseek(s_f, start, SEEK_SET);
        long n = (long)fread(win, 1, (size_t)(off - start), s_f);
        int cnt = 0;
        for (long i = n - 1; i >= 0; i--) {
            if (win[i] == '\n') {
                if (++cnt >= s_rows) { ret = start + i + 1; break; }
            }
        }
        if (ret > 0 || start == 0) break;
        w *= 2;
    }
    return ret;
}

/* ---------------- 对外接口 ---------------- */

/* 行首禁则：这些标点不能出现在一行开头（否则读起来像句子被切断） */
static bool cp_no_start(uint32_t cp)
{
    switch (cp) {
    case 0x3001:   /* 、 */
    case 0x3002:   /* 。 */
    case 0xFF0C:   /* ， */
    case 0xFF1B:   /* ； */
    case 0xFF1A:   /* ： */
    case 0xFF1F:   /* ？ */
    case 0xFF01:   /* ！ */
    case 0xFF09:   /* ） */
    case 0x300B:   /* 》 */
    case 0x300D:   /* 」 */
    case 0x300F:   /* 』 */
    case 0x3011:   /* 】 */
    case 0x3015:   /* 〕 */
    case 0x3017:   /* 〗 */
    case 0x201D:   /* ” */
    case 0x2019:   /* ’ */
    case 0x2026:   /* … */
    case 0x2014:   /* — */
    case 0x00B7:   /* · */
    case 0xFF05:   /* ％ */
    case 0xFF0E:   /* ． */
    case 0xFF1D:   /* ＝ */
    case 0xFF3D:   /* ］ */
        return true;
    default:
        return cp < 0x80 && (cp == ',' || cp == '.' || cp == '!' || cp == '?' ||
                             cp == ':' || cp == ';' || cp == ')' || cp == ']' ||
                             cp == '}' || cp == '>' || cp == '%');
    }
}

/* 行尾禁则：这些开引号/开括号不能留在一行末尾 */
static bool cp_no_end(uint32_t cp)
{
    switch (cp) {
    case 0xFF08:   /* （ */
    case 0x300A:   /* 《 */
    case 0x300C:   /* 「 */
    case 0x300E:   /* 『 */
    case 0x3010:   /* 【 */
    case 0x3014:   /* 〔 */
    case 0x3016:   /* 〖 */
    case 0x201C:   /* “ */
    case 0x2018:   /* ‘ */
        return true;
    default:
        return cp < 0x80 && (cp == '(' || cp == '[' || cp == '{' || cp == '<');
    }
}

/*
 * 读一行（分页和滚动共用，保证两种模式的行完全一致）：
 *   - 最多 maxc 个字符；遇到文件里的换行就断行（保留空行）；
 *   - 折行时做一次避头尾：下一行开头的若是标点，把本行最后一个字挪到下一行跟它作伴；
 *     本行末尾若是「（《“」这类开引号，也一起挪下去。
 * 返回字符数，r 停在下一行行首。
 */
static int fill_line(rdr_t *r, uint32_t *cps, int maxc, bool *eof)
{
    int n = 0;
    long offs[64];
    bool hard = false;
    *eof = false;

    if (maxc > 60) maxc = 60;
    if (maxc < 1) maxc = 1;

    while (n < maxc) {
        long pre = rb_tell(r);
        uint32_t cp;
        if (decode_char(r, &cp) < 0) { *eof = true; break; }
        if (cp == '\r') continue;
        if (cp == '\n') { hard = true; break; }
        if (cp < 0x20) continue;
        offs[n] = pre;
        cps[n] = cp;
        n++;
    }

    if (n >= maxc && !hard) {
        long after = rb_tell(r);
        uint32_t c2 = 0;
        bool has2 = (decode_char(r, &c2) >= 0);
        bool need = false;

        if (has2 && c2 != '\r' && c2 != '\n' && cp_no_start(c2)) need = true;
        if (!need && n > 1 && cp_no_end(cps[n - 1])) need = true;

        if (need && n > 1) {
            /* 一直往前退，直到下一行的第一个字符不是禁则标点 */
            int k = n - 1;
            while (k > 1 && cp_no_start(cps[k])) k--;
            n = k;
            rb_seek(r, offs[k]);
        } else {
            rb_seek(r, after);          /* 回到下一行行首 */
        }
    }
    return n;
}

bool reader_open(const char *path, int cols, int rows)
{
    reader_close();
    s_f = fopen(path, "rb");
    if (!s_f) {
        ESP_LOGE(TAG, "open fail: %s", path);
        return false;
    }
    fseek(s_f, 0, SEEK_END);
    s_size = ftell(s_f);
    fseek(s_f, 0, SEEK_SET);
    if (s_size <= 0) {
        reader_close();
        return false;
    }

    /* BOM / 编码探测：取前 64 KB（开头若是纯英文，4 KB 窗口会误判成 UTF-8） */
    unsigned char *head = heap_caps_malloc(HEAD_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!head) head = heap_caps_malloc(HEAD_MAX, MALLOC_CAP_8BIT);
    size_t hn = head ? fread(head, 1, HEAD_MAX, s_f) : 0;
    fseek(s_f, 0, SEEK_SET);
    long skip = 0;
    if (hn >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF) skip = 3;
    s_utf8 = head ? looks_utf8(head + skip, hn - (size_t)skip) : true;
    if (head) free(head);

    s_cols = cols > 2 ? cols : 17;
    s_rows = rows > 1 ? rows : 10;
    s_off = skip;
    s_next = skip;
    s_hist_n = 0;
    s_last_eof = false;

    const char *bn = strrchr(path, '/');
    snprintf(s_name, sizeof(s_name), "%s", bn ? bn + 1 : path);

    ESP_LOGI(TAG, "open %s size=%ld utf8=%d grid=%dx%d", s_name, s_size, s_utf8 ? 1 : 0, s_cols, s_rows);
    return true;
}

void reader_close(void)
{
    if (s_f) fclose(s_f);
    s_f = NULL;
    s_size = 0;
    s_off = s_next = 0;
    s_hist_n = 0;
}

void reader_set_grid(int cols, int rows)
{
    if (cols > 2) s_cols = cols;
    if (rows > 1) s_rows = rows;
    s_hist_n = 0;
    /* 排版变了，旧偏移可能落在半行；回退到行首，换字号后不会从句子中间起页 */
    if (s_f && s_off > 0) {
        long a = align_to_line_start(s_off);
        if (a > 0 && a < s_size) { s_off = a; s_next = a; }
    }
}

const char *reader_name(void) { return s_name; }

int reader_render(char *out, size_t sz)
{
    if (!s_f || sz < 32) return 0;

    rdr_t *r = &s_rdr;
    memset(r, 0, sizeof(*r));
    r->f = s_f;
    r->push = -1;
    rb_seek(r, s_off);
    skip_blank(r);

    size_t o = 0;
    int rows = 0;
    char u8[4];
    uint32_t cps[64];

    while (rows < s_rows && o + 8 < sz) {
        bool eof = false;
        int n = fill_line(r, cps, s_cols, &eof);

        if (n > 0) {
            for (int i = 0; i < n; i++) {
                int nb = utf8_encode(cps[i], u8);
                for (int k = 0; k < nb && o + 2 < sz; k++) out[o++] = u8[k];
            }
        }
        if (o + 2 < sz) out[o++] = '\n';
        rows++;

        if (eof) { s_last_eof = true; break; }
    }

    out[o] = '\0';

    s_next = rb_tell(r);
    if (s_next < s_off) s_next = s_off;
    return (int)o;
}

bool reader_next(void)
{
    if (!s_f) return false;
    if (s_next <= s_off) return false;
    if (s_next >= s_size) return false;
    if (s_hist_n < HIST_MAX) s_hist[s_hist_n++] = s_off;
    s_off = s_next;
    return true;
}

bool reader_can_prev(void) { return s_off > 0; }

bool reader_prev(void)
{
    if (!s_f || s_off <= 0) return false;
    if (s_hist_n > 0) {
        s_off = s_hist[--s_hist_n];
        return true;
    }
    long p = back_page_start(s_off);
    if (p >= s_off) return false;
    s_off = p;
    return true;
}

int reader_percent(void)
{
    if (!s_f || s_size <= 0) return 0;
    long long p = (long long)s_off * 100 / s_size;
    if (p > 100) p = 100;
    return (int)p;
}

int reader_permille(void)
{
    if (!s_f || s_size <= 1) return 0;
    if (s_off <= 0) return 0;
    if (s_next >= s_size) return 1000;                 /* 已经在最后一页 */
    long long p = ((long long)s_off * 1000 + (s_size - 1) / 2) / (s_size - 1);
    if (p < 0) p = 0;
    if (p > 999) p = 999;
    return (int)p;
}

/* 按千分比跳转：pm = 0~1000，即 0.0%~100.0%，支持一位小数 */
bool reader_seek_permille(int pm)
{
    if (!s_f) return false;
    if (pm < 0) pm = 0;
    if (pm > 1000) pm = 1000;

    if (pm >= 1000) {
        /* 100.0% 要落在“最后一页的开头”，不能落到 EOF 后面变成空白页 */
        s_off = back_page_start(s_size);
    } else {
        long off = (long)((double)(s_size - 1) * pm / 1000.0);
        s_off = align_to_line_start(off);
        if (s_off >= s_size) s_off = back_page_start(s_size);   /* 对齐后越界，退一页 */
    }
    if (s_off < 0 || s_off >= s_size) s_off = 0;
    s_next = s_off;
    s_hist_n = 0;
    return true;
}

bool reader_seek_percent(int pct)
{
    return reader_seek_permille(pct * 10);
}

uint32_t reader_offset(void) { return (uint32_t)s_off; }

/* ================= 滚动模式（连续滚动） =================
 * 与整页模式共用同一套折行规则（每行 cols 个字符），所以两种模式
 * 看到的分行完全一致，切来切去不会错位。
 * 唯一区别：这里不做行首空白清理，保证“从任意行首开始渲染，后续
 * 每行起点都一样”，向上滚动补内容时才能精确拼接、不重不漏。
 */

long reader_size(void) { return s_size; }

int reader_flow(uint32_t off, int max_lines, char *out, size_t cap,
                uint32_t *line_off, int max_lo, uint32_t *end_off)
{
    if (end_off) *end_off = off;
    if (!s_f || cap < 64 || max_lines <= 0) return 0;

    rdr_t *r = &s_rdr;
    memset(r, 0, sizeof(*r));
    r->f = s_f;
    r->push = -1;
    rb_seek(r, (long)off);

    size_t o = 0;
    int lines = 0;
    bool eof = false;
    char u8[4];
    uint32_t cps[64];

    while (lines < max_lines && o + 8 < cap) {
        long ls = rb_tell(r);
        if (line_off && lines < max_lo) line_off[lines] = (uint32_t)(ls < 0 ? 0 : ls);

        int n = fill_line(r, cps, s_cols, &eof);
        if (n > 0) {
            for (int i = 0; i < n; i++) {
                int nb = utf8_encode(cps[i], u8);
                for (int k = 0; k < nb && o + 2 < cap; k++) out[o++] = u8[k];
            }
        }
        if (o + 1 < cap) out[o++] = '\n';
        lines++;
        if (eof) break;
    }

    out[o] = '\0';
    long e = rb_tell(r);
    if (e < (long)off) e = (long)off;
    if (end_off) *end_off = (uint32_t)e;
    return lines;
}

uint32_t reader_back_lines(uint32_t off, int lines)
{
    if (!s_f || (long)off <= 0 || lines <= 0) return 0;
    long p = (long)off;
    int left = lines;
    while (p > 0 && left > 0) {
        long q = back_page_start(p);               /* 一次退一页（s_rows 行） */
        if (q >= p) break;
        p = q;
        left -= s_rows;
    }
    return (uint32_t)p;
}

void reader_mark(uint32_t off)
{
    if ((long)off < 0) off = 0;
    if ((long)off > s_size) off = (uint32_t)(s_size > 0 ? s_size - 1 : 0);
    s_off = (long)off;
    s_next = (long)off;
}

bool reader_seek_offset(uint32_t off)
{
    if (!s_f) return false;
    if ((long)off >= s_size) return false;
    long o = (long)off;
    /* 书签/进度是行首偏移，正常不会切字；万一 NVS 里是旧值，也要往前贴到行首 */
    if (o > 0) o = align_to_line_start(o);
    if (o < 0 || o >= s_size) o = 0;
    s_off = o;
    s_next = s_off;
    s_hist_n = 0;
    return true;
}