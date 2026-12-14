#include "gbk.h"

uint16_t gbk_lookup(uint8_t lead, uint8_t trail)
{
    if (lead < 0x81 || lead > 0xFE || trail < 0x40 || trail == 0x7F || trail > 0xFE) {
        return 0;
    }
    int idx = (lead - 0x81) * 190 + ((trail < 0x7F) ? (trail - 0x40) : (trail - 0x41));
    return g_gbk_to_unicode[idx];
}

int utf8_encode(uint32_t cp, char *out)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int gbk_to_utf8(const uint8_t *in, size_t n, char *out, size_t osz)
{
    size_t o = 0;
    size_t i = 0;
    while (i < n) {
        uint16_t cp = 0;
        if (gbk_is_lead(in[i])) {
            uint8_t trail = (i + 1 < n) ? in[i + 1] : 0;
            cp = gbk_lookup(in[i], trail);
            i += 2;
        } else {
            cp = in[i];
            i += 1;
        }
        if (cp == 0) {
            cp = '?';
        }
        char tmp[3];
        int len = utf8_encode(cp, tmp);
        if (o + len + 1 > osz) {
            break;
        }
        for (int k = 0; k < len; k++) {
            out[o++] = tmp[k];
        }
    }
    out[o] = '\0';
    return (int)o;
}