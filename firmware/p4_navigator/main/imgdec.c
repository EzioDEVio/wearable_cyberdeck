/* Fallback image decoder (progressive JPEG, PNG) using stb_image (public domain),
 * with a box-filter downscale to RGB565 so huge phone photos fit the screen. */
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "imgdec.h"

static void *ps_malloc(size_t n)
{
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
}
static void *ps_realloc(void *p, size_t n)
{
    return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM);
}

#define STBI_MALLOC(sz)        ps_malloc(sz)
#define STBI_REALLOC(p, newsz) ps_realloc(p, newsz)
#define STBI_FREE(p)           free(p)
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "third_party/stb_image.h"

bool imgdec_load_fit(const uint8_t *data, size_t len, int maxw, int maxh, uint8_t **out, uint16_t *ow, uint16_t *oh)
{
    int w, h, n;
    if (!stbi_info_from_memory(data, (int)len, &w, &h, &n) || (long long)w * h > 16000000LL) {
        return false;                         /* unknown format or > 16 MP */
    }
    unsigned char *rgb = stbi_load_from_memory(data, (int)len, &w, &h, &n, 3);
    if (!rgb) {
        return false;
    }
    /* integer box-filter factor so the result fits maxw x maxh */
    int f = 1;
    while (w / f > maxw || h / f > maxh) {
        f++;
    }
    int dw = w / f, dh = h / f;
    uint16_t *dst = heap_caps_malloc((size_t)dw * dh * 2 + 64, MALLOC_CAP_SPIRAM);
    if (!dst) {
        free(rgb);
        return false;
    }
    for (int y = 0; y < dh; y++) {
        for (int x = 0; x < dw; x++) {
            unsigned r = 0, g = 0, b = 0;
            for (int yy = 0; yy < f; yy++) {
                const unsigned char *p = rgb + ((size_t)(y * f + yy) * w + x * f) * 3;
                for (int xx = 0; xx < f; xx++, p += 3) {
                    r += p[0];
                    g += p[1];
                    b += p[2];
                }
            }
            unsigned c = f * f;
            r /= c;
            g /= c;
            b /= c;
            dst[y * dw + x] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
    free(rgb);
    *out = (uint8_t *)dst;
    *ow = dw;
    *oh = dh;
    return true;
}
