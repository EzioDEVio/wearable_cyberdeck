/*
 * recon_engine.c  —  mode manager + event plumbing (passive / receive-only).
 */
#include "recon_engine.h"
#include "recon_internal.h"
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"

#define RECON_FW_MAJOR 0
#define RECON_FW_MINOR 1
#define RECON_FW_PATCH 0

static const char *TAG = "recon";

static struct {
    bool                  inited;
    recon_mode_t          mode;
    recon_engine_config_t cfg;
    SemaphoreHandle_t     lock;
} s;

void recon_engine__emit(recon_msg_type_t type, const void *data, uint16_t len)
{
    if (s.cfg.event_cb) s.cfg.event_cb(type, data, len);
}

void recon_engine__lora_alert(const char *text)
{
    if (s.cfg.lora_alert_cb && text) s.cfg.lora_alert_cb(text);
}

bool recon_engine__drone_lora_enabled(void)
{
    return s.cfg.drone_lora_alert && s.cfg.lora_alert_cb;
}

void recon_engine__logf(const char *fmt, ...)
{
    char buf[160];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(buf)) n = sizeof(buf);
    ESP_LOGI(TAG, "%.*s", n, buf);
    recon_engine__emit(RECON_MSG_LOG, buf, (uint16_t)n);
}

esp_err_t recon_engine_init(const recon_engine_config_t *cfg)
{
    if (s.inited) return ESP_OK;
    memset(&s, 0, sizeof(s));
    if (cfg) s.cfg = *cfg;
    if (s.cfg.ap_report_ms == 0)  s.cfg.ap_report_ms = 1000;
    if (s.cfg.pkt_report_ms == 0) s.cfg.pkt_report_ms = 500;
    s.lock = xSemaphoreCreateMutex();
    if (!s.lock) return ESP_ERR_NO_MEM;
    s.mode = RECON_MODE_NORMAL;
    s.inited = true;
    ESP_LOGI(TAG, "recon engine init (fw %d.%d.%d, passive)",
             RECON_FW_MAJOR, RECON_FW_MINOR, RECON_FW_PATCH);
    return ESP_OK;
}

void recon_engine_get_caps(recon_caps_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->proto_ver = RECON_PROTO_VER;
    out->features  = RECON_CAP_WIFI_SNIFF | RECON_CAP_EAPOL | RECON_CAP_DRONE_ID;
#if !defined(RECON_NO_BLE)
    /* On the on-board C6 build BLE belongs to the hosted keyboard controller, so
     * BLE scanning (and BLE Remote-ID) run on the P4 host, not here. Only the
     * standalone bench build advertises BLE_SCAN. */
    out->features |= RECON_CAP_BLE_SCAN;
#endif
    out->fw_major = RECON_FW_MAJOR;
    out->fw_minor = RECON_FW_MINOR;
    out->fw_patch = RECON_FW_PATCH;
#if defined(RECON_NO_BLE)
    strncpy(out->base, "esp-hosted 2.11.7", sizeof(out->base) - 1);
#else
    strncpy(out->base, "standalone bench", sizeof(out->base) - 1);
#endif
}

static void emit_mode_evt(void)
{
    recon_mode_evt_t e = {
        .mode = (uint8_t)s.mode,
        .wifi_suspended = (s.mode != RECON_MODE_NORMAL) ? 1 : 0,
    };
    recon_engine__emit(RECON_MSG_MODE, &e, sizeof(e));
}

recon_mode_t recon_engine_get_mode(void) { return s.mode; }

static void exit_current_locked(void)
{
    switch (s.mode) {
        case RECON_MODE_WIFI_SNIFF: recon_wifi_exit(); break;
#if !defined(RECON_NO_BLE)
        case RECON_MODE_BLE_SCAN:   recon_ble_exit();  break;
#endif
        case RECON_MODE_DRONE_ID:
            recon_wifi_drone_exit();
#if !defined(RECON_NO_BLE)
            recon_ble_exit();
#endif
            recon_drone_reset();
            break;
        default: break;
    }
}

esp_err_t recon_engine_set_mode(recon_mode_t mode)
{
    if (!s.inited) return ESP_ERR_INVALID_STATE;
    if (mode > RECON_MODE_DRONE_ID) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s.lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (mode == s.mode) { xSemaphoreGive(s.lock); emit_mode_evt(); return ESP_OK; }

    exit_current_locked();

    switch (mode) {
        case RECON_MODE_NORMAL:
            err = ESP_OK;
            break;
        case RECON_MODE_WIFI_SNIFF:
            err = recon_wifi_enter();
            break;
        case RECON_MODE_BLE_SCAN:
#if !defined(RECON_NO_BLE)
            err = recon_ble_enter();
#else
            /* BLE scanning lives on the P4 host in the on-board build */
            err = ESP_ERR_NOT_SUPPORTED;
#endif
            break;
        case RECON_MODE_DRONE_ID:
            /* drone radar: WiFi Remote-ID here on the C6; BLE Remote-ID is
             * decoded on the P4 host (on-board build). The bench build also
             * listens on BLE locally. */
            recon_drone_reset();
            err = recon_wifi_drone_enter();
#if !defined(RECON_NO_BLE)
            if (err == ESP_OK) err = recon_ble_enter();
#endif
            break;
    }
    if (err == ESP_OK) s.mode = mode;
    else exit_current_locked();  /* roll back partial bring-up */
    xSemaphoreGive(s.lock);

    if (err == ESP_OK) {
        recon_engine__logf("mode -> %d", (int)mode);
        emit_mode_evt();
    } else {
        recon_engine__logf("mode %d enter failed: %s", (int)mode, esp_err_to_name(err));
    }
    return err;
}

/* ---- command fan-out (guarded by current mode) -------------------------- */
#define REQUIRE_MODE(m) do { if (s.mode != (m)) return ESP_ERR_INVALID_STATE; } while (0)

esp_err_t recon_engine_set_channel(uint8_t ch)
{ REQUIRE_MODE(RECON_MODE_WIFI_SNIFF); return recon_wifi_set_channel(ch); }

esp_err_t recon_engine_channel_hop(const recon_channel_hop_t *h)
{ REQUIRE_MODE(RECON_MODE_WIFI_SNIFF); return recon_wifi_channel_hop(h); }

esp_err_t recon_engine_sniff(bool start, uint8_t filter)
{ REQUIRE_MODE(RECON_MODE_WIFI_SNIFF); return recon_wifi_sniff(start, filter); }

esp_err_t recon_engine_ble_scan(bool start)
{
    REQUIRE_MODE(RECON_MODE_BLE_SCAN);
#if !defined(RECON_NO_BLE)
    return recon_ble_scan(start, false);
#else
    (void)start; return ESP_ERR_NOT_SUPPORTED;   /* BLE scan runs on the P4 host */
#endif
}

esp_err_t recon_engine_drone(bool start)
{
    REQUIRE_MODE(RECON_MODE_DRONE_ID);
    /* The WiFi Remote-ID side is already hopping+decoding from
     * recon_wifi_drone_enter(). In the bench build BLE adv scanning also feeds
     * the decoder; in the on-board build BLE Remote-ID is handled on the P4. */
#if !defined(RECON_NO_BLE)
    return recon_ble_scan(start, true);
#else
    (void)start; return ESP_OK;
#endif
}

esp_err_t recon_engine_list_clear(recon_list_kind_t k)
{
    switch (k) {
        case RECON_LIST_DRONE: recon_drone_list_clear(); return ESP_OK;
        case RECON_LIST_APS:
        case RECON_LIST_STAS:
            if (s.mode == RECON_MODE_WIFI_SNIFF) return recon_wifi_list_clear(k);
            return ESP_ERR_INVALID_STATE;
        default: return ESP_ERR_INVALID_ARG;
    }
}

esp_err_t recon_engine_stop(void)
{
    switch (s.mode) {
        case RECON_MODE_WIFI_SNIFF:
            return recon_wifi_sniff(false, 0);
#if !defined(RECON_NO_BLE)
        case RECON_MODE_BLE_SCAN:
            return recon_ble_scan(false, false);
        case RECON_MODE_DRONE_ID:
            recon_ble_scan(false, true);
            return ESP_OK;
#else
        case RECON_MODE_DRONE_ID:
            return ESP_OK;   /* WiFi side stopped via mode change; BLE is on P4 */
#endif
        default:
            return ESP_OK;
    }
}
