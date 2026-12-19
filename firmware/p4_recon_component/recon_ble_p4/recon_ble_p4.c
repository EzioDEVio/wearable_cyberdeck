/*
 * recon_ble_p4.c  —  P4-side BLE recon over the shared NimBLE host.
 *
 * PASSIVE discovery only (no SCAN_REQ transmitted). Decodes:
 *   - generic BLE devices (addr, RSSI, name if present in the advertisement),
 *   - BLE Remote ID (OpenDroneID, company 0xFFFA) via the shared odid_decode.h,
 * and injects both into recon_client so the Recon UI shows them like C6 events.
 *
 * Coexistence: ble_kbd owns the NimBLE host (HID peripheral, continuous
 * advertising). This module only calls ble_gap_disc()/ble_gap_disc_cancel() on
 * that host — it never inits, syncs or deinits it. Passive scanning coexists
 * with advertising and an active HID connection; if the controller cannot scan
 * and advertise at once, ble_gap_disc() returns an error, which we log.
 */
#include "recon_ble_p4.h"
#include "recon_client.h"
#include "recon_protocol.h"
#include "odid_decode.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "nimble/ble.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"

#define TAG "recon.ble.p4"

#define DRONE_SLOTS   RC_DRONE_MAX
#define REEMIT_US     1000000      /* throttle drone re-inject to ~1 Hz/UAV */

static struct {
    bool              scanning;
    SemaphoreHandle_t lock;
    /* per-UAV Remote-ID consolidation (one adv carries partial fields) */
    recon_drone_evt_t rec[DRONE_SLOTS];
    int64_t           last_emit[DRONE_SLOTS];
    bool              used[DRONE_SLOTS];
} s;

static void ensure_lock(void){ if (!s.lock) s.lock = xSemaphoreCreateMutex(); }

/* ---- generic device -> recon_client ------------------------------------- */
static void emit_device(const uint8_t addr[6], uint8_t addr_type, int8_t rssi,
                        const struct ble_hs_adv_fields *f)
{
    recon_bledev_evt_t e;
    memset(&e, 0, sizeof(e));
    /* NimBLE addr bytes are little-endian (LSB first); store MSB-first for display. */
    for (int i = 0; i < 6; i++) e.addr[i] = addr[5 - i];
    e.addr_type = addr_type;
    e.rssi = rssi;
    if (f && f->name && f->name_len) {
        uint8_t n = f->name_len < sizeof(e.name) ? f->name_len : (uint8_t)(sizeof(e.name) - 1);
        memcpy(e.name, f->name, n);
        e.name_len = n;
    }
    recon_client_inject_ble(&e);
}

/* ---- Remote ID -> recon_client (consolidated per UAV) ------------------- */
static int find_or_add(const uint8_t mac[6])
{
    int freei = -1, oldest = -1; int64_t oldest_us = INT64_MAX;
    for (int i = 0; i < DRONE_SLOTS; i++) {
        if (s.used[i] && memcmp(s.rec[i].mac, mac, 6) == 0) return i;
        if (!s.used[i] && freei < 0) freei = i;
        if (s.used[i] && s.last_emit[i] < oldest_us) { oldest_us = s.last_emit[i]; oldest = i; }
    }
    int i = (freei >= 0) ? freei : oldest;
    if (i < 0) return -1;
    s.used[i] = true;
    memset(&s.rec[i], 0, sizeof(s.rec[i]));
    memcpy(s.rec[i].mac, mac, 6);
    s.rec[i].src = RECON_RID_SRC_BLE_LEGACY;
    s.last_emit[i] = 0;
    return i;
}

static void feed_rid(const uint8_t addr[6], int8_t rssi, const uint8_t *adv, uint8_t len)
{
    uint8_t mac[6];
    for (int i = 0; i < 6; i++) mac[i] = addr[5 - i];   /* MSB-first to match UI */

    xSemaphoreTake(s.lock, portMAX_DELAY);
    int idx = find_or_add(mac);
    if (idx < 0) { xSemaphoreGive(s.lock); return; }
    bool changed = odid_ble_scan_adv(adv, len, &s.rec[idx]);
    s.rec[idx].rssi = rssi;
    int64_t now = esp_timer_get_time();
    bool due = (s.last_emit[idx] == 0) || (now - s.last_emit[idx] >= REEMIT_US);
    recon_drone_evt_t out;
    bool emit = changed && due;
    if (emit) { s.last_emit[idx] = now; out = s.rec[idx]; }
    xSemaphoreGive(s.lock);

    if (emit) recon_client_inject_drone(&out);
}

/* ---- tracker classification (AirTag / Tile / SmartTag) ------------------ */
/* Scans the raw advertisement TLVs for personal-tracker signatures. Receive /
 * decode only. We key on very specific signatures to avoid flagging every phone
 * or earbud:
 *   - Apple Find My: mfg company 0x004C with Apple type 0x12 (a *separated*
 *     Find My accessory, i.e. an AirTag away from its owner), or Find My
 *     service data UUID 0xFD44 (third-party Find My tags).
 *   - Tile: company 0x0157, or service UUID 0xFEED / 0xFEEC.
 *   - Samsung SmartTag: offline-finding service UUID 0xFD5A.
 */
static rc_tracker_kind_t classify_tracker(const uint8_t *adv, uint8_t len)
{
    int i = 0;
    while (i + 1 < len) {
        uint8_t adlen = adv[i];
        if (adlen == 0) break;
        if (i + 1 + adlen > len) break;
        uint8_t type = adv[i + 1];
        const uint8_t *d = &adv[i + 2];
        uint8_t dl = (uint8_t)(adlen - 1);
        if (type == 0xFF && dl >= 2) {                 /* manufacturer data */
            uint16_t comp = (uint16_t)(d[0] | (d[1] << 8));
            if (comp == 0x004C && dl >= 3 && d[2] == 0x12) return RC_TRACKER_FINDMY;
            if (comp == 0x0157) return RC_TRACKER_TILE;
        } else if (type == 0x16 && dl >= 2) {          /* service data, 16-bit */
            uint16_t uuid = (uint16_t)(d[0] | (d[1] << 8));
            if (uuid == 0xFEED || uuid == 0xFEEC) return RC_TRACKER_TILE;
            if (uuid == 0xFD5A) return RC_TRACKER_SAMSUNG;
            if (uuid == 0xFD44) return RC_TRACKER_FINDMY;
        } else if ((type == 0x02 || type == 0x03) && dl >= 2) {  /* 16-bit UUID list */
            for (int j = 0; j + 1 < dl; j += 2) {
                uint16_t uuid = (uint16_t)(d[j] | (d[j + 1] << 8));
                if (uuid == 0xFEED || uuid == 0xFEEC) return RC_TRACKER_TILE;
                if (uuid == 0xFD5A) return RC_TRACKER_SAMSUNG;
                if (uuid == 0xFD44) return RC_TRACKER_FINDMY;
            }
        }
        i += adlen + 1;
    }
    return RC_TRACKER_NONE;
}

static void feed_tracker(const uint8_t addr[6], int8_t rssi, const uint8_t *adv, uint8_t len)
{
    rc_tracker_kind_t k = classify_tracker(adv, len);
    if (k == RC_TRACKER_NONE) return;
    uint8_t maddr[6];
    for (int i = 0; i < 6; i++) maddr[i] = addr[5 - i];   /* MSB-first, matches UI */
    recon_client_inject_tracker(maddr, (uint8_t)k, rssi);
}

/* ---- GAP discovery callback (runs on the NimBLE host task) --------------- */
static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        const uint8_t *data = event->disc.data;
        uint8_t dlen = event->disc.length_data;
        struct ble_hs_adv_fields f;
        if (ble_hs_adv_parse_fields(&f, data, dlen) == 0)
            emit_device(event->disc.addr.val, event->disc.addr.type, event->disc.rssi, &f);
        else
            emit_device(event->disc.addr.val, event->disc.addr.type, event->disc.rssi, NULL);
        feed_rid(event->disc.addr.val, event->disc.rssi, data, dlen);
        feed_tracker(event->disc.addr.val, event->disc.rssi, data, dlen);
        return 0;
    }
#if defined(CONFIG_BT_NIMBLE_EXT_ADV) && CONFIG_BT_NIMBLE_EXT_ADV
    case BLE_GAP_EVENT_EXT_DISC: {
        const uint8_t *data = event->ext_disc.data;
        uint8_t dlen = event->ext_disc.length_data;
        struct ble_hs_adv_fields f;
        if (ble_hs_adv_parse_fields(&f, data, dlen) == 0)
            emit_device(event->ext_disc.addr.val, event->ext_disc.addr.type, event->ext_disc.rssi, &f);
        feed_rid(event->ext_disc.addr.val, event->ext_disc.rssi, data, dlen);
        feed_tracker(event->ext_disc.addr.val, event->ext_disc.rssi, data, dlen);
        return 0;
    }
#endif
    default:
        return 0;
    }
}

/* ---- start / stop ------------------------------------------------------- */
void recon_ble_p4_start(void)
{
    ensure_lock();
    if (s.scanning) return;
    if (!ble_hs_synced()) { ESP_LOGW(TAG, "NimBLE host not synced yet"); return; }

    uint8_t own_addr_type = 0;
    int rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) { ESP_LOGW(TAG, "id_infer_auto rc=%d", rc); own_addr_type = BLE_OWN_ADDR_PUBLIC; }

    struct ble_gap_disc_params dp;
    memset(&dp, 0, sizeof(dp));
    dp.passive            = 1;   /* receive-only: never transmit a SCAN_REQ */
    dp.filter_duplicates  = 0;   /* keep repeats: RID spreads across adv frames */
    dp.itvl               = 0;   /* controller default */
    dp.window             = 0;
    dp.limited            = 0;

    rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &dp, gap_event, NULL);
    if (rc != 0) { ESP_LOGW(TAG, "ble_gap_disc rc=%d (scan+adv coexist?)", rc); return; }
    s.scanning = true;
    ESP_LOGI(TAG, "BLE passive discovery started");
}

void recon_ble_p4_stop(void)
{
    if (!s.scanning) return;
    int rc = ble_gap_disc_cancel();
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGW(TAG, "disc_cancel rc=%d", rc);
    s.scanning = false;
    if (s.lock) {
        xSemaphoreTake(s.lock, portMAX_DELAY);
        memset(s.used, 0, sizeof(s.used));
        memset(s.last_emit, 0, sizeof(s.last_emit));
        xSemaphoreGive(s.lock);
    }
    ESP_LOGI(TAG, "BLE discovery stopped");
}

void recon_ble_p4_init(void)
{
    ensure_lock();
    recon_client_set_local_ble(recon_ble_p4_start, recon_ble_p4_stop);
    ESP_LOGI(TAG, "P4 BLE recon registered (passive, receive-only)");
}
