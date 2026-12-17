/*
 * recon_coproc_main.c  —  app_main for the ON-BOARD C6 build.
 *
 * This replaces the esp-hosted slave's built-in app_main (built only when
 * CONFIG_ESP_HOSTED_COPROCESSOR_APP_MAIN=n). It mirrors the slave's own startup
 * — NVS + default event loop + esp_hosted_coprocessor_init() — so normal
 * WiFi/BT bridging to the P4 keeps working, then layers the passive recon engine
 * on top and exposes it over the esp-hosted custom-data channel.
 *
 * Passive / receive-only. WiFi recon (sniff + WiFi Remote-ID) runs here on the
 * C6; BLE recon runs on the P4 host (the C6's Bluetooth is the hosted keyboard's
 * HCI controller), so this build is compiled with RECON_NO_BLE.
 *
 * Owner's personal device; authorized testing only.
 */
#include "recon_engine.h"
#include "recon_transport.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_err.h"
#include "esp_log.h"

/* From the esp-hosted slave sources compiled into this image
 * (slave/main/esp_hosted_coprocessor.h). Declared here to avoid coupling this
 * component to the slave project's main/ include path. */
extern esp_err_t esp_hosted_coprocessor_init(void);

static const char *TAG = "recon.coproc";

/* Drone alerts are emitted as RECON_MSG_LOG events to the P4, which relays them
 * to the Meshtastic/LoRa link; nothing LoRa-specific lives on the C6. */
static void lora_alert(const char *text)
{
    ESP_LOGW(TAG, "drone-alert: %s", text);
}

void app_main(void)
{
    /* 1) NVS — same erase/retry the stock slave app_main does */
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        r = nvs_flash_init();
    }
    ESP_ERROR_CHECK(r);

    /* 2) default event loop (esp_hosted + esp_wifi need it). Tolerate an
     * already-created loop. */
    esp_err_t el = esp_event_loop_create_default();
    if (el != ESP_OK && el != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(el);

    /* 3) bring up the esp-hosted coprocessor: WiFi + BT bridging to the P4 over
     * SDIO (NORMAL mode). This owns esp_wifi; recon borrows it during a recon
     * mode and hands it back (see recon_engine mode manager). */
    ESP_ERROR_CHECK(esp_hosted_coprocessor_init());

    /* 4) passive recon engine + the custom-data transport to the P4 host */
    recon_engine_config_t ecfg = {
        .event_cb         = recon_transport_on_engine_event,
        .lora_alert_cb    = lora_alert,
        .drone_lora_alert = true,
        .ap_report_ms     = 1000,
        .pkt_report_ms    = 500,
    };
    ESP_ERROR_CHECK(recon_engine_init(&ecfg));

    recon_transport_config_t tcfg = { .backend = RECON_TP_SDIO };
    ESP_ERROR_CHECK(recon_transport_init(&tcfg));
    recon_transport_sdio_attach();   /* registers the custom-data cmd/evt channel */

    ESP_LOGI(TAG, "C6 on-board recon ready — passive; WiFi recon here, BLE recon on P4; "
                  "NORMAL mode bridges WiFi/BT to the host");
}
