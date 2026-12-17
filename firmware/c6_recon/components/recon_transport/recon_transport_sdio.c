/*
 * recon_transport_sdio.c  —  SDIO backend over the ESP-Hosted "custom data"
 * channel (esp_hosted 2.11.x).
 *
 * On the on-board build (RECON_WITH_ESP_HOSTED=1) the C6 runs the esp-hosted
 * slave, and recon rides its supported custom-data channel instead of a private
 * SDIO interface: the P4 host sends commands as custom msg-id RECON_MSGID_CMD,
 * and we send events back as RECON_MSGID_EVT. No changes to the esp-hosted
 * transport are needed — this is the documented 2.11.x extension point:
 *   esp_hosted_send_custom_data(msg_id, data, len)
 *   esp_hosted_register_custom_callback(msg_id, cb)
 * The host side mirrors it with the byte-identical esp_hosted_* API.
 *
 * The inbound callback runs in the esp-hosted RPC RX thread and MUST stay fast,
 * so it only copies bytes into a stream buffer; a dedicated task drains it into
 * the (link-agnostic) frame parser recon_transport_feed().
 *
 * In the standalone bench build these symbols fall back to a weak stub and the
 * UART backend is used instead.
 */
#include "recon_transport.h"
#include "esp_log.h"

#define TAG "recon.sdio"

#if defined(RECON_WITH_ESP_HOSTED) && RECON_WITH_ESP_HOSTED

#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"

/* Custom message IDs shared with the P4 host (see firmware/p4_recon_component).
 * Any uint32 except 0xFFFFFFFF; keep these in sync on both ends. */
#define RECON_MSGID_CMD  0x5245434Du   /* 'RECM'  P4 host -> C6 : commands      */
#define RECON_MSGID_EVT  0x52454556u   /* 'REEV'  C6 -> P4 host : events/stream  */

/* esp-hosted 2.11.x custom-data API (declared here to avoid coupling this
 * component to the slave project's main/ include path; resolved at link time
 * from the esp-hosted slave sources compiled into the same image). */
extern esp_err_t esp_hosted_send_custom_data(uint32_t msg_id,
                                             const uint8_t *data, size_t data_len);
extern esp_err_t esp_hosted_register_custom_callback(
        uint32_t msg_id,
        void (*callback)(uint32_t msg_id, const uint8_t *data, size_t data_len));

#define RECON_RX_STREAM_BYTES 2048

static StreamBufferHandle_t s_rx;

/* TX: push a framed recon message to the P4 as custom data. Returns 0 on OK. */
static int recon_sdio_tx(const uint8_t *buf, uint32_t len)
{
    return (esp_hosted_send_custom_data(RECON_MSGID_EVT, buf, (size_t)len) == ESP_OK)
           ? 0 : -1;
}

/* Inbound custom-data callback — RUNS IN THE RPC RX THREAD, keep it minimal. */
static void recon_on_custom_data(uint32_t msg_id, const uint8_t *data, size_t len)
{
    if (msg_id != RECON_MSGID_CMD || !data || !len || !s_rx) return;
    /* Non-blocking copy; if the parser is briefly behind we drop (the host
     * retries commands — recon is best-effort and receive-only). */
    xStreamBufferSend(s_rx, data, len, 0);
}

static void recon_rx_task(void *arg)
{
    uint8_t buf[256];
    for (;;) {
        size_t n = xStreamBufferReceive(s_rx, buf, sizeof(buf), portMAX_DELAY);
        if (n) recon_transport_feed(buf, (uint32_t)n);
    }
}

/* Call from app_main for the on-board build, AFTER esp_hosted_coprocessor_init()
 * so the custom-data channel is up. */
void recon_transport_sdio_attach(void)
{
    if (!s_rx) {
        s_rx = xStreamBufferCreate(RECON_RX_STREAM_BYTES, 1);
        if (!s_rx) { ESP_LOGE(TAG, "rx stream alloc failed"); return; }
        xTaskCreate(recon_rx_task, "recon_rx", 4096, NULL, 6, NULL);
    }
    recon_transport_set_sdio_writer(recon_sdio_tx);
    esp_err_t e = esp_hosted_register_custom_callback(RECON_MSGID_CMD, recon_on_custom_data);
    ESP_LOGI(TAG, "recon custom-data channel attached (cmd=0x%08X evt=0x%08X): %s",
             (unsigned)RECON_MSGID_CMD, (unsigned)RECON_MSGID_EVT, esp_err_to_name(e));
}

#else  /* standalone bench build: no esp-hosted, SDIO backend is a stub */

__attribute__((weak)) int recon_sdio_tx(const uint8_t *buf, uint32_t len)
{
    (void)buf; (void)len;
    ESP_LOGW(TAG, "recon_sdio_tx: not an esp-hosted build");
    return -1;
}

void recon_transport_sdio_attach(void)
{
    recon_transport_set_sdio_writer(recon_sdio_tx);
    ESP_LOGW(TAG, "SDIO attach called in standalone build (no esp-hosted)");
}

#endif
