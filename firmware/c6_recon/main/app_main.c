/*
 * app_main.c  —  C6 recon firmware entry point.
 *
 * Two build shapes, selected by RECON_WITH_ESP_HOSTED:
 *
 *  0 (default) STANDALONE TEST BUILD — no ESP-Hosted. Boots the recon engine and
 *    the UART transport so you can flash this to the C6 (over its UART0 header
 *    pins) and drive/verify sniff + BLE + drone over serial from the P4 host tool
 *    BEFORE touching the on-board SDIO integration. Normal hosted WiFi is not
 *    present in this build (that's expected — it's the bench harness).
 *
 *  1 ON-BOARD BUILD — add the esp-hosted-mcu slave sources, keep NORMAL-mode WiFi
 *    working, and carry recon over the private SDIO channel. See
 *    recon_transport_sdio.c for the integration hook and firmware/README.md.
 *
 * RECEIVE/DECODE ONLY — this firmware never transmits recon frames.
 */
#include "recon_engine.h"
#include "recon_transport.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef RECON_WITH_ESP_HOSTED
#define RECON_WITH_ESP_HOSTED 0
#endif

/* C6 UART0 is on the board's JP1 header (pins 20/22). Default pins = console.
 * For the standalone bench build we use UART1 on two free C6 GPIOs so logging
 * stays on UART0. Adjust to whatever you wire on your dev board. */
#ifndef RECON_UART_NUM
#define RECON_UART_NUM   1
#endif
#ifndef RECON_UART_TX
#define RECON_UART_TX    5
#endif
#ifndef RECON_UART_RX
#define RECON_UART_RX    4
#endif

static const char *TAG = "recon.app";

/* ---- anti-brick OTA rollback ------------------------------------------------
 * When this image is first booted via ESP-Hosted slave OTA it is in state
 * PENDING_VERIFY. We only mark it valid once the P4 has actually talked to us
 * over the link (recon_on_link_confirmed, below). If that never happens within
 * ROLLBACK_TIMEOUT_S, we reboot; because the image was never marked valid, the
 * bootloader rolls back to the previous (stock ESP-Hosted) slot automatically.
 * So a flashed-but-unreachable image self-heals back to stock with no adapter. */
#define ROLLBACK_TIMEOUT_S  40
static volatile bool s_link_ok = false;

/* implements the weak hook in recon_transport.c */
void recon_on_link_confirmed(void)
{
    if (s_link_ok) return;
    s_link_ok = true;
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK &&
        st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGW(TAG, "P4 link confirmed -> OTA image marked VALID (rollback cancelled)");
    }
}

static void rollback_watchdog(void *arg)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (!run || esp_ota_get_state_partition(run, &st) != ESP_OK ||
        st != ESP_OTA_IMG_PENDING_VERIFY) {
        vTaskDelete(NULL);   /* not a fresh OTA image; nothing to guard */
        return;
    }
    ESP_LOGW(TAG, "fresh OTA image: waiting %ds for P4 link or we roll back", ROLLBACK_TIMEOUT_S);
    for (int i = 0; i < ROLLBACK_TIMEOUT_S * 10; i++) {
        if (s_link_ok) { vTaskDelete(NULL); return; }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_LOGE(TAG, "no P4 link after OTA -> rebooting to roll back to stock");
    esp_restart();   /* image never validated -> bootloader reverts to prev slot */
}

/* forwarded to the P4's Meshtastic/LoRa link in the on-board build (optional). */
static void lora_alert(const char *text)
{
    /* In the on-board build this would send `text` over the recon channel as a
     * LOG/alert the P4 relays to LoRa. For standalone it just logs. */
    ESP_LOGW(TAG, "LoRa-alert: %s", text);
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_init());

#if RECON_WITH_ESP_HOSTED
    /* --- on-board build: bring up the esp-hosted slave first ---
     * extern esp_err_t esp_hosted_slave_start(void);   // from the slave sources
     * ESP_ERROR_CHECK(esp_hosted_slave_start());
     * (left to the integration step; see README) */
#endif

    recon_engine_config_t ecfg = {
        .event_cb = recon_transport_on_engine_event,
        .lora_alert_cb = lora_alert,
        .drone_lora_alert = true,
        .ap_report_ms = 1000,
        .pkt_report_ms = 500,
    };
    ESP_ERROR_CHECK(recon_engine_init(&ecfg));

    recon_transport_config_t tcfg = {
#if RECON_WITH_ESP_HOSTED
        .backend = RECON_TP_SDIO,
#else
        .backend = RECON_TP_UART,
        .uart_num = RECON_UART_NUM,
        .uart_tx_gpio = RECON_UART_TX,
        .uart_rx_gpio = RECON_UART_RX,
        .uart_baud = 921600,
#endif
    };
    ESP_ERROR_CHECK(recon_transport_init(&tcfg));

#if RECON_WITH_ESP_HOSTED
    void recon_transport_sdio_attach(void);
    recon_transport_sdio_attach();
#endif

    /* anti-brick: if we were just OTA'd in, roll back unless the P4 reaches us */
    xTaskCreate(rollback_watchdog, "recon_rollback", 3072, NULL, 5, NULL);

    ESP_LOGI(TAG, "C6 recon firmware ready (%s, passive/receive-only)",
             RECON_WITH_ESP_HOSTED ? "SDIO/on-board" : "UART/standalone");
    /* engine starts in NORMAL; the P4 host drives mode + commands over the link */
}
