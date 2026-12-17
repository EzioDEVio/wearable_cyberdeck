/*
 * odid_decode.h  —  shared, header-only OpenDroneID / ASTM F3411 decoder.
 *
 * RECEIVE / DECODE ONLY. Pure byte→struct decode of ODID broadcast messages,
 * with no radio, OS or RTOS dependency, so both ends reuse one implementation:
 *   - C6 (WiFi beacon vendor-IE + BLE manufacturer data), and
 *   - P4 (BLE manufacturer data, decoded on the P4's own NimBLE host).
 *
 * Message layout verified against opendroneid/opendroneid-core-c and
 * opendroneid/receiver-android (same offsets as the C6 recon_drone.c, kept
 * byte-identical). Decodes Basic ID (0), Location/Vector (1) and System (4);
 * handles the Message Pack (0xF). Auth/SelfID/OperatorID are ignored for now.
 */
#ifndef ODID_DECODE_H
#define ODID_DECODE_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "recon_protocol.h"   /* recon_drone_evt_t, RECON_RID_SRC_* */

#define ODID_MSG_SIZE   25
#define ODID_ID_SIZE    20

/* BLE manufacturer-specific: company id 0xFFFA (ASTM), app code 0x0D. */
#define ODID_BLE_COMPANY 0xFFFA
#define ODID_BLE_APPCODE 0x0D

static inline int32_t  odid__i32(const uint8_t *p){ return (int32_t)(p[0]|(p[1]<<8)|(p[2]<<16)|((uint32_t)p[3]<<24)); }
static inline uint16_t odid__u16(const uint8_t *p){ return (uint16_t)(p[0]|(p[1]<<8)); }

/* Decode one 25-byte ODID message into rec. Returns true if rec changed. */
static inline bool odid_decode_message(const uint8_t *m, recon_drone_evt_t *rec)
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
            uint8_t status     = m[1];
            uint8_t speed_mult = status & 0x01;
            uint8_t ew_dir     = (status >> 1) & 0x01;
            uint8_t dir        = m[2];
            uint8_t sh         = m[3];
            rec->uav_lat_1e7 = odid__i32(&m[5]);
            rec->uav_lon_1e7 = odid__i32(&m[9]);
            uint16_t alt_geo  = odid__u16(&m[15]);
            uint16_t height   = odid__u16(&m[17]);
            rec->uav_alt_m = (int32_t)((alt_geo * 0.5f) - 1000.0f);
            rec->height_m  = (int16_t)((height  * 0.5f) - 1000.0f);
            rec->heading_deg = (uint16_t)(ew_dir ? (dir + 180) % 360 : dir);
            float spd = speed_mult ? (sh * 0.75f + 255 * 0.25f) : (sh * 0.25f);
            rec->speed_cms = (uint16_t)(spd * 100.0f);
            rec->have |= 2;
            return true;
        }
        case 4: { /* System: operator location */
            rec->op_lat_1e7 = odid__i32(&m[2]);
            rec->op_lon_1e7 = odid__i32(&m[6]);
            rec->have |= 4;
            return true;
        }
        default:
            return false;
    }
}

/* Decode a buffer of one-or-more ODID messages (handles Message Pack 0xF). */
static inline bool odid_decode_payload(const uint8_t *p, int len, recon_drone_evt_t *rec)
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
            changed |= odid_decode_message(m, rec);
            m += ODID_MSG_SIZE;
        }
    } else {
        changed = odid_decode_message(p, rec);
    }
    return changed;
}

/* Walk a BLE advertising buffer's AD structures; if it carries ODID
 * manufacturer data (company 0xFFFA, app 0x0D), decode it into rec and return
 * true. rec is NOT cleared here — the caller owns the per-UAV record. */
static inline bool odid_ble_scan_adv(const uint8_t *adv, uint8_t len, recon_drone_evt_t *rec)
{
    bool changed = false;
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
                /* [company(2)][appcode(1)][msg counter(1)][messages...] */
                const uint8_t *pl = val + 4;
                int pll = vlen - 4;
                if (pll >= ODID_MSG_SIZE)
                    changed |= odid_decode_payload(pl, pll, rec);
            }
        }
        i += 1 + adlen;
    }
    return changed;
}

#endif /* ODID_DECODE_H */
