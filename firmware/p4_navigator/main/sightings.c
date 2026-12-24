#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "gps.h"
#include "geo.h"
#include "storage.h"
#include "sightings.h"
#include "nvs.h"

static double s_flat, s_flon;   /* last known fix (fallback when indoors) */
static bool s_have_fix;

static sighting_t *s_list;     /* ring, newest at s_head - 1 */
static int s_n, s_head;
static SemaphoreHandle_t s_lock;

void sightings_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_list = heap_caps_calloc(SIGHT_MAX, sizeof(sighting_t), MALLOC_CAP_SPIRAM);
    nvs_handle_t h;
    if (nvs_open("deck", NVS_READONLY, &h) == ESP_OK) {
        int32_t la, lo;
        if (nvs_get_i32(h, "lastlat", &la) == ESP_OK && nvs_get_i32(h, "lastlon", &lo) == ESP_OK) {
            s_flat = la / 1e6;
            s_flon = lo / 1e6;
            s_have_fix = true;
        }
        nvs_close(h);
    }
    /* recon components only hold a weak reference, which does not stop --gc-sections from
     * dropping sightings_add: keep it alive with a strong reference from here */
    static void (*volatile keep)(char, const char *, const char *, int);
    static void (*volatile keep2)(void);
    keep = sightings_add;
    keep2 = sightings_clear;
    (void)keep;
    (void)keep2;
}

void sightings_add(char type, const char *id, const char *label, int rssi)
{
    static gps_data_t g;
    if (!s_lock || !s_list || !id) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);   /* also guards the static gps snapshot */
    gps_get(&g);
    if (g.fix) {
        s_flat = g.lat;
        s_flon = g.lon;
        s_have_fix = true;
    } else if (s_have_fix) {
        g.lat = s_flat;               /* indoors: use the last known fix */
        g.lon = s_flon;
    } else {
        xSemaphoreGive(s_lock);
        return;                       /* no position to put it at */
    }
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    /* same device near the same spot within 10 min: just refresh it */
    for (int i = 0; i < s_n; i++) {
        sighting_t *s = &s_list[i];
        if (s->type == type && !strcmp(s->id, id) && now_ms - s->seen_ms < 600000 &&
                geo_distance_m(s->lat, s->lon, g.lat, g.lon) < 100) {
            s->seen_ms = now_ms;
            if (rssi > s->rssi) {
                s->rssi = rssi;
                s->lat = g.lat;            /* strongest signal = best guess of where it was */
                s->lon = g.lon;
            }
            xSemaphoreGive(s_lock);
            return;
        }
    }
    sighting_t *s = &s_list[s_head];
    memset(s, 0, sizeof(*s));
    s->type = type;
    snprintf(s->id, sizeof(s->id), "%s", id);
    snprintf(s->label, sizeof(s->label), "%s", label && *label ? label : id);
    s->lat = g.lat;
    s->lon = g.lon;
    s->rssi = rssi;
    s->t = (uint32_t)time(NULL);
    s->seen_ms = now_ms;
    s_head = (s_head + 1) % SIGHT_MAX;
    if (s_n < SIGHT_MAX) {
        s_n++;
    }
    sighting_t copy = *s;
    xSemaphoreGive(s_lock);
    if (g_sd_mounted) {
        FILE *f = fopen("/sdcard/recon/sightings.csv", "a");
        if (!f) {
            mkdir("/sdcard/recon", 0775);
            f = fopen("/sdcard/recon/sightings.csv", "a");
        }
        if (f) {
            for (char *p = copy.label; *p; p++) {
                if (*p == ',') {
                    *p = ' ';
                }
            }
            fprintf(f, "%lu,%.6f,%.6f,%c,%s,%s,%d\n", (unsigned long)copy.t, copy.lat, copy.lon, copy.type, copy.id,
                    copy.label, copy.rssi);
            fclose(f);
        }
    }
}

int sightings_get(sighting_t *out, int max)
{
    if (!s_lock) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_n < max ? s_n : max;
    for (int i = 0; i < n; i++) {
        out[i] = s_list[(s_head - 1 - i + SIGHT_MAX) % SIGHT_MAX];
    }
    xSemaphoreGive(s_lock);
    return n;
}

/* panic wipe (recon component, weak call): forget everything shown on the map */
void sightings_clear(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_n = 0;
    s_head = 0;
    if (s_list) {
        memset(s_list, 0, SIGHT_MAX * sizeof(sighting_t));
    }
    xSemaphoreGive(s_lock);
}
