#pragma once
/* Recon sightings stamped with the deck's GPS position, kept for the map and logged to
 * /sdcard/recon/sightings.csv ("unix,lat,lon,type,id,label,rssi").
 *
 * For code outside main/ (components/recon_*), declare it weak and call it when linked:
 *   extern void sightings_add(char type, const char *id, const char *label, int rssi) __attribute__((weak));
 *   if (sightings_add) sightings_add('D', mac, "DJI Mini 3", rssi);
 */
#include <stdint.h>
#include <stdbool.h>

#define SIGHT_MAX 200

/* type: 'D' drone, 'W' WiFi, 'B' BLE, 'T' tracker, 'F' Flock/ALPR camera, 'O' other */
typedef struct {
    char     type;
    char     id[24];      /* MAC or other unique id */
    char     label[24];   /* what to show on the map */
    double   lat, lon;
    int      rssi;
    uint32_t t;           /* unix time (0 if clock not set) */
    uint32_t seen_ms;     /* uptime when last seen */
} sighting_t;

void sightings_init(void);
void sightings_add(char type, const char *id, const char *label, int rssi);
/* Copies up to max sightings, newest first; returns count */
int  sightings_get(sighting_t *out, int max);
/* Drop all sightings from RAM (panic wipe); the CSV is deleted by the wipe itself */
void sightings_clear(void);
