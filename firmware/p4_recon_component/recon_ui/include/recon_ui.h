/*
 * recon_ui.h  —  P4 "Recon" LVGL page (LVGL 9).
 *
 * Builds a self-contained page: a mode bar (Normal / WiFi Sniff / BLE Scan /
 * Drone Radar), a WiFi AP/station view, a BLE device view, and an animated
 * "drone radar" for DRONE_ID mode (sweeping scope with blips + drone icons).
 *
 * Integration into the Navigator app:
 *   lv_obj_t *tab = lv_tabview_add_tab(tabview, "Recon");   // or any container
 *   recon_ui_create(tab);
 * Feed the deck's GPS (optional, enables real bearings on the radar):
 *   recon_ui_set_own_pos(lat_1e7, lon_1e7, true);
 *
 * Styled to match the deck: black background, green traces, hazard-yellow
 * accents, stencil-ish mono font (uses the app's default font).
 */
#ifndef RECON_UI_H
#define RECON_UI_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Build the Recon page under `parent`. recon_client_init() must be called first.
 * Returns the page root object. */
lv_obj_t *recon_ui_create(lv_obj_t *parent);

/* Optional: feed the deck's own GPS fix so the radar can place drones by real
 * bearing/distance. Call whenever the fix updates. */
void recon_ui_set_own_pos(int32_t lat_1e7, int32_t lon_1e7, bool valid);

/* Call from the recon_client on_update callback (thread-safe: just sets a flag
 * the UI timer consumes on the LVGL task). */
void recon_ui_mark_dirty(void);

#ifdef __cplusplus
}
#endif
#endif /* RECON_UI_H */
