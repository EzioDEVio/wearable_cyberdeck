/*
 * recon_client.c  —  P4 host: command sender, event parser, list store, capture
 * writer. Link-agnostic (SDIO on board, UART on bench).
 */
#include "recon_client.h"
#include "flock_sig.h"
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_log.h"

#define TAG "recon.cli"

/* Map-plotting hook provided (weakly) by the GPS map layer (main/sightings.c).
 * Absent in bench/standalone builds -> the calls below are simply skipped.
 * type: 'D' drone 'W' wifi 'B' ble 'T' tracker 'F' flock 'O' other. */
extern void sightings_add(char type, const char *id, const char *label, int rssi)
    __attribute__((weak));
/* optional: lets the map layer drop its in-RAM sightings on a panic wipe. */
extern void sightings_clear(void) __attribute__((weak));

#define RECON_DIR "/sdcard/recon"   /* sightings.csv + recon logs live here */

static struct {
    recon_client_config_t cfg;
    SemaphoreHandle_t lock;
    uint8_t  seq;
    recon_mode_t mode;
    recon_caps_t caps; bool have_caps;
    recon_pkt_evt_t counters;
    char last_log[160];
    rc_ap_t    aps[RC_AP_MAX];
    rc_sta_t   stas[RC_STA_MAX];
    rc_ble_t   bles[RC_BLE_MAX];
    rc_drone_t drones[RC_DRONE_MAX];
    rc_flock_t flock[RC_FLOCK_MAX];
    rc_tracker_t trk[RC_TRACKER_MAX];
    int64_t      trk_sight_ms[RC_TRACKER_MAX];  /* last sightings_add per slot */
    int64_t      drn_sight_ms[RC_DRONE_MAX];
    int64_t      flk_sight_ms[RC_FLOCK_MAX];
    /* deferred map-sighting queue: filled under the lock, flushed outside it so
     * sightings_add() (which does SD IO) never runs while the lock is held. */
    struct { char type; char id[20]; char label[24]; int rssi; } sq[16];
    int sq_head, sq_tail;
    /* capture file */
    FILE *cap_fp;
    /* frame parser */
    uint8_t acc[RECON_HDR_LEN + RECON_MAX_PAYLOAD + 1];
    uint32_t acc_len;
    /* local BLE driver (P4 NimBLE scanner) */
    recon_local_fn ble_start, ble_stop;
} c;

static int64_t now_ms(void){ return esp_timer_get_time() / 1000; }
static void notify(void){ if (c.cfg.on_update) c.cfg.on_update(); }
static void mac_to_str(const uint8_t m[6], char *o)
{ sprintf(o,"%02X:%02X:%02X:%02X:%02X:%02X",m[0],m[1],m[2],m[3],m[4],m[5]); }

#define SIGHT_Q (int)(sizeof(c.sq)/sizeof(c.sq[0]))

/* enqueue a map sighting; MUST be called while holding c.lock. */
static void push_sight(char type, const char *id, const char *label, int rssi)
{
    int nxt = (c.sq_head + 1) % SIGHT_Q;
    if (nxt == c.sq_tail) return;          /* full -> drop (map is best-effort) */
    c.sq[c.sq_head].type = type;
    c.sq[c.sq_head].rssi = rssi;
    strncpy(c.sq[c.sq_head].id, id?id:"", sizeof(c.sq[0].id)-1);
    c.sq[c.sq_head].id[sizeof(c.sq[0].id)-1]=0;
    strncpy(c.sq[c.sq_head].label, label?label:"", sizeof(c.sq[0].label)-1);
    c.sq[c.sq_head].label[sizeof(c.sq[0].label)-1]=0;
    c.sq_head = nxt;
}

/* drain the sighting queue outside the lock (calls sightings_add). */
static void flush_sights(void)
{
    for (;;) {
        char type, id[20], label[24]; int rssi;
        xSemaphoreTake(c.lock, portMAX_DELAY);
        if (c.sq_tail == c.sq_head) { xSemaphoreGive(c.lock); return; }
        type = c.sq[c.sq_tail].type; rssi = c.sq[c.sq_tail].rssi;
        memcpy(id, c.sq[c.sq_tail].id, sizeof(id));
        memcpy(label, c.sq[c.sq_tail].label, sizeof(label));
        c.sq_tail = (c.sq_tail + 1) % SIGHT_Q;
        xSemaphoreGive(c.lock);
        if (sightings_add) sightings_add(type, id, label, rssi);
    }
}

/* ---- send path ---------------------------------------------------------- */
static esp_err_t send(recon_msg_type_t type, const void *pl, uint16_t len)
{
    if (!c.cfg.link_write) return ESP_ERR_INVALID_STATE;
    uint8_t f[RECON_HDR_LEN + RECON_MAX_PAYLOAD + 1];
    xSemaphoreTake(c.lock, portMAX_DELAY);
    uint8_t seq = ++c.seq;
    xSemaphoreGive(c.lock);
    f[0]=RECON_MAGIC_BYTE; f[1]=RECON_PROTO_VER; f[2]=type; f[3]=seq;
    f[4]=len & 0xFF; f[5]=len>>8;
    if (len && pl) memcpy(&f[6], pl, len);
    f[6+len] = recon_crc8(f, RECON_HDR_LEN + len);
    return c.cfg.link_write(f, RECON_HDR_LEN + len + 1) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t recon_client_get_caps(void){ return send(RECON_MSG_GET_CAPS, NULL, 0); }
esp_err_t recon_client_set_mode(recon_mode_t m){ recon_set_mode_t p={.mode=m}; return send(RECON_MSG_SET_MODE,&p,sizeof(p)); }
esp_err_t recon_client_set_channel(uint8_t ch){ recon_set_channel_t p={.channel=ch}; return send(RECON_MSG_SET_CHANNEL,&p,sizeof(p)); }
esp_err_t recon_client_sniff(bool s,uint8_t f){ recon_sniff_t p={.start=s,.filter=f}; return send(RECON_MSG_SNIFF,&p,sizeof(p)); }
esp_err_t recon_client_ble_scan(bool s){ recon_onoff_t p={.on=s}; return send(RECON_MSG_BLE_SCAN,&p,sizeof(p)); }
esp_err_t recon_client_drone(bool s){ recon_onoff_t p={.on=s}; return send(RECON_MSG_DRONE,&p,sizeof(p)); }
esp_err_t recon_client_list_clear(recon_list_kind_t k){ recon_list_clear_t p={.kind=k}; return send(RECON_MSG_LIST_CLEAR,&p,sizeof(p)); }
esp_err_t recon_client_stop(void){ return send(RECON_MSG_STOP,NULL,0); }

esp_err_t recon_client_channel_hop(bool enable, uint16_t dwell_ms)
{
    recon_channel_hop_t p; memset(&p,0,sizeof(p));
    p.enable = enable; p.dwell_ms = dwell_ms; p.n_channels = 0; /* default 1..13 */
    return send(RECON_MSG_CHANNEL_HOP, &p, sizeof(p));
}

/* ---- Flock detector (passive signature match, additive) ----------------- */
#define FLK_SIGHT_MS 120000
static void plot_flock(int i)
{
    int64_t t = now_ms();
    if (c.flk_sight_ms[i] && t - c.flk_sight_ms[i] < FLK_SIGHT_MS) return;
    c.flk_sight_ms[i] = t;
    char id[18]; mac_to_str(c.flock[i].mac, id);
    push_sight('F', id, c.flock[i].reason[0]?c.flock[i].reason:"Flock", c.flock[i].rssi);
}
static void upsert_flock(const uint8_t mac[6], int8_t rssi, uint8_t band,
                         flock_conf_t conf, const char *reason)
{
    int freei=-1, oldest=0; int64_t oldms=INT64_MAX;
    for (int i=0;i<RC_FLOCK_MAX;i++){
        if (c.flock[i].used && !memcmp(c.flock[i].mac,mac,6)){
            c.flock[i].rssi=rssi; c.flock[i].last_ms=now_ms(); c.flock[i].hits++;
            if ((uint8_t)conf > c.flock[i].conf){ c.flock[i].conf=conf;
                strncpy(c.flock[i].reason,reason,sizeof(c.flock[i].reason)-1); }
            plot_flock(i);
            return;
        }
        if (!c.flock[i].used && freei<0) freei=i;
        if (c.flock[i].used && c.flock[i].last_ms<oldms){ oldms=c.flock[i].last_ms; oldest=i; }
    }
    if (freei<0) freei=oldest;             /* evict the stalest when full */
    memcpy(c.flock[freei].mac,mac,6);
    c.flock[freei].rssi=rssi; c.flock[freei].band=band; c.flock[freei].conf=conf;
    c.flock[freei].hits=1; c.flock[freei].last_ms=now_ms(); c.flock[freei].used=true;
    strncpy(c.flock[freei].reason,reason,sizeof(c.flock[freei].reason)-1);
    c.flock[freei].reason[sizeof(c.flock[freei].reason)-1]=0;
    c.flk_sight_ms[freei]=0; plot_flock(freei);
}

/* ---- Tracker detector (passive AirTag/Tile/SmartTag persistence) -------- */
#define TRK_PERSIST_MS  90000     /* seen this long near you -> "following"   */
#define TRK_MIN_HITS    8         /* and at least this many receptions        */
#define TRK_SIGHT_MS    120000    /* re-plot on the map at most this often     */

const char *recon_tracker_kind_str(uint8_t k)
{
    switch (k){
        case RC_TRACKER_FINDMY:  return "Find My";
        case RC_TRACKER_TILE:    return "Tile";
        case RC_TRACKER_SAMSUNG: return "SmartTag";
        default:                 return "Tracker";
    }
}

/* updates persistence and enqueues a map sighting when due (holds c.lock) */
static void upsert_tracker(const uint8_t addr[6], uint8_t kind, int8_t rssi)
{
    int64_t t = now_ms();
    int i, freei=-1, oldest=0; int64_t oldms=INT64_MAX;
    for (i=0;i<RC_TRACKER_MAX;i++){
        if (c.trk[i].used && !memcmp(c.trk[i].addr,addr,6)) break;
        if (!c.trk[i].used && freei<0) freei=i;
        if (c.trk[i].used && c.trk[i].last_ms<oldms){ oldms=c.trk[i].last_ms; oldest=i; }
    }
    if (i==RC_TRACKER_MAX){                    /* new address */
        i = (freei>=0)?freei:oldest;           /* evict the stalest when full */
        memset(&c.trk[i],0,sizeof(c.trk[i]));
        memcpy(c.trk[i].addr,addr,6);
        c.trk[i].kind=kind; c.trk[i].first_ms=t; c.trk[i].rssi_best=-127;
        c.trk[i].used=true; c.trk_sight_ms[i]=0;
    }
    c.trk[i].rssi = rssi;
    if (rssi && rssi > c.trk[i].rssi_best) c.trk[i].rssi_best = rssi;
    /* upgrade a generic classification to a branded one if we learn it later */
    if (kind && c.trk[i].kind==RC_TRACKER_GENERIC) c.trk[i].kind=kind;
    c.trk[i].hits++;
    c.trk[i].last_ms = t;
    if (!c.trk[i].following &&
        (t - c.trk[i].first_ms) >= TRK_PERSIST_MS && c.trk[i].hits >= TRK_MIN_HITS)
        c.trk[i].following = true;

    if (c.trk[i].following &&
        (c.trk_sight_ms[i]==0 || t - c.trk_sight_ms[i] >= TRK_SIGHT_MS)){
        c.trk_sight_ms[i] = t;
        char ids[18]; mac_to_str(c.trk[i].addr, ids);
        push_sight('T', ids, recon_tracker_kind_str(c.trk[i].kind), c.trk[i].rssi_best);
    }
}

void recon_client_inject_tracker(const uint8_t addr[6], uint8_t kind, int8_t rssi)
{
    if (!addr || !c.lock) return;
    xSemaphoreTake(c.lock, portMAX_DELAY);
    upsert_tracker(addr, kind, rssi);
    xSemaphoreGive(c.lock);
    flush_sights();
    notify();
}

int recon_client_get_trackers(rc_tracker_t *out, int outmax)
{
    int n=0; xSemaphoreTake(c.lock,portMAX_DELAY);
    for(int i=0;i<RC_TRACKER_MAX && n<outmax;i++) if(c.trk[i].used) out[n++]=c.trk[i];
    xSemaphoreGive(c.lock); return n;
}
void recon_client_tracker_clear(void)
{
    xSemaphoreTake(c.lock,portMAX_DELAY);
    memset(c.trk,0,sizeof(c.trk));
    memset(c.trk_sight_ms,0,sizeof(c.trk_sight_ms));
    xSemaphoreGive(c.lock);
}

/* ---- list upserts ------------------------------------------------------- */
static void upsert_ap(const recon_ap_evt_t *e)
{
    int freei=-1;
    for (int i=0;i<RC_AP_MAX;i++){
        if (c.aps[i].used && !memcmp(c.aps[i].ap.bssid,e->bssid,6)){ c.aps[i].ap=*e; c.aps[i].last_ms=now_ms(); goto flockchk; }
        if (!c.aps[i].used && freei<0) freei=i;
    }
    if (freei<0) freei=0; /* overwrite slot 0 if full */
    c.aps[freei].used=true; c.aps[freei].ap=*e; c.aps[freei].last_ms=now_ms();
flockchk:;
    char rsn[28];
    flock_conf_t cf = flock_wifi_match(e->bssid, e->ssid, e->ssid_len, rsn, sizeof(rsn));
    if (cf) upsert_flock(e->bssid, e->rssi, 0, cf, rsn);
}
static void upsert_sta(const recon_sta_evt_t *e)
{
    int freei=-1;
    for (int i=0;i<RC_STA_MAX;i++){
        if (c.stas[i].used && !memcmp(c.stas[i].sta.mac,e->mac,6)){ c.stas[i].sta=*e; c.stas[i].last_ms=now_ms(); goto flockchk; }
        if (!c.stas[i].used && freei<0) freei=i;
    }
    if (freei<0) freei=0;
    c.stas[freei].used=true; c.stas[freei].sta=*e; c.stas[freei].last_ms=now_ms();
flockchk:;
    char rsn[28];
    flock_conf_t cf = flock_wifi_match(e->mac, NULL, 0, rsn, sizeof(rsn));
    if (cf) upsert_flock(e->mac, e->rssi, 0, cf, rsn);
}
static void upsert_ble(const recon_bledev_evt_t *e)
{
    int freei=-1;
    for (int i=0;i<RC_BLE_MAX;i++){
        if (c.bles[i].used && !memcmp(c.bles[i].ble.addr,e->addr,6)){ c.bles[i].ble=*e; c.bles[i].last_ms=now_ms(); goto flockchk; }
        if (!c.bles[i].used && freei<0) freei=i;
    }
    if (freei<0) freei=0;
    c.bles[freei].used=true; c.bles[freei].ble=*e; c.bles[freei].last_ms=now_ms();
flockchk:;
    char rsn[28];
    flock_conf_t cf = flock_ble_match(e->addr, e->name, e->name_len, 0, rsn, sizeof(rsn));
    if (cf) upsert_flock(e->addr, e->rssi, 1, cf, rsn);
}
#define DRN_SIGHT_MS 30000      /* drones move fast: re-plot up to every 30 s */
static void plot_drone(int i)
{
    int64_t t = now_ms();
    if (c.drn_sight_ms[i] && t - c.drn_sight_ms[i] < DRN_SIGHT_MS) return;
    c.drn_sight_ms[i] = t;
    char id[18]; mac_to_str(c.drones[i].drone.mac, id);
    const char *lbl = c.drones[i].drone.uas_id[0] ? c.drones[i].drone.uas_id : "drone";
    push_sight('D', id, lbl, c.drones[i].drone.rssi);
}
static void upsert_drone(const recon_drone_evt_t *e)
{
    int freei=-1;
    for (int i=0;i<RC_DRONE_MAX;i++){
        if (c.drones[i].used && !memcmp(c.drones[i].drone.mac,e->mac,6)){ c.drones[i].drone=*e; c.drones[i].last_ms=now_ms(); plot_drone(i); return; }
        if (!c.drones[i].used && freei<0) freei=i;
    }
    if (freei<0) freei=0;
    c.drones[freei].used=true; c.drones[freei].drone=*e; c.drones[freei].last_ms=now_ms();
    c.drn_sight_ms[freei]=0; plot_drone(freei);
}

/* ---- capture writer (pcap-ish raw dump) --------------------------------- */
static void capture_write(const recon_capture_evt_t *cap, const uint8_t *raw, uint16_t raw_len)
{
    if (!c.cfg.capture_dir) return;
    if (!c.cap_fp) {
        char path[96];
        snprintf(path, sizeof(path), "%s/eapol_%lld.bin", c.cfg.capture_dir, (long long)now_ms());
        c.cap_fp = fopen(path, "ab");
        if (!c.cap_fp) { ESP_LOGW(TAG, "cannot open capture %s", path); c.cfg.capture_dir = NULL; return; }
        ESP_LOGI(TAG, "capture -> %s", path);
    }
    /* simple length-prefixed record: [u16 len][raw frame] (easy to post-process
     * into pcap/22000 on a PC). */
    uint8_t hdr[2] = { (uint8_t)(raw_len & 0xFF), (uint8_t)(raw_len >> 8) };
    fwrite(hdr, 1, 2, c.cap_fp);
    fwrite(raw, 1, raw_len, c.cap_fp);
    fflush(c.cap_fp);
    (void)cap;
}

/* ---- inbound dispatch --------------------------------------------------- */
static void handle(recon_msg_type_t type, uint8_t seq, const uint8_t *pl, uint16_t len)
{
    (void)seq;
    xSemaphoreTake(c.lock, portMAX_DELAY);
    switch (type) {
        case RECON_MSG_CAPS:
            if (len >= sizeof(recon_caps_t)) { memcpy(&c.caps, pl, sizeof(c.caps)); c.have_caps=true; }
            break;
        case RECON_MSG_MODE:
            if (len >= sizeof(recon_mode_evt_t)) c.mode = (recon_mode_t)((const recon_mode_evt_t*)pl)->mode;
            break;
        case RECON_MSG_AP:    if (len>=sizeof(recon_ap_evt_t))    upsert_ap((const recon_ap_evt_t*)pl); break;
        case RECON_MSG_STA:   if (len>=sizeof(recon_sta_evt_t))   upsert_sta((const recon_sta_evt_t*)pl); break;
        case RECON_MSG_BLEDEV:if (len>=sizeof(recon_bledev_evt_t))upsert_ble((const recon_bledev_evt_t*)pl); break;
        case RECON_MSG_DRONE_EVT: if (len>=sizeof(recon_drone_evt_t)) upsert_drone((const recon_drone_evt_t*)pl); break;
        case RECON_MSG_PKT:   if (len>=sizeof(recon_pkt_evt_t))   memcpy(&c.counters, pl, sizeof(c.counters)); break;
        case RECON_MSG_CAPTURE:
            if (len >= sizeof(recon_capture_evt_t)) {
                const recon_capture_evt_t *cap = (const recon_capture_evt_t*)pl;
                uint16_t raw = cap->raw_len;
                if (sizeof(*cap) + raw <= len) capture_write(cap, pl + sizeof(*cap), raw);
            }
            break;
        case RECON_MSG_LOG: {
            uint16_t n = len < sizeof(c.last_log)-1 ? len : sizeof(c.last_log)-1;
            memcpy(c.last_log, pl, n); c.last_log[n]=0;
            break;
        }
        default: break;
    }
    xSemaphoreGive(c.lock);
    flush_sights();
    notify();
}

void recon_client_feed(const uint8_t *bytes, uint32_t len)
{
    for (uint32_t i=0;i<len;i++){
        uint8_t ch=bytes[i];
        if (c.acc_len==0 && ch!=RECON_MAGIC_BYTE) continue;
        if (c.acc_len<sizeof(c.acc)) c.acc[c.acc_len++]=ch;
        if (c.acc_len>=RECON_HDR_LEN){
            uint16_t plen=c.acc[4]|(c.acc[5]<<8);
            if (plen>RECON_MAX_PAYLOAD){ c.acc_len=0; continue; }
            uint32_t need=RECON_HDR_LEN+plen+1;
            if (c.acc_len==need){
                if (c.acc[1]==RECON_PROTO_VER && recon_crc8(c.acc,RECON_HDR_LEN+plen)==c.acc[need-1])
                    handle((recon_msg_type_t)c.acc[2], c.acc[3], &c.acc[6], plen);
                c.acc_len=0;
            }
        }
    }
}

/* ---- local event injection (P4-side BLE recon) -------------------------- */
void recon_client_inject_ble(const recon_bledev_evt_t *e)
{
    if (!e || !c.lock) return;
    xSemaphoreTake(c.lock, portMAX_DELAY);
    upsert_ble(e);
    xSemaphoreGive(c.lock);
    flush_sights();
    notify();
}
void recon_client_inject_drone(const recon_drone_evt_t *e)
{
    if (!e || !c.lock) return;
    xSemaphoreTake(c.lock, portMAX_DELAY);
    upsert_drone(e);
    xSemaphoreGive(c.lock);
    flush_sights();
    notify();
}

void recon_client_set_local_ble(recon_local_fn start, recon_local_fn stop)
{
    c.ble_start = start; c.ble_stop = stop;
}
void recon_client_local_ble(bool on)
{
    if (on) { if (c.ble_start) c.ble_start(); }
    else    { if (c.ble_stop)  c.ble_stop();  }
}

/* ---- snapshot accessors ------------------------------------------------- */
recon_mode_t recon_client_mode(void){ return c.mode; }
bool recon_client_caps(recon_caps_t *o){ if(o&&c.have_caps){*o=c.caps;return true;} return false; }
void recon_client_counters(recon_pkt_evt_t *o){ if(o){ xSemaphoreTake(c.lock,portMAX_DELAY); *o=c.counters; xSemaphoreGive(c.lock);} }
void recon_client_last_log(char *o,int sz){ if(o&&sz){ xSemaphoreTake(c.lock,portMAX_DELAY); strncpy(o,c.last_log,sz-1); o[sz-1]=0; xSemaphoreGive(c.lock);} }

#define COPY_LIST(arr,max,field,out) do{ int n=0; xSemaphoreTake(c.lock,portMAX_DELAY); \
    for(int i=0;i<max && n<outmax;i++) if(arr[i].used) out[n++]=arr[i]; \
    xSemaphoreGive(c.lock); return n; }while(0)

int recon_client_get_aps(rc_ap_t *out,int outmax){ COPY_LIST(c.aps,RC_AP_MAX,ap,out); }
int recon_client_get_stas(rc_sta_t *out,int outmax){ COPY_LIST(c.stas,RC_STA_MAX,sta,out); }
int recon_client_get_bles(rc_ble_t *out,int outmax){ COPY_LIST(c.bles,RC_BLE_MAX,ble,out); }
int recon_client_get_drones(rc_drone_t *out,int outmax){ COPY_LIST(c.drones,RC_DRONE_MAX,drone,out); }

int recon_client_get_flock(rc_flock_t *out,int outmax)
{
    int n=0; xSemaphoreTake(c.lock,portMAX_DELAY);
    for(int i=0;i<RC_FLOCK_MAX && n<outmax;i++) if(c.flock[i].used) out[n++]=c.flock[i];
    xSemaphoreGive(c.lock); return n;
}
void recon_client_flock_clear(void)
{
    xSemaphoreTake(c.lock,portMAX_DELAY);
    memset(c.flock,0,sizeof(c.flock));
    xSemaphoreGive(c.lock);
}

/* ---- panic wipe --------------------------------------------------------- */
static int wipe_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0; struct dirent *e; char path[256];
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0]=='.' &&
            (e->d_name[1]==0 || (e->d_name[1]=='.' && e->d_name[2]==0))) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        if (remove(path) == 0) n++;
        else ESP_LOGW(TAG, "wipe: cannot remove %s (errno %d)", path, errno);
    }
    closedir(d);
    return n;
}

int recon_client_panic_wipe(void)
{
    /* close the open capture file so it can be removed */
    if (c.cap_fp) { fclose(c.cap_fp); c.cap_fp = NULL; }

    int n = 0;
    if (c.cfg.capture_dir) n += wipe_dir(c.cfg.capture_dir);
    n += wipe_dir(RECON_DIR);                 /* sightings.csv + recon logs */

    /* clear everything on screen too */
    xSemaphoreTake(c.lock, portMAX_DELAY);
    memset(c.aps,0,sizeof(c.aps));   memset(c.stas,0,sizeof(c.stas));
    memset(c.bles,0,sizeof(c.bles)); memset(c.drones,0,sizeof(c.drones));
    memset(c.flock,0,sizeof(c.flock));
    memset(c.trk,0,sizeof(c.trk));   memset(c.trk_sight_ms,0,sizeof(c.trk_sight_ms));
    memset(c.drn_sight_ms,0,sizeof(c.drn_sight_ms));
    memset(c.flk_sight_ms,0,sizeof(c.flk_sight_ms));
    memset(&c.counters,0,sizeof(c.counters));
    c.last_log[0]=0; c.sq_head=c.sq_tail=0;
    xSemaphoreGive(c.lock);

    if (sightings_clear) sightings_clear();   /* drop the map's in-RAM pins */
    notify();
    ESP_LOGW(TAG, "PANIC WIPE: removed %d file(s); recon lists cleared", n);
    return n;
}

esp_err_t recon_client_init(const recon_client_config_t *cfg)
{
    memset(&c,0,sizeof(c));
    if (cfg) c.cfg=*cfg;
    if (!c.cfg.capture_dir) c.cfg.capture_dir = "/captures";
    if (c.cfg.capture_dir) {
        /* ensure the capture dir exists, else the first fopen() fails and
         * captures turn off for the session. Ignore "already exists". */
        if (mkdir(c.cfg.capture_dir, 0777) != 0 && errno != EEXIST)
            ESP_LOGW(TAG, "mkdir %s failed (errno %d); captures may be off",
                     c.cfg.capture_dir, errno);
    }
    c.lock=xSemaphoreCreateMutex();
    if (!c.lock) return ESP_ERR_NO_MEM;
    c.mode=RECON_MODE_NORMAL;
    ESP_LOGI(TAG,"recon client init (captures -> %s)", c.cfg.capture_dir?c.cfg.capture_dir:"(off)");
    return ESP_OK;
}
