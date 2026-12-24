#pragma once
#include <stdint.h>
#include <stdbool.h>

#define GPS_MAX_SV    64
#define GPS_TRACK_LEN 600

typedef struct {
    char     sys;      /* 'P' GPS, 'B' BeiDou, 'L' GLONASS, 'A' Galileo, 'Q' QZSS */
    uint8_t  prn;
    uint8_t  elev;
    uint16_t az;
    uint8_t  snr;      /* dB-Hz, 0 = not tracked */
    bool     used;
    uint32_t seen_ms;
} gps_sv_t;

typedef struct {
    bool     connected;      /* valid NMEA seen in the last 3 s */
    uint32_t baud;
    bool     fix;
    uint8_t  fix_type;       /* 1 none, 2 = 2D, 3 = 3D */
    uint8_t  quality;        /* GGA quality */
    double   lat, lon;       /* degrees */
    float    alt_m;
    float    speed_kmh;
    float    course_deg;
    float    hdop, pdop, vdop;
    uint8_t  sats_used;
    uint8_t  sats_view;
    bool     time_valid;
    int      year, month, day, hour, min, sec;
    uint32_t sentences;
    uint32_t cksum_err;
    uint8_t  sv_count;
    gps_sv_t sv[GPS_MAX_SV];
} gps_data_t;

typedef struct {
    double lat, lon;
} gps_point_t;

void gps_init(void);
/* Thread-safe snapshot of the current GPS state */
void gps_get(gps_data_t *out);
/* Copy up to max breadcrumb points (oldest first); returns count */
int  gps_track_get(gps_point_t *out, int max);
void gps_track_clear(void);
/* Apply constellation mode / update rate (ATGM336H CASIC $PCAS commands) */
void gps_apply_config(uint8_t mode_idx, uint8_t rate_idx);
void gps_cold_start(void);
/* Last raw NMEA line (for the debug view) */
void gps_last_line(char *buf, int len);

#define GPS_MODE_OPTIONS "GPS\nBeiDou\nGPS+BDS\nGLONASS\nGPS+GLO\nBDS+GLO\nAll"
#define GPS_RATE_OPTIONS "1 Hz\n2 Hz\n5 Hz\n10 Hz"
