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
static char  s_name[96];

static long s_hist[HIST_MAX];
static int  s_hist_n;

/* 文本编码：探测一次，整本沿用。UTF-16 有 BOM 直接认，UTF-8/GBK 靠试探分。
 * 之所以要单独区分 UTF-16：解码单元是 2 字节，换行符也是 2 字节，
 * 行首回扫和偏移对齐都得按单元走，否则同样的“半个字”问题会换个形式再来一遍。 */
enum { ENC_UTF8 = 0, ENC_GBK = 1, ENC_U16LE = 2, ENC_U16BE = 3 };
static int s_enc = ENC_UTF8;

static int nl_len(void) { return s_enc >= ENC_U16LE ? 2 : 1; }

/* 判断 p[i] 是不是换行符的起始字节（UTF-16 是 0A 00 / 00 0A 两字节） */
static bool nl_at(const unsigned char *p, long i, long n)
{
    if (s_enc == ENC_U16LE) return i + 1 < n && p[i] == 0x0A && p[i + 1] == 0x00;
    if (s_enc == ENC_U16BE) return i + 1 < n && p[i] == 0x00 && p[i + 1] == 0x0A;
    return p[i] == 0x0A;
}

/* UTF-16 的偏移必须落在一个 2 字节单元的边界上 */
static long enc_align(long off)
{
    if (s_enc >= ENC_U16LE && (off & 1)) off &= ~1L;
    return off;
}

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

    if (s_enc >= ENC_U16LE) {
        /* b1 已经是这个单元的第一个字节（LE 是低位，BE 是高位） */
        int b2u = rb_get(r);
        if (b2u < 0) { *cp = '?'; return 0; }
        uint32_t u = (s_enc == ENC_U16LE) ? (((uint32_t)b2u << 8) | (uint32_t)b1)
                                          : (((uint32_t)b1 << 8) | (uint32_t)b2u);
        if (u >= 0xD800 && u <= 0xDBFF) {          /* 代理对：一个汉字占 4 字节 */
            int c1 = rb_get(r), c2 = rb_get(r);
            if (c1 < 0 || c2 < 0) { *cp = '?'; return 0; }
            uint32_t u2 = (s_enc == ENC_U16LE) ? (((uint32_t)c2 << 8) | (uint32_t)c1)
                                               : (((uint32_t)c1 << 8) | (uint32_t)c2);
            if (u2 >= 0xDC00 && u2 <= 0xDFFF)
                u = 0x10000u + ((u - 0xD800u) << 10) + (u2 - 0xDC00u);
            else { *cp = '?'; return 0; }
        }
        *cp = u;
        return 0;
    }

    if (s_enc == ENC_UTF8) {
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

/* 统计一段字节里“不是合法 UTF-8”的字节数（越少越像 UTF-8）。
 * 不再要求 0 错误：一本 5 MB 的书只要在开头 64 KB 里串进一个坏字节，
 * 旧逻辑就会把整本按 GBK 解，结果满屏生僻字、句子全断。 */
static int probe_utf8(const unsigned char *b, size_t n)
{
    size_t i = 0;
    int bad = 0;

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
        i += (size_t)need + 1;
    }
    return bad;
}

/* 统计按 GBK 解时不合法的双字节数（首字节 81~FE，尾字节 40~FE 且非 7F） */
static int probe_gbk(const unsigned char *b, size_t n)
{
    size_t i = 0;
    int bad = 0;

    while (i < n) {
        unsigned char c = b[i];
        if (c < 0x80) { i++; continue; }
        if (i + 1 >= n) break;
        unsigned char t = b[i + 1];
        if (c >= 0x81 && c <= 0xFE && t >= 0x40 && t <= 0xFE && t != 0x7F) i += 2;
        else { bad++; i++; }
    }
    return bad;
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
            if (nl_at(win, i, n)) return enc_align(start + i + nl_len());
        }
        if (start == 0) break;
    }

    /* 前面整段没有换行（超长段）：向后找最近的换行，宁愿少显示几行也不能从半个字开始 */
    for (long w = 2048; w <= WIN_MAX; w *= 2) {
        fseek(s_f, off, SEEK_SET);
        long n = (long)fread(win, 1, (size_t)w, s_f);
        for (long i = 0; i < n; i++) {
            if (nl_at(win, i, n)) return enc_align(off + i + nl_len());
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
            if (nl_at(win, i, n)) {
                if (++cnt >= s_rows) { ret = enc_align(start + i + nl_len()); break; }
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
            /* 段落的最后一行正好排满 maxc 个字时，段尾的换行符就卡在这里：
             * 如果只回到行首不消费它，下一次 fill_line 会立刻读到 '\n' 并返回 0 个字符，
             * 屏幕上就多出一条空白行（页里会看到「两行字中间空了一行」，还少吃一行正文）。
             * 这里按编码步长把这个段尾换行吃掉（UTF-16 一次 2 字节，CRLF 成对吃），
             * 但遇到第二个换行就停下——源码里段落之间的空行是排版，不能一起吃掉。 */
            if (has2 && (c2 == '\n' || c2 == '\r')) {
                uint32_t cp = 0;
                if (decode_char(r, &cp) >= 0 && cp == '\r') {   /* CRLF：再看一个是不是 '\n' */
                    long before = rb_tell(r);
                    if (decode_char(r, &cp) < 0 || cp != '\n') rb_seek(r, before);
                }
            }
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
    s_enc = ENC_UTF8;
    if (hn >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF) {
        s_enc = ENC_UTF8; skip = 3;
    } else if (hn >= 2 && head[0] == 0xFF && head[1] == 0xFE) {
        s_enc = ENC_U16LE; skip = 2;
    } else if (hn >= 2 && head[0] == 0xFE && head[1] == 0xFF) {
        s_enc = ENC_U16BE; skip = 2;
    } else {
        /* 没 BOM 再试探：先看是不是 UTF-16（汉字在 UTF-16 里必有一个 00 字节） */
        long z = 0;
        for (size_t i = 0; i < hn && i < 4096; i++) if (head[i] == 0) z++;
        if (hn >= 8 && z > (long)(hn < 4096 ? hn : 4096) / 8 &&
            ((head[0] != 0 && head[1] == 0) || (head[0] == 0 && head[1] != 0))) {
            s_enc = (head[0] != 0 && head[1] == 0) ? ENC_U16LE : ENC_U16BE;
        } else {
            const unsigned char *p = head + skip;
            size_t pn = hn - (size_t)skip;
            int ub = p ? probe_utf8(p, pn) : 0;
            int gb = p ? probe_gbk(p, pn) : 0;
            if (ub == 0) s_enc = ENC_UTF8;
            /* 只坏几个字节就仍按 UTF-8：容忍脏字节，总比整本翻车强 */
            else if (ub <= 8 && (size_t)ub * 500 < pn) s_enc = ENC_UTF8;
            else if (gb == 0) s_enc = ENC_GBK;
            else s_enc = (ub < gb) ? ENC_UTF8 : ENC_GBK;
        }
    }
    if (head) free(head);

    s_cols = cols > 2 ? cols : 17;
    s_rows = rows > 1 ? rows : 10;
    s_off = skip;
    s_next = skip;
    s_hist_n = 0;

    const char *bn = strrchr(path, '/');
    snprintf(s_name, sizeof(s_name), "%s", bn ? bn + 1 : path);

    ESP_LOGI(TAG, "open %s size=%ld enc=%d grid=%dx%d", s_name, s_size, s_enc, s_cols, s_rows);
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

        if (eof) break;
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
    o = enc_align(o);
    if (o < 0 || o >= s_size) o = 0;
    s_off = o;
    s_next = s_off;
    s_hist_n = 0;
    return true;
}