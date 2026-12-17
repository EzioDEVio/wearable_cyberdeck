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

    ESP_LOGI(TAG, "C6 recon firmware ready (%s, passive/receive-only)",
             RECON_WITH_ESP_HOSTED ? "SDIO/on-board" : "UART/standalone");
    /* engine starts in NORMAL; the P4 host drives mode + commands over the link */
}
