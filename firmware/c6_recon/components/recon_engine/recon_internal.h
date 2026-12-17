/* recon_internal.h — private interface between the engine's .c files.
 * All receive-only. */
#ifndef RECON_INTERNAL_H
#define RECON_INTERNAL_H

#include "recon_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- WiFi sniff submodule (recon_wifi.c) ---- */
esp_err_t recon_wifi_enter(void);   /* take promiscuous (RX) control of the radio */
esp_err_t recon_wifi_exit(void);    /* release (sniff off, promisc off) */
esp_err_t recon_wifi_set_channel(uint8_t ch);
esp_err_t recon_wifi_channel_hop(const recon_channel_hop_t *hop);
esp_err_t recon_wifi_sniff(bool start, uint8_t filter);
esp_err_t recon_wifi_list_clear(recon_list_kind_t kind);

/* Drone mode reuses the WiFi promiscuous path but routes RID frames to the
 * drone decoder instead of the normal sniff accounting. */
esp_err_t recon_wifi_drone_enter(void);
esp_err_t recon_wifi_drone_exit(void);

/* ---- BLE submodule (recon_ble.c) ---- */
esp_err_t recon_ble_enter(void);        /* init controller + host, observer role */
esp_err_t recon_ble_exit(void);
esp_err_t recon_ble_scan(bool start, bool drone_mode);  /* drone_mode routes adv to decoder */

/* ---- Drone Remote ID decoder (recon_drone.c) ---- */
void      recon_drone_reset(void);
/* feed a raw 802.11 management frame body that may carry ODID (WiFi beacon/NAN) */
void      recon_drone_feed_wifi(const uint8_t *frame, uint16_t len, const uint8_t sa[6], int8_t rssi);
/* feed a BLE advertisement payload (AD structures) */
void      recon_drone_feed_ble(const uint8_t *adv, uint8_t len, const uint8_t addr[6],
                               uint8_t addr_type, int8_t rssi, bool long_range);
void      recon_drone_list_clear(void);

#ifdef __cplusplus
}
#endif
#endif /* RECON_INTERNAL_H */
