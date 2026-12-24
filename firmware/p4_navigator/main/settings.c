#include <string.h>
#include <stdio.h>
#include <stddef.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "settings.h"

static const char *TAG = "settings";
#define SETTINGS_VER 2

app_settings_t   g_settings;
waypoint_store_t g_waypoints;

static void defaults(void)
{
    memset(&g_settings, 0, sizeof(g_settings));
    g_settings.brightness    = 80;
    g_settings.volume        = 60;
    g_settings.tz_min        = 0;
    g_settings.h24           = true;
    g_settings.metric        = true;
    g_settings.gps_mode      = 2;   /* GPS+BDS */
    g_settings.gps_rate      = 0;
    g_settings.mesh_channel  = 0;
    g_settings.pos_share_min = 0;
    g_settings.dim_idx       = 2;
    g_settings.rot_flip      = false;
    g_settings.wifi_enabled  = true;
    g_settings.sfx_on        = true;
    g_settings.sfx_vol       = 60;
}

void settings_load(void)
{
    defaults();
    memset(&g_waypoints, 0, sizeof(g_waypoints));
    nvs_handle_t h;
    if (nvs_open("deck", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t ver = 0;
    nvs_get_u8(h, "ver", &ver);
    size_t len = sizeof(g_settings);
    /* older firmware stored a shorter struct: keep defaults for the new tail fields */
    if (ver == SETTINGS_VER && nvs_get_blob(h, "cfg", &g_settings, &len) == ESP_OK && len <= sizeof(g_settings)) {
        ESP_LOGI(TAG, "settings loaded");
        if (len < offsetof(app_settings_t, sfx_vol) + 1) {
            g_settings.sfx_on = true;
            g_settings.sfx_vol = 60;
        }
    } else {
        defaults();
    }
    len = sizeof(g_waypoints);
    if (nvs_get_blob(h, "wpts", &g_waypoints, &len) != ESP_OK || len != sizeof(g_waypoints) ||
            g_waypoints.count > MAX_WAYPOINTS) {
        memset(&g_waypoints, 0, sizeof(g_waypoints));
    }
    nvs_close(h);
}

void settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open("deck", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u8(h, "ver", SETTINGS_VER);
    nvs_set_blob(h, "cfg", &g_settings, sizeof(g_settings));
    nvs_commit(h);
    nvs_close(h);
}

void waypoints_save(void)
{
    nvs_handle_t h;
    if (nvs_open("deck", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_blob(h, "wpts", &g_waypoints, sizeof(g_waypoints));
    nvs_commit(h);
    nvs_close(h);
}

bool waypoint_add(const char *name, double lat, double lon)
{
    if (g_waypoints.count >= MAX_WAYPOINTS) {
        return false;
    }
    waypoint_t *w = &g_waypoints.wp[g_waypoints.count++];
    snprintf(w->name, sizeof(w->name), "%s", name);
    w->lat = lat;
    w->lon = lon;
    waypoints_save();
    return true;
}

void waypoint_delete(int idx)
{
    if (idx < 0 || idx >= g_waypoints.count) {
        return;
    }
    memmove(&g_waypoints.wp[idx], &g_waypoints.wp[idx + 1], (g_waypoints.count - idx - 1) * sizeof(waypoint_t));
    g_waypoints.count--;
    waypoints_save();
}

uint32_t settings_dim_seconds(void)
{
    static const uint32_t t[] = {0, 30, 60, 120, 300, 600};
    return g_settings.dim_idx < 6 ? t[g_settings.dim_idx] : 0;
}
