/* Offline slippy-map tile cache: /sdcard/maps/{z}/{x}/{y}.png|.jpg (256x256),
 * decoded to RGB565 by a background task and kept in a PSRAM LRU cache. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "lvgl.h"

#define MAP_TILE 256

void maptiles_init(void);
/* Returns a ready tile image, or NULL (and queues a load). *missing is set when the file does not exist. */
const lv_image_dsc_t *maptiles_get(int z, int x, int y, bool *missing);
/* Cached tile only - never queues a load (used for the enlarged fallback) */
const lv_image_dsc_t *maptiles_peek(int z, int x, int y);
/* Incremented each time a tile finishes loading (UI redraws when it changes) */
uint32_t maptiles_rev(void);
/* Highest / lowest zoom folders found on the SD card (0 if none) */
void maptiles_zoom_range(int *zmin, int *zmax);

/* Download every tile of a lat/lon box (zoom range) over WiFi onto the SD card.
 * Returns the number of tiles to check, or -1 if a download is already running. */
int      maptiles_prefetch(double s, double w, double n, double e, int zmin, int zmax);
uint32_t maptiles_prefetch_estimate(double s, double w, double n, double e, int zmin, int zmax);
bool     maptiles_prefetch_status(uint32_t *done, uint32_t *total, uint32_t *fresh, uint32_t *failed);
void     maptiles_prefetch_cancel(void);

/* Areas written by tools/fetch_map_tiles.py into /sdcard/maps/areas.txt:
 * "<name> <south> <west> <north> <east> <zmin> <zmax>" - the first line is the main area. */
#define MAP_MAX_AREAS 8
typedef struct {
    char   name[24];
    double s, w, n, e;
    int    zmin, zmax;
} map_area_t;
int maptiles_areas(const map_area_t **out);

/* Street-map style: 0 amber terminal, 1 night ops, 2 clean street (maps/<amber|night|street>/...) */
#define MAP_STYLE_N 3
void maptiles_set_style(int st);
/* Which area pack's folder to read: maps/<style>/<pack name>/... */
void maptiles_set_pack(int idx);
int  maptiles_get_style(void);
