#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint8_t  brightness;     /* 5..100 % */
    uint8_t  volume;         /* 0..100 % */
    int16_t  tz_min;         /* UTC offset in minutes */
    bool     h24;
    bool     metric;
    uint8_t  gps_mode;       /* index into GPS_MODE_OPTIONS */
    uint8_t  gps_rate;       /* 0=1Hz 1=2Hz 2=5Hz 3=10Hz */
    uint8_t  mesh_channel;   /* 0..7 */
    uint8_t  pos_share_min;  /* 0 = off */
    uint8_t  dim_idx;        /* index into DIM_OPTIONS */
    bool     rot_flip;       /* rotate 180 */
    bool     wifi_enabled;
    char     wifi_ssid[33];
    char     wifi_pass[65];
    bool     sfx_on;         /* UI sounds (added v1.1, keep at the end) */
    uint8_t  sfx_vol;
    uint8_t  night_off;      /* 0 = auto night mode after sunset (default), 1 = off */
} app_settings_t;

#define MAX_WAYPOINTS 24
typedef struct {
    char   name[16];
    double lat, lon;
} waypoint_t;

typedef struct {
    uint8_t    count;
    waypoint_t wp[MAX_WAYPOINTS];
} waypoint_store_t;

extern app_settings_t   g_settings;
extern waypoint_store_t g_waypoints;

void settings_load(void);
void settings_save(void);
void waypoints_save(void);
bool waypoint_add(const char *name, double lat, double lon);
void waypoint_delete(int idx);

/* dim timeout in seconds for g_settings.dim_idx (0 = never) */
uint32_t settings_dim_seconds(void);
#define DIM_OPTIONS "Never\n30 s\n1 min\n2 min\n5 min\n10 min"
