/*
 * recon_protocol.h  —  Shared wire schema for the P4 <-> C6 recon link.
 *
 * PASSIVE / DEFENSIVE build: everything here is RECEIVE / DECODE ONLY. There is
 * deliberately no command or message for transmitting 802.11 frames, deauth,
 * beacon/probe spam, fake APs, or BLE advertising. The C6 never transmits on
 * behalf of recon; it only listens, parses, and reports. Normal WiFi (the stock
 * ESP-Hosted stack) still transmits in NORMAL mode as usual — that is untouched.
 *
 * This single header is the source of truth for the message set that the
 * ESP32-P4 (host/UI) and the ESP32-C6 (radio) exchange. It is compiled into
 * BOTH firmwares so the two sides can never drift.
 *
 * Transport: the messages below are carried as the payload of a private channel
 * that rides the EXISTING ESP-Hosted SDIO link (see recon_transport). Recon
 * traffic travels on its own interface number so it never collides with the
 * stock WiFi/BT RPC + data path.
 *
 * Framing on the channel (little-endian):
 *   [0]    magic    = RECON_MAGIC_BYTE (0xA7)
 *   [1]    version  = RECON_PROTO_VER
 *   [2]    type     = recon_msg_type_t
 *   [3]    seq      = rolling sequence (host sets on CMD; C6 echoes on ACK/END)
 *   [4..5] length   = payload length (uint16 LE)
 *   [6..]  payload  = type-specific struct below
 *   [last] crc8     = CRC-8 over bytes [0 .. 6+length-1]
 *
 * Plain packed C structs (not protobuf) on purpose: keeps the recon channel
 * independent of ESP-Hosted's generated .proto so a version bump cannot break
 * us. The engine is written against recon_engine.h, not this wire format.
 *
 * Owner's personal device; authorized testing on networks the owner controls.
 */
#ifndef RECON_PROTOCOL_H
#define RECON_PROTOCOL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RECON_MAGIC_BYTE   0xA7
#define RECON_PROTO_VER    1
#define RECON_HDR_LEN      6
#define RECON_MAX_PAYLOAD  512
#define RECON_SSID_MAX     32

/* ---- message types ------------------------------------------------------ */
typedef enum {
    /* host -> C6 (commands) */
    RECON_MSG_GET_CAPS       = 0x01, /* no payload -> C6 replies CAPS */
    RECON_MSG_SET_MODE       = 0x10, /* recon_set_mode_t */
    RECON_MSG_SET_CHANNEL    = 0x11, /* recon_set_channel_t (WIFI_SNIFF) */
    RECON_MSG_CHANNEL_HOP    = 0x12, /* recon_channel_hop_t */
    RECON_MSG_SNIFF          = 0x13, /* recon_sniff_t (start/stop + filter) */
    RECON_MSG_LIST_CLEAR     = 0x14, /* recon_list_clear_t */
    RECON_MSG_BLE_SCAN       = 0x15, /* recon_onoff_t (BLE_SCAN) */
    RECON_MSG_DRONE          = 0x16, /* recon_onoff_t (DRONE_ID) */
    RECON_MSG_STOP           = 0x1F, /* stop activity, stay in current mode */

    /* C6 -> host (replies / stream) */
    RECON_MSG_ACK            = 0x80, /* recon_ack_t (echoes seq) */
    RECON_MSG_END            = 0x81, /* recon_end_t (command finished) */
    RECON_MSG_ERR            = 0x82, /* recon_err_t */
    RECON_MSG_CAPS           = 0x83, /* recon_caps_t */
    RECON_MSG_MODE           = 0x84, /* recon_mode_evt_t (mode changed) */
    RECON_MSG_AP             = 0x85, /* recon_ap_evt_t */
    RECON_MSG_STA            = 0x86, /* recon_sta_evt_t */
    RECON_MSG_PKT            = 0x87, /* recon_pkt_evt_t (counters) */
    RECON_MSG_CAPTURE        = 0x88, /* recon_capture_evt_t + raw bytes appended */
    RECON_MSG_BLEDEV         = 0x89, /* recon_bledev_evt_t */
    RECON_MSG_DRONE_EVT      = 0x8B, /* recon_drone_evt_t (Remote ID) */
    RECON_MSG_LOG            = 0x8A, /* ascii text, length = strlen (no NUL needed) */
} recon_msg_type_t;

/* ---- enums shared by both sides ----------------------------------------- */
typedef enum {
    RECON_MODE_NORMAL     = 0,  /* stock ESP-Hosted WiFi (host internet works)  */
    RECON_MODE_WIFI_SNIFF = 1,  /* promiscuous receive-only sniff               */
    RECON_MODE_BLE_SCAN   = 2,  /* BLE observer (receive-only scan)             */
    RECON_MODE_DRONE_ID   = 3,  /* Remote ID "drone radar": WiFi+BLE RID decode */
} recon_mode_t;

/* sniff filter bitmask (which management/data frames to account + capture) */
#define RECON_SNIFF_BEACON    (1u << 0)
#define RECON_SNIFF_PROBE     (1u << 1)
#define RECON_SNIFF_DEAUTH    (1u << 2)  /* observe/count only (we never send) */
#define RECON_SNIFF_EAPOL     (1u << 3)  /* PMKID / 4-way handshake capture    */
#define RECON_SNIFF_DATA      (1u << 4)
#define RECON_SNIFF_ALL       (0xFFu)

typedef enum {
    RECON_LIST_APS   = 0,
    RECON_LIST_STAS  = 1,
    RECON_LIST_BLE   = 2,
    RECON_LIST_DRONE = 3,
} recon_list_kind_t;

typedef enum {
    RECON_ERR_NONE          = 0,
    RECON_ERR_BAD_MSG       = 1,
    RECON_ERR_BAD_MODE      = 2,
    RECON_ERR_BUSY          = 3,
    RECON_ERR_UNSUPPORTED   = 4,
    RECON_ERR_INTERNAL      = 6,
} recon_err_code_t;

/* capability bits reported in recon_caps_t.features (all receive-only) */
#define RECON_CAP_WIFI_SNIFF   (1u << 0)
#define RECON_CAP_EAPOL        (1u << 2)
#define RECON_CAP_BLE_SCAN     (1u << 3)
#define RECON_CAP_DRONE_ID     (1u << 6)

/* Remote ID source transport */
typedef enum {
    RECON_RID_SRC_WIFI_BEACON = 0,
    RECON_RID_SRC_WIFI_NAN    = 1,
    RECON_RID_SRC_BLE_LEGACY  = 2,
    RECON_RID_SRC_BLE_LONG    = 3,
} recon_rid_src_t;

/* ---- payload structs (all packed, little-endian) ------------------------ */
#pragma pack(push, 1)

typedef struct { uint8_t mode; } recon_set_mode_t;             /* recon_mode_t */
typedef struct { uint8_t channel; } recon_set_channel_t;       /* 1..14        */
typedef struct { uint8_t on; } recon_onoff_t;                  /* generic start/stop */

typedef struct {
    uint8_t  enable;      /* 0/1 */
    uint16_t dwell_ms;    /* per-channel dwell when hopping */
    uint8_t  n_channels;  /* number of valid entries (0 = 1..13) */
    uint8_t  channels[14];
} recon_channel_hop_t;

typedef struct {
    uint8_t  start;       /* 1 = start sniff, 0 = stop */
    uint8_t  filter;      /* RECON_SNIFF_* bitmask */
} recon_sniff_t;

typedef struct { uint8_t kind; } recon_list_clear_t;           /* recon_list_kind_t */

typedef struct { uint8_t seq; } recon_ack_t;

typedef struct {
    uint8_t seq;
    uint8_t status;       /* recon_err_code_t (NONE on success) */
} recon_end_t;

typedef struct {
    uint8_t seq;
    uint8_t code;         /* recon_err_code_t */
    /* ascii detail may follow, length = msg.length - sizeof(recon_err_t) */
} recon_err_t;

typedef struct {
    uint8_t  proto_ver;
    uint32_t features;    /* RECON_CAP_* bitmask */
    uint8_t  fw_major, fw_minor, fw_patch;   /* our recon build */
    char     base[24];    /* base firmware id, e.g. "esp-hosted 2.3.2" */
} recon_caps_t;

typedef struct {
    uint8_t mode;             /* current recon_mode_t */
    uint8_t wifi_suspended;   /* 1 while a recon mode holds the radio */
} recon_mode_evt_t;

typedef struct {
    uint8_t  bssid[6];
    int8_t   rssi;
    uint8_t  channel;
    uint8_t  enc;             /* 0 open, 1 wep, 2 wpa, 3 wpa2, 4 wpa3, 5 wpa2/3 */
    uint8_t  ssid_len;        /* 0..32 */
    char     ssid[RECON_SSID_MAX];
} recon_ap_evt_t;

typedef struct {
    uint8_t  mac[6];
    uint8_t  bssid[6];        /* AP it is associated with / probing (00 if unknown) */
    int8_t   rssi;
    uint8_t  channel;
} recon_sta_evt_t;

typedef struct {
    uint32_t beacons;
    uint32_t probes;
    uint32_t deauths;         /* observed on the air, not sent by us */
    uint32_t eapol;
    uint32_t data;
    uint8_t  channel;         /* channel these counts were last seen on */
} recon_pkt_evt_t;

/* capture metadata; the raw frame bytes are appended right after this struct
 * in the same message payload (length - sizeof(recon_capture_evt_t) bytes). */
typedef struct {
    uint8_t  kind;            /* 0 = EAPOL frame, 1 = PMKID, 2 = beacon (for pcap) */
    uint8_t  bssid[6];
    uint8_t  sta[6];
    uint8_t  channel;
    uint16_t raw_len;         /* bytes of raw frame that follow */
} recon_capture_evt_t;

typedef struct {
    uint8_t  addr[6];
    uint8_t  addr_type;       /* 0 public, 1 random */
    int8_t   rssi;
    uint8_t  name_len;        /* 0..29 */
    char     name[29];
} recon_bledev_evt_t;

/* Decoded Drone Remote ID (OpenDroneID / ASTM F3411). Consolidated per UAV;
 * fields are 0/empty when that RID message wasn't (yet) seen for this UAV.
 * Coordinates are 1e7 degrees (int32), altitudes in 0.5 m units offset -1000 m
 * per the ODID encoding (we pass meters already decoded as float-free int). */
typedef struct {
    uint8_t  src;             /* recon_rid_src_t */
    uint8_t  mac[6];          /* transmitter MAC (BLE addr or WiFi SA) */
    int8_t   rssi;
    uint8_t  id_type;         /* ODID Basic ID: 1=serial,2=CAA reg,3=UTM UUID */
    uint8_t  ua_type;         /* ODID UA type (1=aeroplane,2=helicopter,...)  */
    char     uas_id[21];      /* Basic ID string (NUL-padded)                 */
    int32_t  uav_lat_1e7;     /* Location message                            */
    int32_t  uav_lon_1e7;
    int32_t  uav_alt_m;       /* geodetic altitude, meters (decoded)          */
    int16_t  height_m;        /* height above takeoff, meters                 */
    uint16_t speed_cms;       /* horizontal speed, cm/s                        */
    uint16_t heading_deg;     /* 0..359                                        */
    int32_t  op_lat_1e7;      /* System message: operator location            */
    int32_t  op_lon_1e7;
    uint8_t  have;            /* bitmask: 1=basic 2=location 4=system          */
} recon_drone_evt_t;

#pragma pack(pop)

/* ---- tiny CRC-8 (poly 0x07) shared by both sides ------------------------ */
static inline uint8_t recon_crc8(const uint8_t *d, uint32_t n)
{
    uint8_t c = 0;
    for (uint32_t i = 0; i < n; i++) {
        c ^= d[i];
        for (int b = 0; b < 8; b++)
            c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
    }
    return c;
}

#ifdef __cplusplus
}
#endif
#endif /* RECON_PROTOCOL_H */
