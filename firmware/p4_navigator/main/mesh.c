/*
 * Meshtastic stream-API client (UART).
 * Decodes FromRadio: packet, my_info, node_info, channel, config_complete, rebooted.
 * Encodes ToRadio: want_config_id, heartbeat, text + position packets.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "driver/uart.h"
#include "app_config.h"
#include "mesh.h"
#include "pb.h"
#include "storage.h"
#include "esp_heap_caps.h"
#include <sys/stat.h>

static const char *TAG = "mesh";

/* Meshtastic protobuf field numbers (meshtastic/mesh.proto, portnums.proto) */
enum { FR_ID = 1, FR_PACKET = 2, FR_MY_INFO = 3, FR_NODE_INFO = 4, FR_CONFIG_COMPLETE = 7, FR_REBOOTED = 8, FR_CHANNEL = 10 };
enum { TR_PACKET = 1, TR_WANT_CONFIG = 3, TR_HEARTBEAT = 7 };
enum { MP_FROM = 1, MP_TO = 2, MP_CHANNEL = 3, MP_DECODED = 4, MP_ID = 6, MP_RX_TIME = 7, MP_RX_SNR = 8,
       MP_HOP_LIMIT = 9, MP_WANT_ACK = 10, MP_RX_RSSI = 12, MP_HOP_START = 15
     };
enum { DATA_PORTNUM = 1, DATA_PAYLOAD = 2, DATA_WANT_RESPONSE = 3, DATA_REQUEST_ID = 6 };
enum { PORT_TEXT = 1, PORT_POSITION = 3, PORT_NODEINFO = 4, PORT_ROUTING = 5, PORT_TELEMETRY = 67, PORT_TRACEROUTE = 70 };
enum { NI_NUM = 1, NI_USER = 2, NI_POSITION = 3, NI_SNR = 4, NI_LAST_HEARD = 5, NI_METRICS = 6, NI_HOPS = 9 };
enum { USER_ID = 1, USER_LONG = 2, USER_SHORT = 3 };
enum { POS_LAT = 1, POS_LON = 2, POS_ALT = 3, POS_TIME = 4 };

#define FRAME_MAX 512

static SemaphoreHandle_t s_lock;
static mesh_status_t s_st;
static mesh_node_t s_nodes[MESH_MAX_NODES];
static int s_node_count;
static mesh_msg_t *s_msgs;      /* PSRAM ring of MESH_MAX_MSGS */
static int s_msg_head, s_msg_count;
static uint32_t s_seq;
static mesh_trace_t s_trace;
#define HIST_DIR  "/sdcard/mesh"
#define HIST_FILE HIST_DIR "/history.txt"
static uint32_t s_last_rx_ms;
static volatile bool s_want_config;

static inline uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* ------------------------------------------------------------------ nodes */
static mesh_node_t *node_get(uint32_t num, bool create)
{
    for (int i = 0; i < s_node_count; i++) {
        if (s_nodes[i].num == num) {
            return &s_nodes[i];
        }
    }
    if (!create) {
        return NULL;
    }
    int idx = s_node_count;
    if (s_node_count < MESH_MAX_NODES) {
        s_node_count++;
    } else {
        /* replace the least recently heard node */
        idx = 0;
        for (int i = 1; i < s_node_count; i++) {
            if (s_nodes[i].heard_ms < s_nodes[idx].heard_ms) {
                idx = i;
            }
        }
    }
    mesh_node_t *n = &s_nodes[idx];
    memset(n, 0, sizeof(*n));
    n->num = num;
    n->hops = -1;
    snprintf(n->short_name, sizeof(n->short_name), "%04lx", (unsigned long)(num & 0xFFFF));
    s_st.node_count = s_node_count;
    return n;
}

static void copy_str(char *dst, size_t cap, const pb_field_t *f)
{
    size_t l = f->len < cap - 1 ? f->len : cap - 1;
    memcpy(dst, f->data, l);
    dst[l] = 0;
}

static void decode_user(mesh_node_t *n, const uint8_t *d, size_t len)
{
    pb_reader_t r;
    pb_field_t f;
    pb_reader_init(&r, d, len);
    while (pb_next(&r, &f)) {
        if (f.wt != PB_LEN) {
            continue;
        }
        if (f.field == USER_LONG) {
            copy_str(n->long_name, sizeof(n->long_name), &f);
        } else if (f.field == USER_SHORT) {
            copy_str(n->short_name, sizeof(n->short_name), &f);
        }
    }
}

static void decode_position(mesh_node_t *n, const uint8_t *d, size_t len)
{
    pb_reader_t r;
    pb_field_t f;
    int32_t lat_i = 0, lon_i = 0;
    bool has_lat = false, has_lon = false;
    pb_reader_init(&r, d, len);
    while (pb_next(&r, &f)) {
        if (f.field == POS_LAT && f.wt == PB_I32) {
            lat_i = (int32_t)(uint32_t)f.v;
            has_lat = true;
        } else if (f.field == POS_LON && f.wt == PB_I32) {
            lon_i = (int32_t)(uint32_t)f.v;
            has_lon = true;
        } else if (f.field == POS_ALT && f.wt == PB_VARINT) {
            n->alt = (int32_t)f.v;
        }
    }
    if (has_lat && has_lon && (lat_i != 0 || lon_i != 0)) {
        n->lat = lat_i * 1e-7;
        n->lon = lon_i * 1e-7;
        n->has_pos = true;
    }
}

static void decode_metrics(mesh_node_t *n, const uint8_t *d, size_t len)
{
    pb_reader_t r;
    pb_field_t f;
    pb_reader_init(&r, d, len);
    while (pb_next(&r, &f)) {
        if (f.field == 1 && f.wt == PB_VARINT) {
            n->battery = (uint8_t)f.v;
        } else if (f.field == 2 && f.wt == PB_I32) {
            n->voltage = pb_as_float(&f);
        }
    }
}

static void decode_node_info(const uint8_t *d, size_t len)
{
    pb_reader_t r;
    pb_field_t f;
    uint32_t num = 0;
    /* first pass: node number */
    pb_reader_init(&r, d, len);
    while (pb_next(&r, &f)) {
        if (f.field == NI_NUM && f.wt == PB_VARINT) {
            num = (uint32_t)f.v;
        }
    }
    if (!num) {
        return;
    }
    mesh_node_t *n = node_get(num, true);
    pb_reader_init(&r, d, len);
    while (pb_next(&r, &f)) {
        switch (f.field) {
        case NI_USER:     if (f.wt == PB_LEN) decode_user(n, f.data, f.len); break;
        case NI_POSITION: if (f.wt == PB_LEN) decode_position(n, f.data, f.len); break;
        case NI_SNR:      if (f.wt == PB_I32) n->snr = pb_as_float(&f); break;
        case NI_LAST_HEARD: if (f.wt == PB_I32) n->last_heard = (uint32_t)f.v; break;
        case NI_METRICS:  if (f.wt == PB_LEN) decode_metrics(n, f.data, f.len); break;
        case NI_HOPS:     if (f.wt == PB_VARINT) n->hops = (int8_t)f.v; break;
        default: break;
        }
    }
    if (n->last_heard) {
        /* approximate local "heard" time from node clock age */
        uint32_t age = 0;
        time_t t = time(NULL);
        if (t > 1700000000 && (uint32_t)t > n->last_heard) {
            age = (uint32_t)t - n->last_heard;
        }
        uint32_t nm = now_ms();
        n->heard_ms = age * 1000 < nm ? nm - age * 1000 : 1;
    }
    if (num == s_st.my_num) {
        snprintf(s_st.my_short, sizeof(s_st.my_short), "%s", n->short_name);
    }
    s_st.node_rev++;
}

static void decode_channel(const uint8_t *d, size_t len)
{
    pb_reader_t r, r2;
    pb_field_t f, g;
    int index = 0, role = 0;
    char name[16] = "";
    pb_reader_init(&r, d, len);
    while (pb_next(&r, &f)) {
        if (f.field == 1 && f.wt == PB_VARINT) {
            index = (int)f.v;
        } else if (f.field == 3 && f.wt == PB_VARINT) {
            role = (int)f.v;
        } else if (f.field == 2 && f.wt == PB_LEN) {
            pb_reader_init(&r2, f.data, f.len);
            while (pb_next(&r2, &g)) {
                if (g.field == 3 && g.wt == PB_LEN) {
                    copy_str(name, sizeof(name), &g);
                }
            }
        }
    }
    if (index < 0 || index > 7) {
        return;
    }
    if (role == 0) {
        s_st.channel_names[index][0] = 0;
    } else if (name[0]) {
        snprintf(s_st.channel_names[index], 16, "%s", name);
    } else {
        snprintf(s_st.channel_names[index], 16, "%s", role == 1 ? "Primary" : "Ch");
    }
}

/* ---- message history on the SD card: one line per message, "A" lines update delivery state */
static void hist_open_append(FILE **f)
{
    *f = NULL;
    if (!g_sd_mounted) {
        return;
    }
    *f = fopen(HIST_FILE, "a");
    if (!*f) {
        mkdir(HIST_DIR, 0775);
        *f = fopen(HIST_FILE, "a");
    }
}

static void hist_write_msg(const mesh_msg_t *m)
{
    FILE *f;
    hist_open_append(&f);
    if (!f) {
        return;
    }
    char t[MESH_TEXT_MAX + 1];
    snprintf(t, sizeof(t), "%s", m->text);
    for (char *p = t; *p; p++) {
        if (*p == '\t' || *p == '\n' || *p == '\r') {
            *p = ' ';
        }
    }
    fprintf(f, "M\t%lu\t%08lx\t%08lx\t%u\t%u\t%u\t%08lx\t%.1f\t%s\n", (unsigned long)m->time, (unsigned long)m->from,
            (unsigned long)m->to, m->channel, m->outgoing, m->status, (unsigned long)m->id, m->snr, t);
    fclose(f);
}

static void hist_write_status(uint32_t id, uint8_t st)
{
    FILE *f;
    hist_open_append(&f);
    if (f) {
        fprintf(f, "A\t%08lx\t%u\n", (unsigned long)id, st);
        fclose(f);
    }
}

static void push_msg_raw(const mesh_msg_t *m);

/* load the newest messages from the card (called once the card is mounted) */
static void hist_load(void)
{
    FILE *f = fopen(HIST_FILE, "r");
    if (!f) {
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    long start = sz > 160000 ? sz - 160000 : 0;
    fseek(f, start, SEEK_SET);
    char *line = malloc(MESH_TEXT_MAX + 128);
    if (!line) {
        fclose(f);
        return;
    }
    if (start) {
        fgets(line, MESH_TEXT_MAX + 128, f);   /* skip the partial line */
    }
    int n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    while (fgets(line, MESH_TEXT_MAX + 128, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == 'A' && line[1] == '\t') {
            unsigned long id;
            unsigned st;
            if (sscanf(line + 2, "%lx\t%u", &id, &st) == 2) {
                for (int i = 0; i < s_msg_count; i++) {
                    mesh_msg_t *m = &s_msgs[(s_msg_head + MESH_MAX_MSGS - 1 - i) % MESH_MAX_MSGS];
                    if (m->outgoing && m->id == id) {
                        m->status = (uint8_t)st;
                        break;
                    }
                }
            }
            continue;
        }
        if (line[0] != 'M' || line[1] != '\t') {
            continue;
        }
        mesh_msg_t m = {0};
        unsigned long tm, fr, to, id;
        unsigned ch, out, st;
        float snr;
        int pos = 0;
        if (sscanf(line + 2, "%lu\t%lx\t%lx\t%u\t%u\t%u\t%lx\t%f\t%n", &tm, &fr, &to, &ch, &out, &st, &id, &snr, &pos) < 8 || !pos) {
            continue;
        }
        m.time = tm;
        m.from = fr;
        m.to = to;
        m.channel = ch;
        m.outgoing = out;
        m.status = st == MSG_ST_SENDING ? MSG_ST_NONE : st;   /* no answer came before the restart */
        m.id = id;
        m.snr = snr;
        m.history = true;
        snprintf(m.text, sizeof(m.text), "%s", line + 2 + pos);
        push_msg_raw(&m);
        n++;
    }
    if (n) {
        s_st.msg_rev++;
    }
    xSemaphoreGive(s_lock);
    free(line);
    fclose(f);
    ESP_LOGI(TAG, "history: %d messages loaded", n);
}

static void push_msg_raw(const mesh_msg_t *m)
{
    s_msgs[s_msg_head] = *m;
    s_msgs[s_msg_head].seq = ++s_seq;
    s_msg_head = (s_msg_head + 1) % MESH_MAX_MSGS;
    if (s_msg_count < MESH_MAX_MSGS) {
        s_msg_count++;
    }
}

static void push_msg(const mesh_msg_t *m)
{
    hist_write_msg(m);
    s_msgs[s_msg_head] = *m;
    s_msgs[s_msg_head].seq = ++s_seq;
    s_msg_head = (s_msg_head + 1) % MESH_MAX_MSGS;
    if (s_msg_count < MESH_MAX_MSGS) {
        s_msg_count++;
    }
    s_st.msg_rev++;
}

/* delivery acks: Routing{error_reason=3} answering one of our packets */
static void handle_routing(uint32_t from, uint32_t req, const uint8_t *p, size_t plen)
{
    uint32_t err = 0;
    if (p) {
        pb_reader_t r;
        pb_field_t f;
        pb_reader_init(&r, p, plen);
        while (pb_next(&r, &f)) {
            if (f.field == 3 && f.wt == PB_VARINT) {
                err = (uint32_t)f.v;
            }
        }
    }
    if (req == s_trace.req_id && s_trace.state == 1 && err) {
        s_trace.state = 3;              /* e.g. no route / no response */
        s_st.trace_rev++;
    }
    for (int i = 0; i < s_msg_count; i++) {
        mesh_msg_t *m = &s_msgs[(s_msg_head + MESH_MAX_MSGS - 1 - i) % MESH_MAX_MSGS];
        if (!m->outgoing || m->id != req) {
            continue;
        }
        uint8_t st = m->status;
        if (err) {
            if (st != MSG_ST_DELIVERED) {
                st = MSG_ST_FAILED;
            }
        } else if (m->to != MESH_BROADCAST && from == m->to) {
            st = MSG_ST_DELIVERED;
        } else if (st != MSG_ST_DELIVERED) {
            st = MSG_ST_RELAYED;         /* our radio heard it repeated / sent it on */
        }
        if (st != m->status) {
            m->status = st;
            hist_write_status(m->id, st);
            s_st.msg_rev++;
        }
        ESP_LOGI(TAG, "ack %08lx from %08lx err %lu -> %u", (unsigned long)req, (unsigned long)from, (unsigned long)err, st);
        break;
    }
}

/* RouteDiscovery{route=1 fixed32*, snr_towards=2 int32*, route_back=3, snr_back=4} (packed or not) */
static void route_list(const pb_field_t *f, uint32_t *out, uint8_t *n)
{
    if (f->wt == PB_I32) {
        if (*n < MESH_TRACE_MAX) {
            out[(*n)++] = (uint32_t)f->v;
        }
    } else if (f->wt == PB_LEN) {
        for (size_t o = 0; o + 4 <= f->len && *n < MESH_TRACE_MAX; o += 4) {
            const uint8_t *b = f->data + o;
            out[(*n)++] = b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24);
        }
    }
}

static void snr_list(const pb_field_t *f, float *out, int *n)
{
    if (f->wt == PB_VARINT) {
        if (*n <= MESH_TRACE_MAX) {
            out[(*n)++] = (int32_t)f->v / 4.0f;
        }
    } else if (f->wt == PB_LEN) {
        size_t o = 0;
        while (o < f->len && *n <= MESH_TRACE_MAX) {
            uint64_t v = 0;
            int sh = 0;
            while (o < f->len) {
                uint8_t c = f->data[o++];
                v |= (uint64_t)(c & 0x7F) << sh;
                sh += 7;
                if (!(c & 0x80)) {
                    break;
                }
            }
            out[(*n)++] = (int32_t)(int64_t)v / 4.0f;
        }
    }
}

static void decode_route(const uint8_t *p, size_t plen, float rx_snr)
{
    pb_reader_t r;
    pb_field_t f;
    int nsf = 0, nsb = 0;
    s_trace.n_fwd = s_trace.n_back = 0;
    s_trace.has_back = false;
    pb_reader_init(&r, p, plen);
    while (pb_next(&r, &f)) {
        switch (f.field) {
        case 1: route_list(&f, s_trace.fwd, &s_trace.n_fwd); break;
        case 2: snr_list(&f, s_trace.snr_fwd, &nsf); break;
        case 3: route_list(&f, s_trace.back, &s_trace.n_back); s_trace.has_back = true; break;
        case 4: snr_list(&f, s_trace.snr_back, &nsb); s_trace.has_back = true; break;
        default: break;
        }
    }
    if (nsb <= s_trace.n_back && nsb <= MESH_TRACE_MAX) {
        s_trace.snr_back[nsb] = rx_snr;     /* last hop back to us */
    }
    s_trace.state = 2;
    s_st.trace_rev++;
    ESP_LOGI(TAG, "trace: %d hops out, %d back", s_trace.n_fwd, s_trace.n_back);
}

static void decode_packet(const uint8_t *d, size_t len)
{
    pb_reader_t r, rd;
    pb_field_t f, g;
    uint32_t from = 0, to = 0, rx_time = 0;
    uint8_t channel = 0;
    float snr = 0;
    int32_t rssi = 0;
    int hop_limit = -1, hop_start = -1;
    const uint8_t *data = NULL;
    size_t data_len = 0;

    pb_reader_init(&r, d, len);
    while (pb_next(&r, &f)) {
        switch (f.field) {
        case MP_FROM:     from = (uint32_t)f.v; break;
        case MP_TO:       to = (uint32_t)f.v; break;
        case MP_CHANNEL:  channel = (uint8_t)f.v; break;
        case MP_DECODED:  if (f.wt == PB_LEN) {
                data = f.data;
                data_len = f.len;
            } break;
        case MP_RX_TIME:  rx_time = (uint32_t)f.v; break;
        case MP_RX_SNR:   snr = pb_as_float(&f); break;
        case MP_RX_RSSI:  rssi = (int32_t)(int64_t)f.v; break;
        case MP_HOP_LIMIT: hop_limit = (int)f.v; break;
        case MP_HOP_START: hop_start = (int)f.v; break;
        default: break;
        }
    }
    if (!data) {
        return;     /* encrypted for someone else */
    }
    uint32_t port = 0, request_id = 0;
    const uint8_t *payload = NULL;
    size_t plen = 0;
    pb_reader_init(&rd, data, data_len);
    while (pb_next(&rd, &g)) {
        if (g.field == DATA_PORTNUM && g.wt == PB_VARINT) {
            port = (uint32_t)g.v;
        } else if (g.field == DATA_PAYLOAD && g.wt == PB_LEN) {
            payload = g.data;
            plen = g.len;
        } else if (g.field == DATA_REQUEST_ID && (g.wt == PB_I32 || g.wt == PB_VARINT)) {
            request_id = (uint32_t)g.v;
        }
    }
    if (port == PORT_ROUTING && request_id) {
        handle_routing(from, request_id, payload, plen);
        return;
    }
    if (port == PORT_TRACEROUTE && request_id && request_id == s_trace.req_id && payload) {
        decode_route(payload, plen, snr);
        return;
    }

    mesh_node_t *n = from ? node_get(from, true) : NULL;
    if (n && from != s_st.my_num) {
        n->heard_ms = now_ms();
        if (rx_time) {
            n->last_heard = rx_time;
        }
        if (snr != 0) {
            n->snr = snr;
        }
        if (rssi != 0) {
            n->rssi = rssi;
        }
        if (hop_start >= 0 && hop_limit >= 0 && hop_start >= hop_limit) {
            n->hops = (int8_t)(hop_start - hop_limit);
        }
        s_st.node_rev++;
    }

    if (port == PORT_TEXT && payload) {
        mesh_msg_t m = {0};
        m.from = from;
        m.to = to;
        m.channel = channel;
        m.outgoing = (from == s_st.my_num);
        m.time = rx_time ? rx_time : (uint32_t)time(NULL);
        m.snr = snr;
        m.rssi = rssi;
        size_t l = plen < MESH_TEXT_MAX ? plen : MESH_TEXT_MAX;
        memcpy(m.text, payload, l);
        m.text[l] = 0;
        push_msg(&m);
        s_st.rx_text++;
        ESP_LOGI(TAG, "text from %08lx: %s", (unsigned long)from, m.text);
    } else if (port == PORT_POSITION && payload && n) {
        decode_position(n, payload, plen);
    } else if (port == PORT_NODEINFO && payload && n) {
        decode_user(n, payload, plen);
    } else if (port == PORT_TELEMETRY && payload && n) {
        pb_reader_t rt;
        pb_field_t t;
        pb_reader_init(&rt, payload, plen);
        while (pb_next(&rt, &t)) {
            if (t.field == 2 && t.wt == PB_LEN) {
                decode_metrics(n, t.data, t.len);
            }
        }
    }
}

static void handle_from_radio(const uint8_t *d, size_t len)
{
    pb_reader_t r;
    pb_field_t f;
    pb_reader_init(&r, d, len);
    while (pb_next(&r, &f)) {
        switch (f.field) {
        case FR_PACKET:
            if (f.wt == PB_LEN) {
                decode_packet(f.data, f.len);
            }
            break;
        case FR_MY_INFO:
            if (f.wt == PB_LEN) {
                pb_reader_t r2;
                pb_field_t g;
                pb_reader_init(&r2, f.data, f.len);
                while (pb_next(&r2, &g)) {
                    if (g.field == 1 && g.wt == PB_VARINT) {
                        s_st.my_num = (uint32_t)g.v;
                        ESP_LOGI(TAG, "my node %08lx", (unsigned long)s_st.my_num);
                    }
                }
            }
            break;
        case FR_NODE_INFO:
            if (f.wt == PB_LEN) {
                decode_node_info(f.data, f.len);
            }
            break;
        case FR_CHANNEL:
            if (f.wt == PB_LEN) {
                decode_channel(f.data, f.len);
            }
            break;
        case FR_CONFIG_COMPLETE:
            s_st.config_done = true;
            ESP_LOGI(TAG, "config complete, %d nodes", s_node_count);
            break;
        case FR_REBOOTED:
            s_want_config = true;
            break;
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------ TX */
static bool send_to_radio(const uint8_t *pb, size_t len)
{
    if (len > FRAME_MAX) {
        return false;
    }
    uint8_t hdr[4] = {0x94, 0xC3, (uint8_t)(len >> 8), (uint8_t)(len & 0xFF)};
    uart_write_bytes(MESH_UART_NUM, hdr, 4);
    uart_write_bytes(MESH_UART_NUM, pb, len);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_st.tx_frames++;
    xSemaphoreGive(s_lock);
    return true;
}

static void send_want_config(void)
{
    uint8_t buf[16];
    pb_writer_t w;
    pb_writer_init(&w, buf, sizeof(buf));
    pb_put_varint_field(&w, TR_WANT_CONFIG, (esp_random() & 0x7FFFFFFF) | 1);
    send_to_radio(buf, w.len);
}

static void send_heartbeat(void)
{
    uint8_t buf[4];
    pb_writer_t w;
    pb_writer_init(&w, buf, sizeof(buf));
    pb_put_bytes_field(&w, TR_HEARTBEAT, NULL, 0);
    send_to_radio(buf, w.len);
}

static bool send_data_ex(uint32_t port, const uint8_t *payload, size_t plen, uint32_t dest, uint8_t channel, bool want_ack,
                         bool want_response, uint32_t id)
{
    uint8_t data[300], pkt[340], top[360];
    pb_writer_t wd, wp, wt;
    pb_writer_init(&wd, data, sizeof(data));
    pb_put_varint_field(&wd, DATA_PORTNUM, port);
    pb_put_bytes_field(&wd, DATA_PAYLOAD, payload, plen);
    if (want_response) {
        pb_put_varint_field(&wd, DATA_WANT_RESPONSE, 1);
    }

    pb_writer_init(&wp, pkt, sizeof(pkt));
    pb_put_fixed32_field(&wp, MP_TO, dest);
    if (channel) {
        pb_put_varint_field(&wp, MP_CHANNEL, channel);
    }
    pb_put_bytes_field(&wp, MP_DECODED, data, wd.len);
    pb_put_fixed32_field(&wp, MP_ID, id);
    if (want_ack) {
        pb_put_varint_field(&wp, MP_WANT_ACK, 1);
    }

    pb_writer_init(&wt, top, sizeof(top));
    pb_put_bytes_field(&wt, TR_PACKET, pkt, wp.len);
    if (wd.err || wp.err || wt.err) {
        return false;
    }
    return send_to_radio(top, wt.len);
}

static uint32_t new_id(void)
{
    return (esp_random() & 0x7FFFFFFF) | 1;
}

static bool send_data(uint32_t port, const uint8_t *payload, size_t plen, uint32_t dest, uint8_t channel, bool want_ack)
{
    return send_data_ex(port, payload, plen, dest, channel, want_ack, false, new_id());
}

bool mesh_traceroute(uint32_t dest, uint8_t channel)
{
    uint32_t id = new_id();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&s_trace, 0, sizeof(s_trace));
    s_trace.dest = dest;
    s_trace.req_id = id;
    s_trace.sent_ms = now_ms();
    s_trace.state = 1;
    xSemaphoreGive(s_lock);
    return send_data_ex(PORT_TRACEROUTE, NULL, 0, dest, channel, false, true, id);
}

void mesh_get_trace(mesh_trace_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_trace.state == 1 && now_ms() - s_trace.sent_ms > 60000) {
        s_trace.state = 3;
    }
    *out = s_trace;
    xSemaphoreGive(s_lock);
}

bool mesh_send_text(const char *text, uint32_t dest, uint8_t channel)
{
    size_t l = strlen(text);
    if (l == 0 || l > MESH_TEXT_MAX) {
        return false;
    }
    uint32_t id = new_id();
    bool ok = send_data_ex(PORT_TEXT, (const uint8_t *)text, l, dest, channel, true, false, id);
    if (ok) {
        mesh_msg_t m = {0};
        m.id = id;
        m.status = MSG_ST_SENDING;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        m.from = s_st.my_num;
        m.to = dest;
        m.channel = channel;
        m.outgoing = true;
        m.time = (uint32_t)time(NULL);
        snprintf(m.text, sizeof(m.text), "%s", text);
        push_msg(&m);
        xSemaphoreGive(s_lock);
    }
    return ok;
}

bool mesh_send_position(double lat, double lon, int32_t alt_m, uint8_t channel)
{
    uint8_t pos[40];
    pb_writer_t w;
    pb_writer_init(&w, pos, sizeof(pos));
    pb_put_fixed32_field(&w, POS_LAT, (uint32_t)(int32_t)(lat * 1e7));
    pb_put_fixed32_field(&w, POS_LON, (uint32_t)(int32_t)(lon * 1e7));
    pb_put_varint_field(&w, POS_ALT, (uint64_t)(int64_t)alt_m);
    time_t t = time(NULL);
    if (t > 1700000000) {
        pb_put_fixed32_field(&w, POS_TIME, (uint32_t)t);
    }
    return send_data(PORT_POSITION, pos, w.len, MESH_BROADCAST, channel, false);
}

void mesh_request_config(void)
{
    s_want_config = true;
}

/* ------------------------------------------------------------------ RX task */
static void mesh_task(void *arg)
{
    static uint8_t frame[FRAME_MAX];
    uint8_t buf[256];
    int state = 0;
    size_t flen = 0, fpos = 0;
    uint32_t last_hb = 0, last_cfg_req = 0;

    /* wake the radio's serial port, then request the node DB */
    uint8_t wake[32];
    memset(wake, 0xC3, sizeof(wake));
    uart_write_bytes(MESH_UART_NUM, wake, sizeof(wake));
    vTaskDelay(pdMS_TO_TICKS(100));
    s_want_config = true;

    bool hist_loaded = false;
    while (1) {
        if (!hist_loaded && g_sd_mounted) {
            hist_loaded = true;
            hist_load();
        }
        int n = uart_read_bytes(MESH_UART_NUM, buf, sizeof(buf), pdMS_TO_TICKS(50));
        for (int i = 0; i < n; i++) {
            uint8_t c = buf[i];
            switch (state) {
            case 0: state = (c == 0x94) ? 1 : 0; break;
            case 1: state = (c == 0xC3) ? 2 : (c == 0x94 ? 1 : 0); break;
            case 2: flen = (size_t)c << 8; state = 3; break;
            case 3:
                flen |= c;
                fpos = 0;
                state = (flen > 0 && flen <= FRAME_MAX) ? 4 : 0;
                break;
            case 4:
                frame[fpos++] = c;
                if (fpos >= flen) {
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    s_st.rx_frames++;
                    s_last_rx_ms = (uint32_t)(esp_timer_get_time() / 1000);
                    handle_from_radio(frame, flen);
                    xSemaphoreGive(s_lock);
                    state = 0;
                }
                break;
            }
        }

        uint32_t t = now_ms();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_st.link_up = s_last_rx_ms && (t - s_last_rx_ms) < 20000;
        bool link = s_st.link_up;
        bool done = s_st.config_done;
        xSemaphoreGive(s_lock);

        /* retry config until the radio answers */
        if (s_want_config || (!done && t - last_cfg_req > 10000)) {
            s_want_config = false;
            last_cfg_req = t;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_st.config_done = false;
            xSemaphoreGive(s_lock);
            send_want_config();
        }
        if (t - last_hb > (link ? 60000 : 15000)) {
            last_hb = t;
            send_heartbeat();
        }
    }
}

void mesh_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_msgs = heap_caps_calloc(MESH_MAX_MSGS, sizeof(mesh_msg_t), MALLOC_CAP_SPIRAM);
    uart_config_t cfg = {
        .baud_rate = MESH_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(MESH_UART_NUM, 4096, 2048, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(MESH_UART_NUM, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(MESH_UART_NUM, MESH_TX_PIN, MESH_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    xTaskCreate(mesh_task, "mesh", 6144, NULL, 5, NULL);
}

/* ------------------------------------------------------------------ getters */
void mesh_get_status(mesh_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_st;
    xSemaphoreGive(s_lock);
}

static int cmp_heard(const void *a, const void *b)
{
    const mesh_node_t *x = a, *y = b;
    if (x->heard_ms != y->heard_ms) {
        return (y->heard_ms > x->heard_ms) - (y->heard_ms < x->heard_ms);
    }
    return (y->last_heard > x->last_heard) - (y->last_heard < x->last_heard);
}

int mesh_get_nodes(mesh_node_t *out, int max)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = 0;
    for (int i = 0; i < s_node_count && n < max; i++) {
        if (s_nodes[i].num != s_st.my_num) {
            out[n++] = s_nodes[i];
        }
    }
    xSemaphoreGive(s_lock);
    qsort(out, n, sizeof(mesh_node_t), cmp_heard);
    return n;
}

bool mesh_get_node(uint32_t num, mesh_node_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mesh_node_t *n = node_get(num, false);
    if (n) {
        *out = *n;
    }
    xSemaphoreGive(s_lock);
    return n != NULL;
}

int mesh_get_messages(mesh_msg_t *out, int max)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = s_msg_count < max ? s_msg_count : max;
    int start = (s_msg_head + MESH_MAX_MSGS - n) % MESH_MAX_MSGS;
    for (int i = 0; i < n; i++) {
        out[i] = s_msgs[(start + i) % MESH_MAX_MSGS];
    }
    xSemaphoreGive(s_lock);
    return n;
}

const char *mesh_node_label(uint32_t num, char *buf, int len)
{
    if (num == MESH_BROADCAST) {
        snprintf(buf, len, "ALL");
        return buf;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    mesh_node_t *n = node_get(num, false);
    if (n && n->short_name[0]) {
        snprintf(buf, len, "%s", n->short_name);
    } else {
        snprintf(buf, len, "!%08lx", (unsigned long)num);
    }
    xSemaphoreGive(s_lock);
    return buf;
}
