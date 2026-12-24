/*
 * Meshtastic client over UART (serial module in PROTO mode / stream API)
 * Frame: 0x94 0xC3 <len_hi> <len_lo> <protobuf FromRadio/ToRadio>
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define MESH_BROADCAST     0xFFFFFFFFu
#define MESH_MAX_NODES     80
#define MESH_MAX_MSGS      300   /* PSRAM ring, also kept on the SD card */
#define MESH_TEXT_MAX      232

typedef struct {
    uint32_t num;
    char     short_name[8];
    char     long_name[40];
    bool     has_pos;
    double   lat, lon;
    int32_t  alt;
    uint32_t last_heard;     /* epoch seconds (node clock) */
    uint32_t heard_ms;       /* local uptime when last updated */
    float    snr;
    int32_t  rssi;
    uint8_t  battery;        /* 0 = unknown, 101 = powered */
    float    voltage;
    int8_t   hops;           /* -1 unknown */
} mesh_node_t;

typedef struct {
    uint32_t from, to;
    uint8_t  channel;
    bool     outgoing;
    uint32_t time;           /* epoch seconds, 0 if unknown */
    float    snr;
    int32_t  rssi;
    uint32_t id;             /* packet id (outgoing: used to match delivery acks) */
    uint32_t seq;            /* local order, increases with every message */
    uint8_t  status;         /* MSG_ST_* (outgoing only) */
    bool     history;        /* loaded from the SD card at boot (already read) */
    char     text[MESH_TEXT_MAX + 1];
} mesh_msg_t;

/* delivery state of an outgoing message */
enum { MSG_ST_NONE = 0, MSG_ST_SENDING, MSG_ST_RELAYED, MSG_ST_DELIVERED, MSG_ST_FAILED };

#define MESH_TRACE_MAX 8
typedef struct {
    uint32_t dest;
    uint32_t req_id;
    uint32_t sent_ms;
    uint8_t  state;          /* 0 idle, 1 waiting, 2 got route, 3 failed */
    uint8_t  n_fwd, n_back;
    uint32_t fwd[MESH_TRACE_MAX], back[MESH_TRACE_MAX];
    float    snr_fwd[MESH_TRACE_MAX + 1], snr_back[MESH_TRACE_MAX + 1];
    bool     has_back;
} mesh_trace_t;

typedef struct {
    bool     link_up;        /* frames received in the last 20 s */
    bool     config_done;
    uint32_t my_num;
    char     my_short[8];
    uint16_t node_count;
    uint32_t rx_frames, tx_frames, rx_text;
    uint32_t msg_rev;        /* increments on every new message */
    uint32_t node_rev;       /* increments on node DB change */
    uint32_t trace_rev;      /* increments when a trace route answer arrives */
    char     channel_names[8][16];
} mesh_status_t;

void mesh_init(void);
void mesh_get_status(mesh_status_t *out);
/* Copies nodes (sorted by last heard, newest first); returns count */
int  mesh_get_nodes(mesh_node_t *out, int max);
bool mesh_get_node(uint32_t num, mesh_node_t *out);
/* Copies messages oldest first; returns count */
int  mesh_get_messages(mesh_msg_t *out, int max);
const char *mesh_node_label(uint32_t num, char *buf, int len);

bool mesh_send_text(const char *text, uint32_t dest, uint8_t channel);
bool mesh_send_position(double lat, double lon, int32_t alt_m, uint8_t channel);
void mesh_request_config(void);
/* Trace route to a node (who relays between us); the answer arrives later, see mesh_get_trace */
bool mesh_traceroute(uint32_t dest, uint8_t channel);
void mesh_get_trace(mesh_trace_t *out);
