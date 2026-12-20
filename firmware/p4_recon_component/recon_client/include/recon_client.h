/*
 * recon_client.h  —  P4 (host) side of the recon link.
 *
 * Drop-in ESP-IDF component for the P4 Navigator app. It:
 *   - frames/sends RECON commands to the C6 and parses inbound events,
 *   - keeps in-RAM lists of discovered APs / stations / BLE devices / drones
 *     for the UI to render,
 *   - writes PMKID/EAPOL captures to the P4 microSD under /captures.
 *
 * The byte link is pluggable: on the board it is the private ESP-Hosted SDIO
 * channel (provide a writer + feed RX); for bench testing it can be a UART to
 * the C6. The UI layer (recon_ui) only talks to this API, never to the wire.
 */
#ifndef RECON_CLIENT_H
#define RECON_CLIENT_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "recon_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RC_AP_MAX     64
#define RC_STA_MAX    96
#define RC_BLE_MAX    96
#define RC_DRONE_MAX  16

typedef struct { recon_ap_evt_t  ap;    int64_t last_ms; bool used; } rc_ap_t;
typedef struct { recon_sta_evt_t sta;   int64_t last_ms; bool used; } rc_sta_t;
typedef struct { recon_bledev_evt_t ble;int64_t last_ms; bool used; } rc_ble_t;
typedef struct { recon_drone_evt_t drone;int64_t last_ms;bool used; } rc_drone_t;

/* A detected Flock Safety ALPR / accessory (passive signature match). */
#define RC_FLOCK_MAX 24
typedef struct {
    uint8_t  mac[6];
    int8_t   rssi;
    uint8_t  band;        /* 0 = Wi-Fi, 1 = BLE */
    uint8_t  conf;        /* flock_conf_t: 1 LOW / 2 MED / 3 HIGH */
    char     reason[28];  /* short human reason, e.g. "SSID Flock-1234" */
    int      hits;        /* times re-seen */
    int64_t  last_ms;
    bool     used;
} rc_flock_t;

/* A detected personal-item tracker (AirTag / Tile / SmartTag) seen passively on
 * BLE. Classified by the P4 scanner from the raw advertisement; recon_client
 * keeps per-address persistence so a tracker that stays near you over time can
 * be flagged ("following"). Trackers rotate their MAC (~15 min for Find My), so
 * v1 flags tracker-type presence plus per-MAC persistence within that window. */
typedef enum {
    RC_TRACKER_NONE    = 0,
    RC_TRACKER_FINDMY  = 1,   /* Apple Find My / AirTag (separated beacon)   */
    RC_TRACKER_TILE    = 2,   /* Tile                                        */
    RC_TRACKER_SAMSUNG = 3,   /* Samsung SmartTag / SmartThings Find         */
    RC_TRACKER_GENERIC = 4,   /* recognized tracker, unknown brand           */
} rc_tracker_kind_t;

#define RC_TRACKER_MAX 32
typedef struct {
    uint8_t  addr[6];
    uint8_t  kind;        /* rc_tracker_kind_t */
    int8_t   rssi;        /* latest */
    int8_t   rssi_best;   /* closest (strongest) seen */
    int      hits;        /* advertisements received */
    int64_t  first_ms;
    int64_t  last_ms;
    bool     following;   /* persisted near you long enough to warn */
    bool     used;
} rc_tracker_t;

/* byte writer to the C6 link (SDIO on board, UART on bench). Return 0 on ok. */
typedef int (*rc_link_write_fn)(const uint8_t *buf, uint32_t len);

/* notified when any list changes or a new drone appears, so the UI can refresh.
 * Runs on the client task; keep it short (e.g. set an LVGL-safe flag). */
typedef void (*rc_update_cb_t)(void);

typedef struct {
    rc_link_write_fn link_write;
    rc_update_cb_t   on_update;       /* optional */
    const char      *capture_dir;     /* default "/captures" (set NULL to skip) */
} recon_client_config_t;

esp_err_t recon_client_init(const recon_client_config_t *cfg);

/* feed inbound bytes from the C6 link (SDIO RX / UART RX). */
void recon_client_feed(const uint8_t *bytes, uint32_t len);

/* Inject a locally-produced event (same lists/UI as C6 events). Used by the
 * P4-side BLE recon, which scans on the P4's own NimBLE host because the C6
 * image is Wi-Fi-only. Thread-safe; notifies the UI like a C6 event. */
void recon_client_inject_ble(const recon_bledev_evt_t *e);
void recon_client_inject_drone(const recon_drone_evt_t *e);

/* Inject a classified tracker advertisement (addr is MSB-first, matching the
 * BLE list). Thread-safe; updates persistence and, once a tracker is judged to
 * be following you, plots it on the map via sightings_add('T', ...). */
void recon_client_inject_tracker(const uint8_t addr[6], uint8_t kind, int8_t rssi);
int  recon_client_get_trackers(rc_tracker_t *out, int max);
void recon_client_tracker_clear(void);
const char *recon_tracker_kind_str(uint8_t kind);

/* Panic wipe: delete every recon capture file, the sightings log and the recon
 * folder from the microSD, and clear all in-RAM recon lists. Irreversible. Does
 * NOT touch maps or anything outside the recon capture/recon dirs. Returns the
 * number of files removed. Confirm with the user before calling. */
int  recon_client_panic_wipe(void);

/* Local-BLE driver (the P4 NimBLE scanner). recon_ble_p4_init() registers its
 * start/stop here; the UI calls recon_client_local_ble() when entering/leaving
 * a BLE-using mode. No-op if no driver is registered. */
typedef void (*recon_local_fn)(void);
void recon_client_set_local_ble(recon_local_fn start, recon_local_fn stop);
void recon_client_local_ble(bool on);

/* ---- commands to the C6 (thin wrappers; each returns after sending) ------ */
esp_err_t recon_client_get_caps(void);
esp_err_t recon_client_set_mode(recon_mode_t mode);
esp_err_t recon_client_set_channel(uint8_t ch);
esp_err_t recon_client_channel_hop(bool enable, uint16_t dwell_ms);
esp_err_t recon_client_sniff(bool start, uint8_t filter);
esp_err_t recon_client_ble_scan(bool start);
esp_err_t recon_client_drone(bool start);
esp_err_t recon_client_list_clear(recon_list_kind_t kind);
esp_err_t recon_client_stop(void);

/* ---- snapshot accessors for the UI (copy out under the client lock) ------ */
recon_mode_t recon_client_mode(void);
bool recon_client_caps(recon_caps_t *out);
int  recon_client_get_aps(rc_ap_t *out, int max);
int  recon_client_get_stas(rc_sta_t *out, int max);
int  recon_client_get_bles(rc_ble_t *out, int max);
int  recon_client_get_drones(rc_drone_t *out, int max);
/* Detected Flock ALPR cameras/accessories (passive signature matches over the
 * Wi-Fi and BLE records already collected). Returns count copied. */
int  recon_client_get_flock(rc_flock_t *out, int max);
void recon_client_flock_clear(void);
void recon_client_counters(recon_pkt_evt_t *out);
/* most recent log line from the C6 (NUL-terminated). */
void recon_client_last_log(char *out, int sz);

#ifdef __cplusplus
}
#endif
#endif /* RECON_CLIENT_H */
