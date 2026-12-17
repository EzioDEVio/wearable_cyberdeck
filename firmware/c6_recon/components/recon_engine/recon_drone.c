/*
 * recon_drone.c  —  Drone Remote ID decoder ("drone radar").
 *
 * RECEIVE / DECODE ONLY. Decodes ASTM F3411 / OpenDroneID broadcasts carried
 * over WiFi (beacon vendor IE / NAN) and Bluetooth LE (manufacturer data).
 *
 * References (message layout + framing verified against these projects):
 *   - opendroneid/opendroneid-core-c  (encoded struct byte offsets)
 *   - opendroneid/receiver-android    (BLE company 0xFFFA, app 0x0D, msg@off 6;
 *                                      WiFi beacon payload @ counter+1)
 *   - cemaxecuter / RemoteIDReceiver / Mesh Mapper (field cross-check)
 *
 * The WiFi beacon vendor-IE OUI (0xFA 0x0B 0xBC, type 0x0D) is the documented
 * ODID OUI; it is matched defensively (a non-match is simply ignored), and
 * should be confirmed against a live capture when bench-testing.
 */
#include "recon_internal.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"

#define DRONE_MAX        24
#define ODID_MSG_SIZE    25
#define ODID_ID_SIZE     20
#define REEMIT_US        1000000   /* throttle re-emit per UAV to 1 Hz */

/* ODID OUI for WiFi beacon vendor IE (221/0xDD), vendor type 0x0D. */
static const uint8_t ODID_WIFI_OUI[3] = {0xFA, 0x0B, 0xBC};
#define ODID_WIFI_VTYPE  0x0D
/* BLE manufacturer-specific: company id 0xFFFA (ASTM), app code 0x0D. */
#define ODID_BLE_COMPANY 0xFFFA
#define ODID_BLE_APPCODE 0x0D

typedef recon_drone_evt_t drec_t;

static struct {
    drec_t  rec[DRONE_MAX];
    int64_t last_emit[DRONE_MAX];
    bool    used[DRONE_MAX];
    SemaphoreHandle_t lock;
} d;

static void ensure_lock(void){ if (!d.lock) d.lock = xSemaphoreCreateMutex(); }

void recon_drone_reset(void)
{
    ensure_lock();
    xSemaphoreTake(d.lock, portMAX_DELAY);
    memset(d.rec, 0, sizeof(d.rec));
    memset(d.used, 0, sizeof(d.used));
    memset(d.last_emit, 0, sizeof(d.last_emit));
    xSemaphoreGive(d.lock);
}
void recon_drone_list_clear(void){ recon_drone_reset(); }

static drec_t *find_or_add(const uint8_t mac[6], uint8_t src, int *idx_out)
{
    int freei = -1, oldest = -1; int64_t oldest_us = INT64_MAX;
    for (int i = 0; i < DRONE_MAX; i++) {
        if (d.used[i] && memcmp(d.rec[i].mac, mac, 6) == 0) { *idx_out=i; return &d.rec[i]; }
        if (!d.used[i] && freei < 0) freei = i;
        if (d.used[i] && d.last_emit[i] < oldest_us){ oldest_us=d.last_emit[i]; oldest=i; }
    }
    int i = (freei >= 0) ? freei : oldest;
    if (i < 0) return NULL;
    d.used[i] = true;
    memset(&d.rec[i], 0, sizeof(d.rec[i]));
    memcpy(d.rec[i].mac, mac, 6);
    d.rec[i].src = src;
    *idx_out = i;
    return &d.rec[i];
}

static inline int32_t rd_i32(const uint8_t *p){ return (int32_t)(p[0]|(p[1]<<8)|(p[2]<<16)|((uint32_t)p[3]<<24)); }
static inline uint16_t rd_u16(const uint8_t *p){ return (uint16_t)(p[0]|(p[1]<<8)); }

/* Decode one 25-byte ODID message into rec. Returns true if rec changed. */
static bool decode_message(const uint8_t *m, drec_t *rec)
{
    uint8_t mtype = m[0] >> 4;
    switch (mtype) {
        case 0: { /* Basic ID */
            rec->id_type = m[1] >> 4;
            rec->ua_type = m[1] & 0x0F;
            memcpy(rec->uas_id, &m[2], ODID_ID_SIZE);
            rec->uas_id[ODID_ID_SIZE] = 0;
            rec->have |= 1;
            return true;
        }
        case 1: { /* Location / Vector */
            uint8_t status = m[1];
            uint8_t speed_mult = status & 0x01;
            uint8_t ew_dir     = (status >> 1) & 0x01;
            uint8_t dir        = m[2];
            uint8_t sh         = m[3];
            rec->uav_lat_1e7 = rd_i32(&m[5]);
            rec->uav_lon_1e7 = rd_i32(&m[9]);
            uint16_t alt_baro = rd_u16(&m[13]);
            uint16_t alt_geo  = rd_u16(&m[15]);
            uint16_t height   = rd_u16(&m[17]);
            (void)alt_baro;
            rec->uav_alt_m = (int32_t)((alt_geo * 0.5f) - 1000.0f);
            rec->height_m  = (int16_t)((height  * 0.5f) - 1000.0f);
            rec->heading_deg = (uint16_t)(ew_dir ? (dir + 180) % 360 : dir);
            float spd = speed_mult ? (sh * 0.75f + 255 * 0.25f) : (sh * 0.25f);
            rec->speed_cms = (uint16_t)(spd * 100.0f);
            rec->have |= 2;
            return true;
        }
        case 4: { /* System: operator location */
            rec->op_lat_1e7 = rd_i32(&m[2]);
            rec->op_lon_1e7 = rd_i32(&m[6]);
            rec->have |= 4;
            return true;
        }
        default:
            return false;  /* Auth/SelfID/OperatorID not surfaced yet */
    }
}

/* Decode a buffer of one-or-more ODID messages (handles Message Pack 0xF). */
static bool decode_payload(const uint8_t *p, int len, drec_t *rec)
{
    if (len < ODID_MSG_SIZE) return false;
    bool changed = false;
    if ((p[0] >> 4) == 0x0F) {               /* Message Pack */
        uint8_t single = p[1];
        uint8_t count  = p[2];
        if (single != ODID_MSG_SIZE) return false;
        const uint8_t *m = p + 3;
        for (int i = 0; i < count; i++) {
            if ((m - p) + ODID_MSG_SIZE > len) break;
            changed |= decode_message(m, rec);
            m += ODID_MSG_SIZE;
        }
    } else {
        changed = decode_message(p, rec);
    }
    return changed;
}

static void maybe_emit(int idx, int8_t rssi)
{
    int64_t now = esp_timer_get_time();
    d.rec[idx].rssi = rssi;
    if (now - d.last_emit[idx] < REEMIT_US && d.last_emit[idx] != 0) return;
    bool first = (d.last_emit[idx] == 0);
    d.last_emit[idx] = now;
    recon_drone_evt_t e = d.rec[idx];
    recon_engine__emit(RECON_MSG_DRONE_EVT, &e, sizeof(e));
    if (first) {
        recon_engine__logf("DRONE RID: %.20s src=%d", e.uas_id[0]?e.uas_id:(char*)"(no id)", e.src);
        if (recon_engine__drone_lora_enabled()) {
            char txt[80];
            snprintf(txt, sizeof(txt), "DRONE DETECTED id=%.20s", e.uas_id[0]?e.uas_id:"?");
            recon_engine__lora_alert(txt);
        }
    }
}

/* ---- WiFi feed: scan a management frame for the ODID vendor IE ----------- */
void recon_drone_feed_wifi(const uint8_t *frame, uint16_t len, const uint8_t sa[6], int8_t rssi)
{
    /* beacon/probe-resp: fixed params start at 24, IEs at 36 (12B fixed). */
    if (len < 38) return;
    uint8_t subtype = (frame[0] >> 4) & 0xF;
    int ie_off = (subtype == 8 || subtype == 5) ? 36 : 24;
    const uint8_t *ie = frame + ie_off;
    int rem = len - ie_off;
    ensure_lock();
    while (rem >= 2) {
        uint8_t id = ie[0], l = ie[1];
        if (l + 2 > rem) break;
        if (id == 0xDD && l >= 4 &&
            ie[2]==ODID_WIFI_OUI[0] && ie[3]==ODID_WIFI_OUI[1] &&
            ie[4]==ODID_WIFI_OUI[2] && ie[5]==ODID_WIFI_VTYPE) {
            /* payload: [OUI(3)][type(1)][msg counter(1)][messages...] */
            const uint8_t *pl = ie + 6;         /* skip OUI+type+counter */
            int pll = l - 4;                     /* l covers OUI(3)+type(1)+body */
            if (pll > 1) { pl = ie + 7; pll -= 1; } /* also skip counter byte */
            xSemaphoreTake(d.lock, portMAX_DELAY);
            int idx; drec_t *rec = find_or_add(sa, RECON_RID_SRC_WIFI_BEACON, &idx);
            if (rec && decode_payload(pl, pll, rec)) maybe_emit(idx, rssi);
            xSemaphoreGive(d.lock);
        }
        ie += l + 2; rem -= l + 2;
    }
}

/* ---- BLE feed: scan AD structures for ODID manufacturer data ------------- */
void recon_drone_feed_ble(const uint8_t *adv, uint8_t len, const uint8_t addr[6],
                          uint8_t addr_type, int8_t rssi, bool long_range)
{
    ensure_lock();
    int i = 0;
    while (i + 1 < len) {
        uint8_t adlen = adv[i];
        if (adlen == 0 || i + 1 + adlen > len) break;
        uint8_t adtype = adv[i + 1];
        const uint8_t *val = &adv[i + 2];
        int vlen = adlen - 1;
        if (adtype == 0xFF && vlen >= 3) {           /* manufacturer specific */
            uint16_t company = val[0] | (val[1] << 8);
            if (company == ODID_BLE_COMPANY && val[2] == ODID_BLE_APPCODE) {
                /* [company(2)][appcode(1)][msg counter(1)][messages...]
                 * receiver-android parses ODID starting at offset 6 of the AD
                 * element => here val+4 (company2+app1+counter1). */
                const uint8_t *pl = val + 4;
                int pll = vlen - 4;
                if (pll >= ODID_MSG_SIZE) {
                    xSemaphoreTake(d.lock, portMAX_DELAY);
                    int idx; uint8_t src = long_range ? RECON_RID_SRC_BLE_LONG : RECON_RID_SRC_BLE_LEGACY;
                    drec_t *rec = find_or_add(addr, src, &idx);
                    if (rec) { rec->mac[0]=addr[0]; (void)addr_type;
                        if (decode_payload(pl, pll, rec)) maybe_emit(idx, rssi); }
                    xSemaphoreGive(d.lock);
                }
            }
        }
        i += 1 + adlen;
    }
}
