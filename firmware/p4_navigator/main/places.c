/* Offline place search over /sdcard/maps/places.txt (built by tools/build_places.py).
 * Line format: name \t lat \t lon \t kind \t near */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "geo.h"
#include "storage.h"
#include "places.h"

#define PLACES_FILE "/sdcard/maps/places.txt"

static char *s_buf;
static size_t s_len;

static bool load(void)
{
    if (s_buf) {
        return true;
    }
    if (!g_sd_mounted) {
        return false;
    }
    struct stat st;
    if (stat(PLACES_FILE, &st) != 0 || st.st_size <= 0) {
        return false;
    }
    s_buf = heap_caps_malloc(st.st_size + 1, MALLOC_CAP_SPIRAM);
    if (!s_buf) {
        return false;
    }
    FILE *f = fopen(PLACES_FILE, "r");
    if (!f) {
        free(s_buf);
        s_buf = NULL;
        return false;
    }
    s_len = fread(s_buf, 1, st.st_size, f);
    fclose(f);
    s_buf[s_len] = 0;
    ESP_LOGI("places", "loaded %u bytes", (unsigned)s_len);
    return true;
}

/* 0 = name starts with q, 1 = a word starts with q, 2 = q inside a word, -1 = no match */
static int match(const char *name, int nlen, const char *q, int qlen)
{
    for (int i = 0; i + qlen <= nlen; i++) {
        int k = 0;
        while (k < qlen && tolower((unsigned char)name[i + k]) == q[k]) {
            k++;
        }
        if (k == qlen) {
            return i == 0 ? 0 : (name[i - 1] == ' ' ? 1 : 2);
        }
    }
    return -1;
}

int places_search(const char *query, place_t *out, int max, double rlat, double rlon)
{
    if (!load()) {
        return -1;
    }
    char q[48];
    int ql = 0;
    for (const char *p = query; *p && ql < (int)sizeof(q) - 1; p++) {
        q[ql++] = (char)tolower((unsigned char)*p);
    }
    q[ql] = 0;
    while (ql && q[ql - 1] == ' ') {
        q[--ql] = 0;
    }
    if (ql < 2) {
        return 0;
    }
    /* a service word ("hospital", "gas"...) also lists every place of that kind, nearest first */
    static const struct { const char *w; char k; } KW[] = {
        {"hospital", 'H'}, {"er", 'H'}, {"fuel", 'F'}, {"gas", 'F'}, {"police", 'P'}, {"fire", 'R'},
        {"pharmacy", 'X'}, {"shelter", 'L'}, {"grocery", 'G'}, {"supermarket", 'G'}, {"food", 'G'},
    };
    char want = 0;
    for (int i = 0; i < (int)(sizeof(KW) / sizeof(KW[0])); i++) {
        if (!strcmp(q, KW[i].w)) {
            want = KW[i].k;
        }
    }
    int n = 0;
    double rank[PLACES_MAX_RESULTS];
    if (max > PLACES_MAX_RESULTS) {
        max = PLACES_MAX_RESULTS;
    }
    char *line = s_buf;
    while (line < s_buf + s_len) {
        char *end = strchr(line, '\n');
        if (!end) {
            end = s_buf + s_len;
        }
        char *tab = memchr(line, '\t', end - line);
        if (tab) {
            int m = match(line, tab - line, q, ql);
            bool exact = m == 0 && tab - line == ql;
            if (m < 0 && want) {
                const char *k = memchr(tab + 1, '\t', end - tab - 1);
                k = k ? memchr(k + 1, '\t', end - k - 1) : NULL;
                if (k && k[1] == want) {
                    m = 1;
                }
            }
            if (m >= 0) {
                place_t p = {0};
                int nl = tab - line < (int)sizeof(p.name) - 1 ? tab - line : (int)sizeof(p.name) - 1;
                memcpy(p.name, line, nl);
                char kind = 'S';
                char near[32] = "";
                char rest[96];
                int rl = end - tab - 1 < (int)sizeof(rest) - 1 ? end - tab - 1 : (int)sizeof(rest) - 1;
                memcpy(rest, tab + 1, rl);
                rest[rl] = 0;
                if (sscanf(rest, "%lf\t%lf\t%c\t%31[^\t\r\n]", &p.lat, &p.lon, &kind, near) >= 3) {
                    p.kind = kind;
                    snprintf(p.near, sizeof(p.near), "%s", near);
                    double d = geo_distance_m(rlat, rlon, p.lat, p.lon);
                    p.dist_m = d;
                    /* towns rank above streets, exact starts above partial matches, then nearest */
                    double r = (exact ? 0 : (m + 1) * 1e7) + (kind == 'T' ? 0 : 2e6) + d;
                    if (n < max || r < rank[n - 1]) {
                        int i = n < max ? n++ : n - 1;
                        while (i > 0 && rank[i - 1] > r) {
                            rank[i] = rank[i - 1];
                            out[i] = out[i - 1];
                            i--;
                        }
                        rank[i] = r;
                        out[i] = p;
                    }
                }
            }
        }
        line = end + 1;
    }
    return n;
}

const char *places_kind_name(char k)
{
    switch (k) {
    case 'T': return "town";
    case 'S': return "street";
    case 'H': return "hospital";
    case 'F': return "fuel";
    case 'P': return "police";
    case 'R': return "fire stn";
    case 'X': return "pharmacy";
    case 'L': return "shelter";
    case 'G': return "grocery";
    default:  return "place";
    }
}
