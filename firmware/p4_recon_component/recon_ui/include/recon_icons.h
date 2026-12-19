/*
 * recon_icons.h  --  tiny animated vector icons for the Recon page (LVGL 9).
 *
 * Each icon is a small self-refreshing lv_canvas drawn with LVGL vector
 * primitives (filled rects/discs, arcs, lines) -- no bitmap assets, no 3D.
 * Motion is produced on the UI timer by redrawing a frame-dependent pose, so
 * everything here is exactly what the P4 renders at the deck's framerate:
 *   SYS   breathing concentric rings
 *   WIFI  signal arcs that light up in sequence
 *   BLE   Bluetooth glyph with an expanding "ping" ring
 *   DRONE solid quad body + spinning rotor blades, gentle bob
 *   CAM   camera body + pulsing lens iris, rotating scan line, blinking REC dot
 *
 * Create an icon under any parent, then call recon_icons_tick(frame) once per
 * UI timer tick to animate every live icon.
 */
#ifndef RECON_ICONS_H
#define RECON_ICONS_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RECON_ICON_SYS = 0,
    RECON_ICON_WIFI,
    RECON_ICON_BLE,
    RECON_ICON_DRONE,
    RECON_ICON_CAM,
} recon_icon_t;

/* Create an animated icon (sz x sz px) under `parent` and register it for
 * animation. Returns the canvas object (already sized). */
lv_obj_t *recon_icon_create(lv_obj_t *parent, recon_icon_t type, int sz);

/* Animate every live icon. Call from the UI timer with a monotonically rising
 * frame counter. */
void recon_icons_tick(uint32_t frame);

/* Forget all registrations (and free their buffers). Call before rebuilding the
 * page so stale canvas pointers are never animated. */
void recon_icons_reset(void);

#ifdef __cplusplus
}
#endif
#endif /* RECON_ICONS_H */
