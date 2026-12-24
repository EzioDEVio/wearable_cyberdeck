/*
 * WiFi through the on-board ESP32-C6 (esp_hosted + esp_wifi_remote).
 * The regular esp_wifi API is forwarded to the C6 over SDIO.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "net.h"
#include "settings.h"
#include "ble_kbd.h"
#include "page_recon.h"

static const char *TAG = "net";
static SemaphoreHandle_t s_lock;
static net_status_t s_st;
static net_ap_t s_aps[NET_MAX_AP];
static int s_ap_count;
static esp_netif_t *s_netif;
static bool s_want_connect;
static int s_retries;
static volatile bool s_synced;
static TimerHandle_t s_retry_timer;

static void retry_cb(TimerHandle_t t)
{
    esp_wifi_connect();
}

static void sntp_cb(struct timeval *tv)
{
    s_synced = true;
}

static void lock(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static void start_sntp(void)
{
    static bool started;
    if (started) {
        return;
    }
    started = true;
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    cfg.sync_cb = sntp_cb;
    esp_netif_sntp_init(&cfg);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_SCAN_DONE: {
            uint16_t num = NET_MAX_AP;
            wifi_ap_record_t *recs = calloc(NET_MAX_AP, sizeof(wifi_ap_record_t));
            if (recs && esp_wifi_scan_get_ap_records(&num, recs) == ESP_OK) {
                lock();
                s_ap_count = 0;
                for (int i = 0; i < num; i++) {
                    if (!recs[i].ssid[0]) {
                        continue;
                    }
                    bool dup = false;
                    for (int k = 0; k < s_ap_count; k++) {
                        if (!strcmp(s_aps[k].ssid, (char *)recs[i].ssid)) {
                            dup = true;
                        }
                    }
                    if (dup) {
                        continue;
                    }
                    net_ap_t *a = &s_aps[s_ap_count++];
                    snprintf(a->ssid, sizeof(a->ssid), "%s", (char *)recs[i].ssid);
                    a->rssi = recs[i].rssi;
                    a->channel = recs[i].primary;
                    a->secure = recs[i].authmode != WIFI_AUTH_OPEN;
                }
                s_st.scanning = false;
                s_st.scan_rev++;
                unlock();
            } else {
                lock();
                s_st.scanning = false;
                unlock();
            }
            free(recs);
            break;
        }
        case WIFI_EVENT_STA_START:
            lock();
            s_st.ready = true;
            unlock();
            if (s_want_connect) {
                esp_wifi_connect();
            }
            break;
        case WIFI_EVENT_STA_CONNECTED:
            s_retries = 0;
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            lock();
            s_st.ip[0] = 0;
            if (s_want_connect && s_retries < 5) {
                s_retries++;
                s_st.state = NET_CONNECTING;
                unlock();
                /* never block the event loop: reconnect from a timer */
                xTimerStart(s_retry_timer, 0);
            } else {
                s_st.state = s_want_connect ? NET_FAILED : NET_IDLE;
                unlock();
            }
            break;
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        lock();
        snprintf(s_st.ip, sizeof(s_st.ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_st.state = NET_CONNECTED;
        unlock();
        ESP_LOGI(TAG, "got ip %s", s_st.ip);
        start_sntp();
    }
}

static void apply_connect(const char *ssid, const char *pass)
{
    wifi_config_t wc = {0};
    snprintf((char *)wc.sta.ssid, sizeof(wc.sta.ssid), "%s", ssid);
    snprintf((char *)wc.sta.password, sizeof(wc.sta.password), "%s", pass);
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    lock();
    snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", ssid);
    s_st.state = NET_CONNECTING;
    unlock();
    s_want_connect = true;
    s_retries = 0;
    esp_wifi_connect();
}

static void net_task(void *arg)
{
    ESP_ERROR_CHECK(esp_netif_init());
    s_netif = esp_netif_create_default_wifi_sta();
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed (%s) - is the C6 slave firmware flashed?", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    /* Bluetooth keyboard shares the C6 link; start it before any WiFi RPC can stall */
    ble_kbd_init();
    /* recon tool rides the same esp_hosted link (custom-data channel) */
    page_recon_link_init();
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    s_want_connect = g_settings.wifi_enabled && g_settings.wifi_ssid[0];
    if (g_settings.wifi_enabled) {
        esp_wifi_start();
        if (s_want_connect) {
            apply_connect(g_settings.wifi_ssid, g_settings.wifi_pass);
        }
    } else {
        lock();
        s_st.state = NET_OFF;
        s_st.ready = true;
        unlock();
    }
    vTaskDelete(NULL);
}

void net_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    s_st.state = NET_IDLE;
    s_retry_timer = xTimerCreate("wifi_retry", pdMS_TO_TICKS(2000), pdFALSE, NULL, retry_cb);
    xTaskCreate(net_task, "net_init", 6144, NULL, 4, NULL);
}

void net_get_status(net_status_t *out)
{
    lock();
    *out = s_st;
    unlock();
    if (out->state == NET_CONNECTED) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            out->rssi = ap.rssi;
        }
    }
    out->time_synced = s_synced;
}

int net_get_scan(net_ap_t *out, int max)
{
    lock();
    int n = s_ap_count < max ? s_ap_count : max;
    memcpy(out, s_aps, n * sizeof(net_ap_t));
    unlock();
    return n;
}

void net_scan(void)
{
    lock();
    bool busy = s_st.scanning || !s_st.ready || s_st.state == NET_OFF;
    if (!busy) {
        s_st.scanning = true;
    }
    unlock();
    if (!busy && esp_wifi_scan_start(NULL, false) != ESP_OK) {
        lock();
        s_st.scanning = false;
        unlock();
    }
}

void net_connect(const char *ssid, const char *pass)
{
    snprintf(g_settings.wifi_ssid, sizeof(g_settings.wifi_ssid), "%s", ssid);
    snprintf(g_settings.wifi_pass, sizeof(g_settings.wifi_pass), "%s", pass);
    settings_save();
    apply_connect(ssid, pass);
}

void net_disconnect(bool forget)
{
    s_want_connect = false;
    esp_wifi_disconnect();
    lock();
    s_st.state = NET_IDLE;
    s_st.ip[0] = 0;
    unlock();
    if (forget) {
        g_settings.wifi_ssid[0] = 0;
        g_settings.wifi_pass[0] = 0;
        settings_save();
    }
}

void net_set_enabled(bool on)
{
    g_settings.wifi_enabled = on;
    settings_save();
    if (on) {
        lock();
        s_st.state = NET_IDLE;
        unlock();
        esp_wifi_start();
        if (g_settings.wifi_ssid[0]) {
            apply_connect(g_settings.wifi_ssid, g_settings.wifi_pass);
        }
    } else {
        s_want_connect = false;
        esp_wifi_disconnect();
        esp_wifi_stop();
        lock();
        s_st.state = NET_OFF;
        s_st.ip[0] = 0;
        unlock();
    }
}
