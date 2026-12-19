/*
 * recon_wifi.c  —  passive 802.11 receive: AP/station discovery, channel
 * activity, PMKID/EAPOL capture, and the WiFi half of drone Remote ID.
 *
 * RECEIVE ONLY. Nothing here calls esp_wifi_80211_tx() or otherwise transmits.
 * The radio is put in promiscuous mode and we parse what arrives.
 */
#include "recon_internal.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_log.h"

#define AP_MAX   64
#define STA_MAX  128
#define TAG "recon.wifi"

typedef struct {
    bool     used, dirty;
    uint8_t  bssid[6];
    int8_t   rssi;
    uint8_t  channel, enc, ssid_len;
    char     ssid[RECON_SSID_MAX];
    int64_t  last_us;
} ap_rec_t;

typedef struct {
    bool     used, dirty;
    uint8_t  mac[6], bssid[6];
    int8_t   rssi;
    uint8_t  channel;
    int64_t  last_us;
} sta_rec_t;

static struct {
    bool            entered;
    volatile bool   active;        /* sniff running */
    volatile bool   drone_mode;    /* route mgmt frames to the drone decoder */
    uint8_t         filter;
    volatile uint8_t channel;
    /* channel hop */
    bool            hop_enabled;
    uint16_t        hop_dwell_ms;
    uint8_t         hop_list[14];
    uint8_t         hop_n;
    uint8_t         hop_idx;
    /* tables */
    ap_rec_t        aps[AP_MAX];
    sta_rec_t       stas[STA_MAX];
    SemaphoreHandle_t lock;
    /* counters */
    recon_pkt_evt_t counters;
    TaskHandle_t    hop_task, rep_task;
    bool            run_tasks;
} w;

/* ---------- helpers ------------------------------------------------------- */
static inline bool mac_eq(const uint8_t *a, const uint8_t *b){ return memcmp(a,b,6)==0; }

static ap_rec_t *ap_find_or_add(const uint8_t bssid[6])
{
    int free_i = -1;
    for (int i = 0; i < AP_MAX; i++) {
        if (w.aps[i].used && mac_eq(w.aps[i].bssid, bssid)) return &w.aps[i];
        if (!w.aps[i].used && free_i < 0) free_i = i;
    }
    if (free_i < 0) return NULL;
    ap_rec_t *r = &w.aps[free_i];
    memset(r, 0, sizeof(*r));
    r->used = true;
    memcpy(r->bssid, bssid, 6);
    return r;
}

static sta_rec_t *sta_find_or_add(const uint8_t mac[6])
{
    int free_i = -1, oldest = -1; int64_t oldest_us = INT64_MAX;
    for (int i = 0; i < STA_MAX; i++) {
        if (w.stas[i].used && mac_eq(w.stas[i].mac, mac)) return &w.stas[i];
        if (!w.stas[i].used && free_i < 0) free_i = i;
        if (w.stas[i].used && w.stas[i].last_us < oldest_us){ oldest_us=w.stas[i].last_us; oldest=i; }
    }
    int idx = (free_i >= 0) ? free_i : oldest;  /* recycle oldest if full */
    if (idx < 0) return NULL;
    sta_rec_t *r = &w.stas[idx];
    memset(r, 0, sizeof(*r));
    r->used = true;
    memcpy(r->mac, mac, 6);
    return r;
}

/* Parse SSID + channel + encryption from a beacon/probe-resp body (fixed 12B
 * header already skipped by caller: timestamp+interval+caps). ie points at the
 * first information element. */
static void parse_beacon_ies(const uint8_t *ie, int len, ap_rec_t *ap, uint16_t cap)
{
    bool have_rsn = false, have_wpa = false, rsn_sae = false;
    while (len >= 2) {
        uint8_t id = ie[0], l = ie[1];
        if (l + 2 > len) break;
        const uint8_t *v = ie + 2;
        if (id == 0x00 && l <= RECON_SSID_MAX) {           /* SSID */
            ap->ssid_len = l;
            memcpy(ap->ssid, v, l);
        } else if (id == 0x03 && l >= 1) {                 /* DS param: channel */
            ap->channel = v[0];
        } else if (id == 0x30) {                           /* RSN */
            have_rsn = true;
            /* crude AKM sniff for SAE (WPA3): look for suite 00-0F-AC:8 */
            for (int k = 0; k + 4 <= l; k++)
                if (v[k]==0x00 && v[k+1]==0x0F && v[k+2]==0xAC && v[k+3]==0x08) rsn_sae=true;
        } else if (id == 0xDD && l >= 4 &&
                   v[0]==0x00 && v[1]==0x50 && v[2]==0xF2 && v[3]==0x01) {
            have_wpa = true;                               /* WPA (vendor) */
        }
        ie += l + 2; len -= l + 2;
    }
    if (rsn_sae)        ap->enc = have_wpa ? 5 : 4;        /* wpa3 / mixed */
    else if (have_rsn)  ap->enc = 3;                       /* wpa2 */
    else if (have_wpa)  ap->enc = 2;                       /* wpa */
    else if (cap & 0x0010) ap->enc = 1;                   /* privacy bit = wep */
    else                ap->enc = 0;                       /* open */
}

/* EAPOL detection in a data frame. Returns true and the frame is to be captured. */
static bool is_eapol(const uint8_t *p, int len, int hdrlen)
{
    /* LLC/SNAP: AA AA 03 00 00 00 <ethertype> */
    int off = hdrlen;
    if (len < off + 8) return false;
    if (p[off]==0xAA && p[off+1]==0xAA && p[off+2]==0x03 &&
        p[off+3]==0x00 && p[off+4]==0x00 && p[off+5]==0x00) {
        uint16_t eth = (p[off+6] << 8) | p[off+7];
        return eth == 0x888E;  /* EAPOL */
    }
    return false;
}

static int mac_hdr_len(const uint8_t *p, int len)
{
    if (len < 2) return 24;
    uint8_t fc0 = p[0], fc1 = p[1];
    uint8_t type = (fc0 >> 2) & 3, subtype = (fc0 >> 4) & 0xF;
    int h = 24;
    bool tods = fc1 & 0x01, fromds = fc1 & 0x02;
    if (tods && fromds) h += 6;                 /* addr4 (WDS) */
    if (type == 2 && (subtype & 0x08)) h += 2;  /* QoS data */
    return h;
}

/* ---------- promiscuous RX callback -------------------------------------- */
static void promisc_cb(void *buf, wifi_promiscuous_pkt_type_t ptype)
{
    if (!w.active) return;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    const uint8_t *p = pkt->payload;
    int len = pkt->rx_ctrl.sig_len;
    int8_t rssi = pkt->rx_ctrl.rssi;
    uint8_t ch = w.channel;
    if (len < 24) return;

    uint8_t fc0 = p[0];
    uint8_t type = (fc0 >> 2) & 3, subtype = (fc0 >> 4) & 0xF;

    /* Drone mode: hand management frames to the ODID decoder and stop. */
    if (w.drone_mode) {
        if (type == 0) {  /* management: beacons/action carry WiFi Remote ID */
            const uint8_t *sa = p + 10;  /* addr2 */
            recon_drone_feed_wifi(p, (uint16_t)len, sa, rssi);
        }
        return;
    }

    if (xSemaphoreTake(w.lock, pdMS_TO_TICKS(2)) != pdTRUE)
        return;  /* skip this frame if the tables are briefly busy */

    if (type == 0) {  /* management */
        const uint8_t *addr2 = p + 10;    /* SA */
        const uint8_t *addr3 = p + 16;    /* BSSID */
        if (subtype == 8 || subtype == 5) {              /* beacon / probe-resp */
            if (subtype == 8) w.counters.beacons++;
            if ((w.filter & (subtype==8?RECON_SNIFF_BEACON:RECON_SNIFF_PROBE))) {
                ap_rec_t *ap = ap_find_or_add(addr3);
                if (ap) {
                    ap->rssi = rssi; ap->channel = ch; ap->last_us = esp_timer_get_time();
                    if (len >= 36) {
                        uint16_t cap = p[34] | (p[35] << 8);
                        parse_beacon_ies(p + 36, len - 36, ap, cap);
                    }
                    ap->dirty = true;
                }
            }
        } else if (subtype == 4) {                       /* probe request */
            w.counters.probes++;
            if (w.filter & RECON_SNIFF_PROBE) {
                sta_rec_t *st = sta_find_or_add(addr2);
                if (st){ st->rssi=rssi; st->channel=ch; st->last_us=esp_timer_get_time(); st->dirty=true; }
            }
        } else if (subtype == 12 || subtype == 10) {     /* deauth / disassoc (observed) */
            w.counters.deauths++;
        }
    } else if (type == 2) {  /* data */
        w.counters.data++;
        bool tods = p[1] & 0x01, fromds = p[1] & 0x02;
        const uint8_t *a1 = p + 4, *a2 = p + 10, *a3 = p + 16;
        const uint8_t *sta_mac = NULL, *bssid = NULL;
        if (tods && !fromds)       { sta_mac = a2; bssid = a1; }
        else if (!tods && fromds)  { sta_mac = a1; bssid = a2; }
        else                       { sta_mac = a2; bssid = a3; }
        if (sta_mac && (sta_mac[0] & 0x01) == 0) {  /* unicast src only */
            sta_rec_t *st = sta_find_or_add(sta_mac);
            if (st){ st->rssi=rssi; st->channel=ch; if(bssid) memcpy(st->bssid,bssid,6); st->last_us=esp_timer_get_time(); st->dirty=true; }
        }
        /* EAPOL / PMKID capture */
        if (w.filter & RECON_SNIFF_EAPOL) {
            int hl = mac_hdr_len(p, len);
            if (is_eapol(p, len, hl)) {
                w.counters.eapol++;
                /* emit capture: metadata + raw frame (clamped) */
                uint16_t raw = (uint16_t)len;
                if (raw > RECON_MAX_PAYLOAD - sizeof(recon_capture_evt_t))
                    raw = RECON_MAX_PAYLOAD - sizeof(recon_capture_evt_t);
                uint8_t out[RECON_MAX_PAYLOAD];
                recon_capture_evt_t *c = (recon_capture_evt_t *)out;
                memset(c, 0, sizeof(*c));
                c->kind = 0; c->channel = ch; c->raw_len = raw;
                if (bssid) memcpy(c->bssid, bssid, 6);
                if (sta_mac) memcpy(c->sta, sta_mac, 6);
                memcpy(out + sizeof(*c), p, raw);
                recon_engine__emit(RECON_MSG_CAPTURE, out, sizeof(*c) + raw);
            }
        }
    }
    w.counters.channel = ch;
    xSemaphoreGive(w.lock);
}

/* ---------- tasks -------------------------------------------------------- */
static void hop_task(void *arg)
{
    while (w.run_tasks) {
        if ((w.active || w.drone_mode) && w.hop_enabled && w.hop_n > 0) {
            w.hop_idx = (w.hop_idx + 1) % w.hop_n;
            uint8_t c = w.hop_list[w.hop_idx];
            w.channel = c;
            esp_wifi_set_channel(c, WIFI_SECOND_CHAN_NONE);
            vTaskDelay(pdMS_TO_TICKS(w.hop_dwell_ms));
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    w.hop_task = NULL;
    vTaskDelete(NULL);
}

static void report_task(void *arg)
{
    int64_t last_ap = 0;
    while (w.run_tasks) {
        vTaskDelay(pdMS_TO_TICKS(250));
        if (!w.active || w.drone_mode) continue;
        /* counters */
        recon_engine__emit(RECON_MSG_PKT, &w.counters, sizeof(w.counters));
        /* dirty AP/STA every ~1s */
        int64_t now = esp_timer_get_time();
        if (now - last_ap < 900000) continue;
        last_ap = now;
        xSemaphoreTake(w.lock, portMAX_DELAY);
        for (int i = 0; i < AP_MAX; i++) {
            if (w.aps[i].used && w.aps[i].dirty) {
                recon_ap_evt_t e; memset(&e,0,sizeof(e));
                memcpy(e.bssid, w.aps[i].bssid, 6);
                e.rssi=w.aps[i].rssi; e.channel=w.aps[i].channel; e.enc=w.aps[i].enc;
                e.ssid_len=w.aps[i].ssid_len; memcpy(e.ssid,w.aps[i].ssid,w.aps[i].ssid_len);
                w.aps[i].dirty=false;
                xSemaphoreGive(w.lock);
                recon_engine__emit(RECON_MSG_AP, &e, sizeof(e));
                xSemaphoreTake(w.lock, portMAX_DELAY);
            }
        }
        for (int i = 0; i < STA_MAX; i++) {
            if (w.stas[i].used && w.stas[i].dirty) {
                recon_sta_evt_t e; memset(&e,0,sizeof(e));
                memcpy(e.mac, w.stas[i].mac, 6); memcpy(e.bssid, w.stas[i].bssid, 6);
                e.rssi=w.stas[i].rssi; e.channel=w.stas[i].channel;
                w.stas[i].dirty=false;
                xSemaphoreGive(w.lock);
                recon_engine__emit(RECON_MSG_STA, &e, sizeof(e));
                xSemaphoreTake(w.lock, portMAX_DELAY);
            }
        }
        xSemaphoreGive(w.lock);
    }
    w.rep_task = NULL;
    vTaskDelete(NULL);
}

/* ---------- public entry points ------------------------------------------ */
static esp_err_t wifi_promisc_up(void)
{
    /* esp_wifi is already init'd by the ESP-Hosted slave. Put the local radio
     * into station+promiscuous for receive. The host's WiFi is stopped by the
     * app mode manager before we get here. */
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_err_t e = esp_wifi_start();
    if (e != ESP_OK && e != ESP_ERR_WIFI_CONN && e != ESP_ERR_WIFI_NOT_INIT) {
        /* already started is fine */
    }
    wifi_promiscuous_filter_t filt = {
        .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA
    };
    esp_wifi_set_promiscuous_filter(&filt);
    esp_wifi_set_promiscuous_rx_cb(&promisc_cb);
    esp_err_t pe = esp_wifi_set_promiscuous(true);
    if (pe != ESP_OK) return pe;
    esp_wifi_set_channel(w.channel ? w.channel : 1, WIFI_SECOND_CHAN_NONE);
    return ESP_OK;
}

static void common_init(void)
{
    if (!w.lock) w.lock = xSemaphoreCreateMutex();
    memset(w.aps, 0, sizeof(w.aps));
    memset(w.stas, 0, sizeof(w.stas));
    memset(&w.counters, 0, sizeof(w.counters));
    w.channel = 1;
    /* default hop over the 2.4GHz channels */
    w.hop_enabled = true; w.hop_dwell_ms = 300; w.hop_n = 13; w.hop_idx = 0;
    for (int i = 0; i < 13; i++) w.hop_list[i] = i + 1;
    if (!w.run_tasks) {
        w.run_tasks = true;
        xTaskCreate(hop_task,    "recon_hop", 2560, NULL, 4, &w.hop_task);
        xTaskCreate(report_task, "recon_rep", 4096, NULL, 4, &w.rep_task);
    }
}

esp_err_t recon_wifi_enter(void)
{
    common_init();
    w.drone_mode = false;
    w.filter = RECON_SNIFF_ALL;
    w.active = false;  /* host starts it with SNIFF */
    esp_err_t e = wifi_promisc_up();
    w.entered = (e == ESP_OK);
    return e;
}

esp_err_t recon_wifi_drone_enter(void)
{
    common_init();
    w.drone_mode = true;
    w.active = true;   /* always listening in drone mode */
    esp_err_t e = wifi_promisc_up();
    w.entered = (e == ESP_OK);
    return e;
}

static esp_err_t wifi_down(void)
{
    w.active = false; w.drone_mode = false; w.entered = false;
    esp_wifi_set_promiscuous(false);
    return ESP_OK;
}
esp_err_t recon_wifi_exit(void)        { return wifi_down(); }
esp_err_t recon_wifi_drone_exit(void)  { return wifi_down(); }

esp_err_t recon_wifi_set_channel(uint8_t ch)
{
    if (ch < 1 || ch > 14) return ESP_ERR_INVALID_ARG;
    w.hop_enabled = false;
    w.channel = ch;
    return esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
}

esp_err_t recon_wifi_channel_hop(const recon_channel_hop_t *h)
{
    if (!h) return ESP_ERR_INVALID_ARG;
    w.hop_enabled = h->enable;
    w.hop_dwell_ms = h->dwell_ms ? h->dwell_ms : 300;
    if (h->n_channels == 0) {
        w.hop_n = 13; for (int i=0;i<13;i++) w.hop_list[i]=i+1;
    } else {
        w.hop_n = h->n_channels > 14 ? 14 : h->n_channels;
        memcpy(w.hop_list, h->channels, w.hop_n);
    }
    w.hop_idx = 0;
    return ESP_OK;
}

esp_err_t recon_wifi_sniff(bool start, uint8_t filter)
{
    if (start) { w.filter = filter ? filter : RECON_SNIFF_ALL; w.active = true; }
    else       { w.active = false; }
    recon_engine__logf("wifi sniff %s filter=0x%02x", start?"start":"stop", w.filter);
    return ESP_OK;
}

esp_err_t recon_wifi_list_clear(recon_list_kind_t kind)
{
    xSemaphoreTake(w.lock, portMAX_DELAY);
    if (kind == RECON_LIST_APS)  memset(w.aps, 0, sizeof(w.aps));
    if (kind == RECON_LIST_STAS) memset(w.stas, 0, sizeof(w.stas));
    xSemaphoreGive(w.lock);
    return ESP_OK;
}
