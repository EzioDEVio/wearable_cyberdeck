/* PC render harness stub for recon_client + esp_timer.
 * Serves canned data so recon_ui renders a realistic Drone/telemetry frame. */
#include "recon_client.h"
#include <string.h>
#include <stdint.h>

/* ---- esp_timer ---- */
static int64_t g_time_us = 0;
int64_t esp_timer_get_time(void){ return g_time_us; }
void sim_advance_us(int64_t d){ g_time_us += d; }

/* ---- canned drone (matches Concept C telemetry: DJI-Mavic3) ---- */
static rc_drone_t g_drone;
static int g_drone_n = 1;              /* set 0 to preview the empty state */

void sim_set_drone_count(int n){ g_drone_n = n; }

static void build_drone(void)
{
    memset(&g_drone, 0, sizeof(g_drone));
    recon_drone_evt_t *d = &g_drone.drone;
    d->src = 0;                        /* WiFi beacon RID */
    uint8_t mac[6] = {0x15,0x81,0xF5,0xFA,0x2A,0xBC};
    memcpy(d->mac, mac, 6);
    d->rssi = -57;
    d->id_type = 1;
    d->ua_type = 2;                    /* Rotorcraft */
    strcpy(d->uas_id, "1581F5FA2ABCD");
    /* own pos is set in main to 37.4300,-122.0850; place UAV ~0.8km SW */
    d->uav_lat_1e7 = (int32_t)(37.4240 * 1e7);
    d->uav_lon_1e7 = (int32_t)(-122.0890 * 1e7);
    d->uav_alt_m  = 120;
    d->height_m   = 95;
    d->speed_cms  = 1194;              /* ~43 km/h */
    d->heading_deg= 210;
    d->op_lat_1e7 = (int32_t)(37.4200 * 1e7);
    d->op_lon_1e7 = (int32_t)(-122.0800 * 1e7);
    d->have = 1|2|4;
    g_drone.last_ms = g_time_us/1000;
    g_drone.used = true;
}

esp_err_t recon_client_init(const recon_client_config_t *c){ (void)c; build_drone(); return ESP_OK; }
void recon_client_feed(const uint8_t *b, uint32_t l){ (void)b;(void)l; }
void recon_client_inject_ble(const recon_bledev_evt_t *e){ (void)e; }
void recon_client_inject_drone(const recon_drone_evt_t *e){ (void)e; }
void recon_client_set_local_ble(recon_local_fn s, recon_local_fn st){ (void)s;(void)st; }
void recon_client_local_ble(bool on){ (void)on; }

esp_err_t recon_client_get_caps(void){ return ESP_OK; }
esp_err_t recon_client_set_mode(recon_mode_t m){ (void)m; return ESP_OK; }
esp_err_t recon_client_set_channel(uint8_t c){ (void)c; return ESP_OK; }
esp_err_t recon_client_channel_hop(bool e, uint16_t d){ (void)e;(void)d; return ESP_OK; }
esp_err_t recon_client_sniff(bool s, uint8_t f){ (void)s;(void)f; return ESP_OK; }
esp_err_t recon_client_ble_scan(bool s){ (void)s; return ESP_OK; }
esp_err_t recon_client_drone(bool s){ (void)s; return ESP_OK; }
esp_err_t recon_client_list_clear(recon_list_kind_t k){ (void)k; return ESP_OK; }
esp_err_t recon_client_stop(void){ return ESP_OK; }

recon_mode_t recon_client_mode(void){ return RECON_MODE_DRONE_ID; }
bool recon_client_caps(recon_caps_t *o){ if(o) memset(o,0,sizeof(*o)); return true; }
int recon_client_get_aps(rc_ap_t *o, int m){ (void)o;(void)m; return 0; }
int recon_client_get_stas(rc_sta_t *o, int m){ (void)o;(void)m; return 0; }
int recon_client_get_bles(rc_ble_t *o, int m){ (void)o;(void)m; return 0; }
int recon_client_get_drones(rc_drone_t *o, int m){
    if (g_drone_n<=0 || m<=0) return 0;
    build_drone();
    o[0]=g_drone;
    return 1;
}
int recon_client_get_flock(rc_flock_t *o, int m){ (void)o;(void)m; return 0; }
void recon_client_flock_clear(void){}
void recon_client_counters(recon_pkt_evt_t *o){ if(o) memset(o,0,sizeof(*o)); }
void recon_client_last_log(char *o, int s){ if(o&&s) o[0]=0; }
