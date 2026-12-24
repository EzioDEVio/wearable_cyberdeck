#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <dirent.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <math.h>
#include "imgdec.h"
#include "maptiles.h"
#include "net.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"

/* USGS National Map imagery: US public domain, so tiles may be cached offline.
 * Used only to fill tiles that are missing from the SD card while WiFi is up. */
#define TILE_URL "https://basemap.nationalmap.gov/arcgis/rest/services/USGSImageryOnly/MapServer/tile/%d/%d/%d"
#define TILE_ZMAX_ONLINE 16

#define CACHE_N   48
#define MAP_DIR   "/sdcard/maps"

typedef struct {
    int z, x, y;
    uint8_t state;            /* 0 empty, 1 loading, 2 ready, 3 missing */
    uint32_t used;
    uint32_t miss_ms;         /* when it was found missing (retried later, e.g. once WiFi is up) */
    uint8_t *px;
    lv_image_dsc_t dsc;
} tile_t;

typedef struct {
    int z, x, y;
    uint32_t gen;
} req_t;

/* rendered street-map styles: /sdcard/maps/<style>/{z}/{x}/{y}.r565 */
static const char *STYLE_DIR[MAP_STYLE_N] = {"amber", "night", "street"};
static volatile int s_style;
static volatile int s_pack_idx;
static map_area_t s_areas[MAP_MAX_AREAS];
static int s_area_n = -1;
static volatile uint32_t s_gen;

static tile_t s_cache[CACHE_N];
static SemaphoreHandle_t s_lock;
static QueueHandle_t s_q;
static uint32_t s_tick, s_rev;
static int s_zmin, s_zmax;

static tile_t *find(int z, int x, int y)
{
    for (int i = 0; i < CACHE_N; i++) {
        if (s_cache[i].state && s_cache[i].z == z && s_cache[i].x == x && s_cache[i].y == y) {
            return &s_cache[i];
        }
    }
    return NULL;
}

static tile_t *victim(void)
{
    tile_t *v = NULL;
    for (int i = 0; i < CACHE_N; i++) {
        tile_t *t = &s_cache[i];
        if (t->state == 0) {
            return t;
        }
        if (t->state != 1 && (!v || t->used < v->used)) {
            v = t;
        }
    }
    return v;
}

static bool load_file(const char *path, uint8_t **out)
{
    size_t pl = strlen(path);
    if (pl > 5 && !strcmp(path + pl - 5, ".r565")) {
        /* pre-rendered tile: raw 256x256 RGB565, straight into PSRAM */
        FILE *f = fopen(path, "rb");
        if (!f) {
            return false;
        }
        uint8_t *px = heap_caps_malloc(MAP_TILE * MAP_TILE * 2, MALLOC_CAP_SPIRAM);
        bool ok = px && fread(px, 1, MAP_TILE * MAP_TILE * 2, f) == MAP_TILE * MAP_TILE * 2;
        fclose(f);
        if (!ok) {
            free(px);
            return false;
        }
        *out = px;
        return true;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *in = len > 0 && len < 2 * 1024 * 1024 ? heap_caps_malloc(len, MALLOC_CAP_SPIRAM) : NULL;
    bool ok = in && fread(in, 1, len, f) == (size_t)len;
    fclose(f);
    uint16_t w = 0, h = 0;
    uint8_t *px = NULL;
    ok = ok && imgdec_load_fit(in, len, MAP_TILE, MAP_TILE, &px, &w, &h) && w == MAP_TILE && h == MAP_TILE;
    free(in);
    if (!ok) {
        free(px);
        return false;
    }
    *out = px;
    return true;
}

static void mkdirs(const char *path)
{
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0775);
            *p = '/';
        }
    }
}

/* fetch one tile over WiFi and store it on the SD card */
static SemaphoreHandle_t s_dl_lock;

static bool download_tile_locked(int z, int x, int y, char *path);

/* one download at a time, and only while there is on-chip RAM to spare:
 * the WiFi link (SDIO to the C6) needs internal DMA memory to stay alive */
static bool download_tile(int z, int x, int y, char *path)
{
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) < 48 * 1024) {
        return false;
    }
    if (!s_dl_lock) {
        return false;
    }
    xSemaphoreTake(s_dl_lock, portMAX_DELAY);
    bool ok = download_tile_locked(z, x, y, path);
    xSemaphoreGive(s_dl_lock);
    return ok;
}

static bool download_tile_locked(int z, int x, int y, char *path)
{
    net_status_t ns;
    net_get_status(&ns);
    if (ns.state != NET_CONNECTED || z > TILE_ZMAX_ONLINE) {
        return false;
    }
    char url[160];
    snprintf(url, sizeof(url), TILE_URL, z, y, x);
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
        .user_agent = "cyberdeck-map/1.0",
        .buffer_size = 2048,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return false;
    }
    bool ok = false;
    uint8_t *buf = heap_caps_malloc(256 * 1024, MALLOC_CAP_SPIRAM);
    if (buf && esp_http_client_open(c, 0) == ESP_OK) {
        esp_http_client_fetch_headers(c);
        int status = esp_http_client_get_status_code(c);
        int total = 0, n;
        while (total < 256 * 1024 && (n = esp_http_client_read(c, (char *)buf + total, 256 * 1024 - total)) > 0) {
            total += n;
        }
        /* the service mixes JPEG and PNG tiles; store with the matching extension */
        bool jpg = total > 2 && buf[0] == 0xFF && buf[1] == 0xD8;
        bool png = total > 4 && buf[0] == 0x89 && buf[1] == 'P';
        if (status == 200 && total > 800 && (jpg || png)) {
            if (png) {
                char *dot = strrchr(path, '.');
                strcpy(dot, ".png");
            }
            mkdirs(path);
            FILE *f = fopen(path, "wb");
            if (f) {
                ok = fwrite(buf, 1, total, f) == (size_t)total;
                fclose(f);
            }
        }
    }
    esp_http_client_cleanup(c);
    free(buf);
    return ok;
}

static void worker(void *arg)
{
    req_t r;
    char path[96];
    while (1) {
        if (xQueueReceive(s_q, &r, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        uint8_t *px = NULL;
        bool found = false;
        if (r.gen != s_gen) {
            continue;                 /* style changed while queued */
        }
        struct stat st0;
        /* per-pack folder first: maps/<style>/<pack>/z/x/y.r565, then maps/<style>/z/x/y.r565 */
        if (s_area_n > 0 && s_pack_idx < s_area_n) {
            snprintf(path, sizeof(path), MAP_DIR "/%s/%s/%d/%d/%d.r565", STYLE_DIR[s_style], s_areas[s_pack_idx].name, r.z, r.x, r.y);
            if (stat(path, &st0) == 0) {
                found = true;
                if (!load_file(path, &px)) {
                    px = NULL;
                }
            }
        }
        if (!found) {
            snprintf(path, sizeof(path), MAP_DIR "/%s/%d/%d/%d.r565", STYLE_DIR[s_style], r.z, r.x, r.y);
            if (stat(path, &st0) == 0) {
                found = true;
                if (!load_file(path, &px)) {
                    px = NULL;
                }
            }
        }
        static const char *ext[] = {"r565", "png", "jpg", "jpeg"};
        for (int e = 0; e < 4 && !found; e++) {
            snprintf(path, sizeof(path), MAP_DIR "/%d/%d/%d.%s", r.z, r.x, r.y, ext[e]);
            struct stat st;
            if (stat(path, &st) == 0) {
                found = true;
                if (!load_file(path, &px)) {
                    ESP_LOGW("maptiles", "decode failed: %s (%ld bytes)", path, (long)st.st_size);
                    px = NULL;
                } else {
                    static int logged;
                    if (logged++ < 3) {
                        ESP_LOGI("maptiles", "loaded %s", path);
                    }
                }
            }
        }
        if (!found && 0) {
            snprintf(path, sizeof(path), MAP_DIR "/%d/%d/%d.jpg", r.z, r.x, r.y);
            if (download_tile(r.z, r.x, r.y, path) && load_file(path, &px)) {
                s_zmax = s_zmax < r.z ? r.z : s_zmax;
                s_zmin = (!s_zmin || s_zmin > r.z) ? r.z : s_zmin;
            }
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        tile_t *t = find(r.z, r.x, r.y);
        if (t && t->state == 1 && r.gen == s_gen) {
            if (px) {
                t->px = px;
                memset(&t->dsc, 0, sizeof(t->dsc));
                t->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
                t->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
                t->dsc.header.w = MAP_TILE;
                t->dsc.header.h = MAP_TILE;
                t->dsc.header.stride = MAP_TILE * 2;
                t->dsc.data = px;
                t->dsc.data_size = MAP_TILE * MAP_TILE * 2;
                t->state = 2;
                px = NULL;
            } else {
                t->state = 3;
                t->miss_ms = (uint32_t)(esp_timer_get_time() / 1000);
            }
            s_rev++;
        }
        xSemaphoreGive(s_lock);
        free(px);
    }
}

static void load_areas(void)
{
    s_area_n = 0;
    FILE *f = fopen(MAP_DIR "/areas.txt", "r");
    if (!f) {
        return;
    }
    char line[160];
    while (fgets(line, sizeof(line), f) && s_area_n < MAP_MAX_AREAS) {
        map_area_t *a = &s_areas[s_area_n];
        if (sscanf(line, "%23s %lf %lf %lf %lf %d %d", a->name, &a->s, &a->w, &a->n, &a->e, &a->zmin, &a->zmax) == 7) {
            s_area_n++;
        }
    }
    fclose(f);
    ESP_LOGI("maptiles", "%d map area(s) on the SD card", s_area_n);
}

int maptiles_areas(const map_area_t **out)
{
    static uint32_t last_try;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (s_area_n < 0 || (s_area_n == 0 && now - last_try > 5000)) {
        last_try = now;
        load_areas();
    }
    *out = s_areas;
    return s_area_n;
}

static void scan_zooms(void)
{
    s_zmin = 0;
    s_zmax = 0;
    DIR *d = opendir(MAP_DIR);
    if (!d) {
        return;
    }
    struct dirent *de;
    while ((de = readdir(d))) {
        int z = atoi(de->d_name);
        if (de->d_name[0] >= '0' && de->d_name[0] <= '9' && z <= 20) {
            if (!s_zmax || z > s_zmax) {
                s_zmax = z;
            }
            if (!s_zmin || z < s_zmin) {
                s_zmin = z;
            }
        }
    }
    closedir(d);
}

/* ---------------- area prefetch over WiFi (fills the SD card without removing it) */
static volatile bool s_pf_run, s_pf_cancel;
static volatile uint32_t s_pf_done, s_pf_total, s_pf_new, s_pf_fail;
static double s_pf_s, s_pf_w, s_pf_n, s_pf_e;
static int s_pf_zmin, s_pf_zmax;
static TaskHandle_t s_pf_task;

static void tile_of(double lat, double lon, int z, int *x, int *y)
{
    double n = (double)(1 << z);
    double s = sin(lat * M_PI / 180.0);
    int tx = (int)((lon + 180.0) / 360.0 * n);
    int ty = (int)((0.5 - log((1 + s) / (1 - s)) / (4 * M_PI)) * n);
    *x = tx < 0 ? 0 : tx >= (1 << z) ? (1 << z) - 1 : tx;
    *y = ty < 0 ? 0 : ty >= (1 << z) ? (1 << z) - 1 : ty;
}

static uint32_t count_tiles(void)
{
    uint32_t c = 0;
    for (int z = s_pf_zmin; z <= s_pf_zmax; z++) {
        int x0, y0, x1, y1;
        tile_of(s_pf_n, s_pf_w, z, &x0, &y0);
        tile_of(s_pf_s, s_pf_e, z, &x1, &y1);
        c += (uint32_t)(x1 - x0 + 1) * (y1 - y0 + 1);
    }
    return c;
}

static void prefetch_task(void *arg)
{
    char path[96];
    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (int z = s_pf_zmin; z <= s_pf_zmax && !s_pf_cancel; z++) {
            int x0, y0, x1, y1;
            tile_of(s_pf_n, s_pf_w, z, &x0, &y0);
            tile_of(s_pf_s, s_pf_e, z, &x1, &y1);
            for (int x = x0; x <= x1 && !s_pf_cancel; x++) {
                for (int y = y0; y <= y1 && !s_pf_cancel; y++) {
                    struct stat st;
                    bool have = false;
                    static const char *ext[] = {"jpg", "png"};
                    for (int e = 0; e < 2 && !have; e++) {
                        snprintf(path, sizeof(path), MAP_DIR "/%d/%d/%d.%s", z, x, y, ext[e]);
                        have = stat(path, &st) == 0;
                    }
                    if (!have) {
                        snprintf(path, sizeof(path), MAP_DIR "/%d/%d/%d.jpg", z, x, y);
                        if (download_tile(z, x, y, path)) {
                            s_pf_new++;
                        } else {
                            s_pf_fail++;
                            net_status_t ns;
                            net_get_status(&ns);
                            if (ns.state != NET_CONNECTED) {
                                s_pf_cancel = true;      /* WiFi dropped: stop, resume later */
                            }
                        }
                        vTaskDelay(pdMS_TO_TICKS(40));
                    }
                    s_pf_done++;
                }
            }
            if (s_zmax < z) {
                s_zmax = z;
            }
            if (!s_zmin || s_zmin > z) {
                s_zmin = z;
            }
        }
        s_pf_run = false;
    }
}

int maptiles_prefetch(double s, double w, double n, double e, int zmin, int zmax)
{
    if (s_pf_run || !s_pf_task) {
        return -1;
    }
    s_pf_s = s;
    s_pf_w = w;
    s_pf_n = n;
    s_pf_e = e;
    s_pf_zmin = zmin;
    s_pf_zmax = zmax;
    s_pf_total = count_tiles();
    s_pf_done = s_pf_new = s_pf_fail = 0;
    s_pf_cancel = false;
    s_pf_run = true;
    xTaskNotifyGive(s_pf_task);
    return (int)s_pf_total;
}

uint32_t maptiles_prefetch_estimate(double s, double w, double n, double e, int zmin, int zmax)
{
    if (s_pf_run) {
        return 0;
    }
    s_pf_s = s;
    s_pf_w = w;
    s_pf_n = n;
    s_pf_e = e;
    s_pf_zmin = zmin;
    s_pf_zmax = zmax;
    return count_tiles();
}

bool maptiles_prefetch_status(uint32_t *done, uint32_t *total, uint32_t *fresh, uint32_t *failed)
{
    *done = s_pf_done;
    *total = s_pf_total;
    *fresh = s_pf_new;
    *failed = s_pf_fail;
    return s_pf_run;
}

void maptiles_prefetch_cancel(void)
{
    s_pf_cancel = true;
}

void maptiles_init(void)
{
    if (s_lock) {
        return;
    }
    xTaskCreate(prefetch_task, "mapfetch", 8192, NULL, 2, &s_pf_task);
    s_lock = xSemaphoreCreateMutex();
    s_dl_lock = xSemaphoreCreateMutex();
    s_q = xQueueCreate(32, sizeof(req_t));
    xTaskCreate(worker, "maptiles", 12288, NULL, 3, NULL);
}

const lv_image_dsc_t *maptiles_get(int z, int x, int y, bool *missing)
{
    *missing = false;
    if (!s_lock) {
        return NULL;
    }
    int n = 1 << z;
    if (y < 0 || y >= n) {
        *missing = true;
        return NULL;
    }
    x = ((x % n) + n) % n;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    tile_t *t = find(z, x, y);
    const lv_image_dsc_t *ret = NULL;
    if (t) {
        t->used = ++s_tick;
        if (t->state == 2) {
            ret = &t->dsc;
        } else if (t->state == 3) {
            *missing = true;
            if ((uint32_t)(esp_timer_get_time() / 1000) - t->miss_ms > 30000) {
                req_t r = {z, x, y, s_gen};
                if (xQueueSend(s_q, &r, 0) == pdTRUE) {
                    t->state = 1;
                }
            }
        }
    } else {
        t = victim();
        if (t) {
            free(t->px);
            t->px = NULL;
            t->z = z;
            t->x = x;
            t->y = y;
            t->state = 1;
            t->used = ++s_tick;
            req_t r = {z, x, y, s_gen};
            if (xQueueSend(s_q, &r, 0) != pdTRUE) {
                t->state = 0;           /* queue full: ask again next frame */
            }
        }
    }
    xSemaphoreGive(s_lock);
    return ret;
}

const lv_image_dsc_t *maptiles_peek(int z, int x, int y)
{
    if (!s_lock || z < 0) {
        return NULL;
    }
    int n = 1 << z;
    if (y < 0 || y >= n) {
        return NULL;
    }
    x = ((x % n) + n) % n;
    const lv_image_dsc_t *ret = NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    tile_t *t = find(z, x, y);
    if (t && t->state == 2) {
        t->used = ++s_tick;
        ret = &t->dsc;
    }
    xSemaphoreGive(s_lock);
    return ret;
}

uint32_t maptiles_rev(void)
{
    return s_rev;
}

void maptiles_zoom_range(int *zmin, int *zmax)
{
    if (!s_zmax) {
        scan_zooms();
    }
    *zmin = s_zmin;
    *zmax = s_zmax;
}

static void flush_locked(void)
{
    s_gen++;
    for (int i = 0; i < CACHE_N; i++) {
        if (s_cache[i].state == 2) {
            free(s_cache[i].px);
        }
        s_cache[i].px = NULL;
        s_cache[i].state = 0;
    }
    s_rev++;
}

void maptiles_set_pack(int idx)
{
    if (idx < 0) {
        idx = 0;
    }
    if (idx == s_pack_idx) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pack_idx = idx;
    flush_locked();
    xSemaphoreGive(s_lock);
}

void maptiles_set_style(int st)
{
    if (st < 0 || st >= MAP_STYLE_N) {
        st = 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_style = st;
    s_gen++;
    for (int i = 0; i < CACHE_N; i++) {
        if (s_cache[i].state == 2) {
            free(s_cache[i].px);
        }
        s_cache[i].px = NULL;
        s_cache[i].state = 0;
    }
    s_rev++;
    xSemaphoreGive(s_lock);
}

int maptiles_get_style(void)
{
    return s_style;
}
