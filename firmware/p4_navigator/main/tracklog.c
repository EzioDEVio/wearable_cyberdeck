/* Breadcrumb trail saved to the SD card: /sdcard/tracks/YYYY-MM-DD.csv ("lat,lon,unix" lines).
 * The newest file is loaded at boot so the trail survives a restart. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "gps.h"
#include "geo.h"
#include "storage.h"
#include "tracklog.h"

#define TAG "tracklog"
#define TRACK_DIR "/sdcard/tracks"
#define MIN_STEP_M 20.0

static gps_point_t *s_pts;
static int s_n;
static SemaphoreHandle_t s_lock;
static char s_file[48];
static bool s_loaded;

static void add_point(double lat, double lon)
{
    if (s_n >= TRACKLOG_MAX) {
        /* full: drop every other point of the older half */
        int h = s_n / 2, j = 0;
        for (int i = 0; i < h; i += 2) {
            s_pts[j++] = s_pts[i];
        }
        memmove(&s_pts[j], &s_pts[h], (s_n - h) * sizeof(gps_point_t));
        s_n = j + (s_n - h);
    }
    s_pts[s_n].lat = lat;
    s_pts[s_n].lon = lon;
    s_n++;
}

static void load_newest(void)
{
    DIR *d = opendir(TRACK_DIR);
    if (!d) {
        mkdir(TRACK_DIR, 0775);
        return;
    }
    char best[32] = "";
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strstr(de->d_name, ".csv") || strstr(de->d_name, ".CSV")) {
            if (strcmp(de->d_name, best) > 0 && strlen(de->d_name) < sizeof(best)) {
                strcpy(best, de->d_name);
            }
        }
    }
    closedir(d);
    if (!best[0]) {
        return;
    }
    char path[64];
    snprintf(path, sizeof(path), TRACK_DIR "/%s", best);
    FILE *f = fopen(path, "r");
    if (!f) {
        return;
    }
    char line[64];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') {
            if (!strncmp(line, "#clear", 6)) {
                s_n = 0;
            }
            continue;
        }
        double la, lo;
        if (sscanf(line, "%lf,%lf", &la, &lo) == 2) {
            add_point(la, lo);
        }
    }
    xSemaphoreGive(s_lock);
    fclose(f);
    ESP_LOGI(TAG, "loaded %d points from %s", s_n, path);
}

static void append_line(const char *line, const gps_data_t *g)
{
    if (!g_sd_mounted) {
        return;
    }
    if (g && g->time_valid) {
        snprintf(s_file, sizeof(s_file), TRACK_DIR "/%04d-%02d-%02d.csv", g->year, g->month, g->day);
    }
    if (!s_file[0]) {
        return;
    }
    FILE *f = fopen(s_file, "a");
    if (!f) {
        mkdir(TRACK_DIR, 0775);
        f = fopen(s_file, "a");
    }
    if (f) {
        fputs(line, f);
        fclose(f);
    }
}

static void task(void *arg)
{
    double llat = 0, llon = 0;
    bool have = false;
    gps_data_t g;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        if (!s_loaded && g_sd_mounted) {
            s_loaded = true;
            load_newest();
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (s_n) {
                llat = s_pts[s_n - 1].lat;
                llon = s_pts[s_n - 1].lon;
                have = true;
            }
            xSemaphoreGive(s_lock);
        }
        gps_get(&g);
        if (!g.fix || g.hdop > 5.0f) {
            continue;
        }
        if (have && geo_distance_m(llat, llon, g.lat, g.lon) < MIN_STEP_M) {
            continue;
        }
        llat = g.lat;
        llon = g.lon;
        have = true;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        add_point(g.lat, g.lon);
        xSemaphoreGive(s_lock);
        char line[64];
        snprintf(line, sizeof(line), "%.6f,%.6f,%lld\n", g.lat, g.lon, (long long)time(NULL));
        append_line(line, &g);
    }
}

void tracklog_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_pts = heap_caps_malloc(sizeof(gps_point_t) * TRACKLOG_MAX, MALLOC_CAP_SPIRAM);
    if (!s_pts) {
        return;
    }
    xTaskCreate(task, "tracklog", 4096, NULL, 2, NULL);
}

const gps_point_t *tracklog_lock(int *n)
{
    if (!s_lock) {
        *n = 0;
        return NULL;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *n = s_n;
    return s_pts;
}

void tracklog_unlock(void)
{
    if (s_lock) {
        xSemaphoreGive(s_lock);
    }
}

void tracklog_clear(void)
{
    if (!s_lock) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_n = 0;
    xSemaphoreGive(s_lock);
    append_line("#clear\n", NULL);
}

int tracklog_count(void)
{
    return s_n;
}

/* ---------------------------------------------------------------- GPX export */
#include "settings.h"
static void iso_time(char *b, size_t n, long long t)
{
    time_t tt = (time_t)t;
    struct tm tm;
    gmtime_r(&tt, &tm);
    strftime(b, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

int tracklog_export_gpx(char *out_path, int len)
{
    if (!g_sd_mounted) {
        return -1;
    }
    mkdir("/sdcard/gpx", 0775);
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    if (now > 1735689600) {
        snprintf(out_path, len, "/sdcard/gpx/deck_%04d%02d%02d_%02d%02d.gpx", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min);
    } else {
        snprintf(out_path, len, "/sdcard/gpx/deck_export.gpx");
    }
    FILE *o = fopen(out_path, "w");
    if (!o) {
        return -1;
    }
    fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          "<gpx version=\"1.1\" creator=\"Cyberdeck P4\" xmlns=\"http://www.topografix.com/GPX/1/1\">\n", o);
    int pts = 0;
    for (int i = 0; i < g_waypoints.count; i++) {
        char nm[32];
        int k = 0;
        for (const char *p = g_waypoints.wp[i].name; *p && k < (int)sizeof(nm) - 1; p++) {
            nm[k++] = (*p == '<' || *p == '>' || *p == '&') ? '_' : *p;
        }
        nm[k] = 0;
        fprintf(o, "<wpt lat=\"%.6f\" lon=\"%.6f\"><name>%s</name></wpt>\n", g_waypoints.wp[i].lat, g_waypoints.wp[i].lon, nm);
    }
    DIR *d = opendir(TRACK_DIR);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (!strstr(de->d_name, ".csv") && !strstr(de->d_name, ".CSV")) {
                continue;
            }
            char path[64], line[64], ts[24];
            snprintf(path, sizeof(path), TRACK_DIR "/%.40s", de->d_name);
            FILE *f = fopen(path, "r");
            if (!f) {
                continue;
            }
            fprintf(o, "<trk><name>%.10s</name><trkseg>\n", de->d_name);
            while (fgets(line, sizeof(line), f)) {
                if (line[0] == '#') {
                    fputs("</trkseg><trkseg>\n", o);
                    continue;
                }
                double la, lo;
                long long t = 0;
                if (sscanf(line, "%lf,%lf,%lld", &la, &lo, &t) >= 2) {
                    if (t > 1735689600) {
                        iso_time(ts, sizeof(ts), t);
                        fprintf(o, "<trkpt lat=\"%.6f\" lon=\"%.6f\"><time>%s</time></trkpt>\n", la, lo, ts);
                    } else {
                        fprintf(o, "<trkpt lat=\"%.6f\" lon=\"%.6f\"/>\n", la, lo);
                    }
                    pts++;
                }
            }
            fclose(f);
            fputs("</trkseg></trk>\n", o);
        }
        closedir(d);
    }
    fputs("</gpx>\n", o);
    fclose(o);
    return pts;
}
