/*
 * recon_engine.h  —  C6 recon capability engine (mode manager + WiFi/BLE/drone).
 *
 * PASSIVE / RECEIVE-ONLY. The engine owns the radio while a recon mode is active
 * and never transmits recon frames. It knows nothing about SDIO or the wire
 * protocol: it takes high-level calls and emits events through a single callback.
 * recon_transport wires that callback to the P4 link; the app's mode manager
 * calls recon_engine_set_mode() to hand the radio back and forth with the stock
 * ESP-Hosted WiFi.
 *
 * Owner's personal device; authorized testing only.
 */
#ifndef RECON_ENGINE_H
#define RECON_ENGINE_H

#include <stdint.h>
#include <stdbool.h>
#include "recon_protocol.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Event sink. `type` is a RECON_MSG_* value (AP/STA/PKT/CAPTURE/BLEDEV/DRONE_EVT
 * /LOG/MODE). `data`/`len` is the matching recon_*_evt_t struct (plus appended
 * raw bytes for CAPTURE). Runs on an engine task; keep it short. */
typedef void (*recon_event_cb_t)(recon_msg_type_t type, const void *data, uint16_t len);

/* Optional hook so the engine can raise a drone alert over the P4's LoRa without
 * knowing anything about it. The app may set this to forward a short text to the
 * Meshtastic link. NULL = no LoRa alert. */
typedef void (*recon_lora_alert_cb_t)(const char *text);

typedef struct {
    recon_event_cb_t      event_cb;
    recon_lora_alert_cb_t lora_alert_cb;  /* optional */
    uint16_t              ap_report_ms;   /* min interval between AP re-reports (default 1000) */
    uint16_t              pkt_report_ms;  /* counter push interval (default 500) */
    bool                  drone_lora_alert; /* if true + lora_alert_cb set, alert on new drone */
} recon_engine_config_t;

/* One-time init. Does NOT touch the radio; call once at boot. */
esp_err_t recon_engine_init(const recon_engine_config_t *cfg);

/* Report what this build/silicon supports (fills a recon_caps_t). */
void recon_engine_get_caps(recon_caps_t *out);

/* --- mode management (the radio is single-owner) ------------------------- */
/* The caller (app mode manager) is responsible for stopping/starting the
 * ESP-Hosted WiFi around a switch into/out of a recon mode. Emits RECON_MSG_MODE
 * on success. */
esp_err_t recon_engine_set_mode(recon_mode_t mode);
recon_mode_t recon_engine_get_mode(void);

/* --- WiFi sniff (valid only in WIFI_SNIFF) ------------------------------- */
esp_err_t recon_engine_set_channel(uint8_t ch);
esp_err_t recon_engine_channel_hop(const recon_channel_hop_t *hop);
esp_err_t recon_engine_sniff(bool start, uint8_t filter);

/* --- BLE scan (valid only in BLE_SCAN) ----------------------------------- */
esp_err_t recon_engine_ble_scan(bool start);

/* --- Drone Remote ID (valid only in DRONE_ID) ---------------------------- */
esp_err_t recon_engine_drone(bool start);

/* clear a discovered list (any mode). */
esp_err_t recon_engine_list_clear(recon_list_kind_t kind);

/* Stop all activity but keep the current mode. */
esp_err_t recon_engine_stop(void);

/* ---- internal helpers shared across the engine's .c files ---------------- */
void recon_engine__emit(recon_msg_type_t type, const void *data, uint16_t len);
void recon_engine__logf(const char *fmt, ...);
void recon_engine__lora_alert(const char *text);   /* NULL-safe passthrough */
bool recon_engine__drone_lora_enabled(void);

#ifdef __cplusplus
}
#endif
#endif /* RECON_ENGINE_H */
