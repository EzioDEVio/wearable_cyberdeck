#pragma once
#include <stdbool.h>
#include "lvgl.h"

lv_obj_t *map_view_create(lv_obj_t *parent);   /* fills parent */
void      map_view_update(void);                /* every 500 ms while visible */
void      map_view_poll_tiles(void);            /* fast poll: redraw when tiles arrive */
void      map_view_open_fullscreen(void);       /* map fills the screen, EXIT returns */
void      map_view_close_fullscreen(void);
bool      map_view_is_fullscreen(void);
void      map_view_set_night(bool night);           /* Night Ops style while dark */
bool      map_view_ref_pos(double *lat, double *lon); /* current fix, else last known fix */
void      map_view_show_nodes(void);                /* full screen, zoomed to fit every LoRa node with a position */
void      map_view_show_at(double lat, double lon); /* full screen, street zoom on a point */
