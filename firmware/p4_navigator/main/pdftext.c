/*
 * Minimal PDF text extractor: walks content streams (inflating FlateDecode with the
 * ROM miniz), and collects text shown by Tj / TJ / ' / " operators.
 * Works for most text PDFs with standard fonts; pictures and CID-encoded fonts are skipped.
 */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "esp_heap_caps.h"
#include "miniz.h"
#include "pdftext.h"

typedef struct {
    char *out;
    size_t cap, len;
} sbuf_t;

static void put(sbuf_t *b, char c)
{
    if (b->len + 1 >= b->cap) {
        return;
    }
    char last = b->len ? b->out[b->len - 1] : '\n';
    char prev = b->len > 1 ? b->out[b->len - 2] : '\n';
    if (c == ' ' && (last == ' ' || last == '\n')) {
        return;
    }
    if (c == '\n' && last == ' ') {
        b->out[b->len - 1] = '\n';
        return;
    }
    if (c == '\n' && last == '\n' && prev == '\n') {
        return;
    }
    b->out[b->len++] = c;
    b->out[b->len] = 0;
}

static void put_char_code(sbuf_t *b, unsigned c)
{
    if (c >= 32 && c < 127) {
        put(b, (char)c);
    } else if (c == 0x92 || c == 0x91) {
        put(b, '\'');
    } else if (c == 0x93 || c == 0x94) {
        put(b, '"');
    } else if (c == 0x96 || c == 0x97) {
        put(b, '-');
    } else if (c >= 0xA0) {
        put(b, ' ');
    }
}

/* parse a (literal) string starting after '(' ; returns pointer after ')' */
static const char *lit_string(const char *p, const char *end, sbuf_t *b, bool emit)
{
    int depth = 1;
    while (p < end && depth > 0) {
        char c = *p++;
        if (c == '\\' && p < end) {
            char e = *p++;
            switch (e) {
            case 'n': if (emit) put(b, '\n'); break;
            case 'r': break;
            case 't': if (emit) put(b, ' '); break;
            case '(': case ')': case '\\': if (emit) put(b, e); break;
            default:
                if (e >= '0' && e <= '7') {
                    unsigned v = e - '0';
                    for (int k = 0; k < 2 && p < end && *p >= '0' && *p <= '7'; k++) {
                        v = v * 8 + (*p++ - '0');
                    }
                    if (emit) {
                        put_char_code(b, v);
                    }
                }
                break;
            }
            continue;
        }
        if (c == '(') {
            depth++;
        } else if (c == ')') {
            if (--depth == 0) {
                break;
            }
        }
        if (emit && depth > 0) {
            put_char_code(b, (unsigned char)c);
        }
    }
    return p;
}

static const char *hex_string(const char *p, const char *end, sbuf_t *b, bool emit)
{
    int hi = -1;
    while (p < end && *p != '>') {
        char c = *p++;
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) {
            continue;
        }
        if (hi < 0) {
            hi = v;
        } else {
            if (emit) {
                put_char_code(b, (unsigned)(hi * 16 + v));
            }
            hi = -1;
        }
    }
    return p < end ? p + 1 : p;
}

static void parse_content(const char *p, size_t n, sbuf_t *b)
{
    const char *end = p + n;
    while (p < end) {
        char c = *p;
        if (c == '(') {
            p = lit_string(p + 1, end, b, true);
        } else if (c == '<' && p + 1 < end && p[1] != '<') {
            p = hex_string(p + 1, end, b, true);
        } else if (c == '[') {           /* TJ array: strings and kerning numbers */
            p++;
            while (p < end && *p != ']') {
                if (*p == '(') {
                    p = lit_string(p + 1, end, b, true);
                } else if (*p == '<') {
                    p = hex_string(p + 1, end, b, true);
                } else if (*p == '-' || (*p >= '0' && *p <= '9')) {
                    double v = strtod(p, (char **)&p);
                    if (v < -180) {
                        put(b, ' ');
                    }
                    continue;
                } else {
                    p++;
                }
            }
            p++;
        } else if ((c == 'T' && p + 1 < end && (p[1] == '*' || p[1] == 'd' || p[1] == 'D')) ||
                   (c == 'E' && p + 1 < end && p[1] == 'T') || c == '\'' || c == '"') {
            /* line moves / end of text object -> new line */
            if (c == 'T' && (p[1] == 'd' || p[1] == 'D')) {
                /* look back for the y offset: "tx ty Td" */
                const char *q = p - 1;
                while (q > p - 40 && q[0] == ' ') {
                    q--;
                }
                while (q > p - 40 && (*q == '.' || *q == '-' || (*q >= '0' && *q <= '9'))) {
                    q--;
                }
                double ty = strtod(q + 1, NULL);
                put(b, (ty > 0.5 || ty < -0.5) ? '\n' : ' ');
            } else {
                put(b, '\n');
            }
            p += (c == '\'' || c == '"') ? 1 : 2;
        } else if (c == '%') {
            while (p < end && *p != '\n' && *p != '\r') {
                p++;
            }
        } else {
            p++;
        }
    }
}

static const uint8_t *find(const uint8_t *h, size_t hl, const char *needle)
{
    size_t nl = strlen(needle);
    for (size_t i = 0; i + nl <= hl; i++) {
        if (h[i] == (uint8_t)needle[0] && !memcmp(h + i, needle, nl)) {
            return h + i;
        }
    }
    return NULL;
}

bool pdf_extract_text(const uint8_t *pdf, size_t len, char *out, size_t cap, int *pages)
{
    if (len < 8 || memcmp(pdf, "%PDF", 4)) {
        return false;
    }
    sbuf_t b = {.out = out, .cap = cap, .len = 0};
    out[0] = 0;
    /* page count: "/Type /Page" not followed by 's' */
    int pg = 0;
    for (const uint8_t *q = pdf; (q = find(q, len - (q - pdf), "/Page")) != NULL; q += 5) {
        if (q + 5 < pdf + len && q[5] != 's' && q > pdf + 6 && find(q - 8, 8, "Type")) {
            pg++;
        }
    }
    *pages = pg;

    const uint8_t *p = pdf;
    while (b.len + 64 < cap) {
        const uint8_t *s = find(p, len - (p - pdf), "stream");
        if (!s) {
            break;
        }
        if (s > pdf + 3 && s[-1] == 'd' && s[-2] == 'n') {      /* "endstream" */
            p = s + 6;
            continue;
        }
        const uint8_t *dict_start = s > pdf + 600 ? s - 600 : pdf;
        const uint8_t *d = NULL;
        for (const uint8_t *q = s; q > dict_start; q--) {     /* nearest "<<" before stream */
            if (q[0] == '<' && q[1] == '<') {
                d = q;
                break;
            }
        }
        size_t dlen = d ? (size_t)(s - d) : 0;
        const uint8_t *data = s + 6;
        if (data < pdf + len && *data == '\r') {
            data++;
        }
        if (data < pdf + len && *data == '\n') {
            data++;
        }
        const uint8_t *e = find(data, len - (data - pdf), "endstream");
        if (!e) {
            break;
        }
        p = e + 9;
        bool skip = d && (find(d, dlen, "/Image") || find(d, dlen, "/FontFile") || find(d, dlen, "/Length1") ||
                          find(d, dlen, "/XRef") || find(d, dlen, "/ObjStm") || find(d, dlen, "/Metadata"));
        if (skip) {
            continue;
        }
        bool flate = d && find(d, dlen, "/FlateDecode");
        size_t n = e - data;
        if (flate) {
            size_t ocap = n * 8 + 4096;
            for (int attempt = 0; attempt < 3; attempt++, ocap *= 4) {
                char *buf = heap_caps_malloc(ocap, MALLOC_CAP_SPIRAM);
                if (!buf) {
                    break;
                }
                size_t got = tinfl_decompress_mem_to_mem(buf, ocap, data, n, TINFL_FLAG_PARSE_ZLIB_HEADER);
                if (got != TINFL_DECOMPRESS_MEM_TO_MEM_FAILED) {
                    if (find((uint8_t *)buf, got, "BT")) {
                        parse_content(buf, got, &b);
                    }
                    free(buf);
                    break;
                }
                free(buf);
            }
        } else if (find(data, n, "BT")) {
            parse_content((const char *)data, n, &b);
        }
    }
    return b.len > 0;
}
