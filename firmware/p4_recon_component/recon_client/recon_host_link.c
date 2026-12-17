/*
 * recon_host_link.c  —  P4 host transport over the ESP-Hosted custom-data
 * channel (esp_hosted 2.11.x). Mirror of the C6's recon_transport_sdio.c.
 *
 * When the P4 app is built with esp_hosted present (the deck always is),
 * RECON_HOST_ESP_HOSTED is defined by CMakeLists and the real API is used.
 * Otherwise this falls back to a stub so the component still links in a
 * host-less unit build.
 */
#include "recon_host_link.h"
#include "esp_log.h"

#define TAG "recon.hostlink"

/* Custom message IDs — MUST match the C6 side (recon_transport_sdio.c).
 * Any uint32 except 0xFFFFFFFF; both ends must agree. */
#define RECON_MSGID_CMD  0x5245434Du   /* 'RECM'  P4 host -> C6 : commands      */
#define RECON_MSGID_EVT  0x52454556u   /* 'REEV'  C6 -> P4 host : events/stream  */

#if defined(RECON_HOST_ESP_HOSTED) && RECON_HOST_ESP_HOSTED

#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"

/* esp-hosted 2.11.x custom-data API. Declared here (byte-identical to the
 * slave's esp_hosted_misc.h) so this component does not need the esp_hosted
 * example's private include path; resolved at link time from the esp_hosted
 * host component already pulled in by the deck. */
extern esp_err_t esp_hosted_send_custom_data(uint32_t msg_id,
                                             const uint8_t *data, size_t data_len);
extern esp_err_t esp_hosted_register_custom_callback(
        uint32_t msg_id,
        void (*callback)(uint32_t msg_id, const uint8_t *data, size_t data_len));

#define RECON_RX_STREAM_BYTES 2048

static StreamBufferHandle_t s_rx;
static volatile bool        s_attached;

/* host -> C6 : framed recon command as custom data. Returns 0 on OK. */
static int recon_host_tx(const uint8_t *buf, uint32_t len)
{
    return (esp_hosted_send_custom_data(RECON_MSGID_CMD, buf, (size_t)len) == ESP_OK)
           ? 0 : -1;
}

/* Inbound callback — RUNS IN THE RPC RX THREAD, keep it minimal. */
static void recon_on_custom_data(uint32_t msg_id, const uint8_t *data, size_t len)
{
    if (msg_id != RECON_MSGID_EVT || !data || !len || !s_rx) return;
    /* Non-blocking: if the parser is briefly behind we drop; recon is
     * best-effort / receive-only and the lists just refresh on the next event. */
    xStreamBufferSend(s_rx, data, len, 0);
}

static void recon_rx_task(void *arg)
{
    (void)arg;
    uint8_t buf[256];
    for (;;) {
        size_t n = xStreamBufferReceive(s_rx, buf, sizeof(buf), portMAX_DELAY);
        if (n) recon_client_feed(buf, (uint32_t)n);
    }
}

rc_link_write_fn recon_host_link_writer(void) { return recon_host_tx; }

esp_err_t recon_host_link_attach(void)
{
    if (!s_rx) {
        s_rx = xStreamBufferCreate(RECON_RX_STREAM_BYTES, 1);
        if (!s_rx) { ESP_LOGE(TAG, "rx stream alloc failed"); return ESP_ERR_NO_MEM; }
        if (xTaskCreate(recon_rx_task, "recon_rx", 4096, NULL, 6, NULL) != pdPASS) {
            ESP_LOGE(TAG, "rx task create failed");
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t e = esp_hosted_register_custom_callback(RECON_MSGID_EVT, recon_on_custom_data);
    s_attached = (e == ESP_OK);
    ESP_LOGI(TAG, "recon custom-data channel attached (cmd=0x%08X evt=0x%08X): %s",
             (unsigned)RECON_MSGID_CMD, (unsigned)RECON_MSGID_EVT, esp_err_to_name(e));
    return e;
}

void recon_host_link_detach(void)
{
    if (!s_attached) return;
    esp_hosted_register_custom_callback(RECON_MSGID_EVT, NULL);   /* NULL = deregister */
    s_attached = false;
    ESP_LOGI(TAG, "recon custom-data channel detached");
}

#else  /* host-less unit build: no esp-hosted */

static int recon_host_tx_stub(const uint8_t *buf, uint32_t len)
{
    (void)buf; (void)len;
    ESP_LOGW(TAG, "recon_host_tx: not an esp-hosted build");
    return -1;
}

rc_link_write_fn recon_host_link_writer(void) { return recon_host_tx_stub; }

esp_err_t recon_host_link_attach(void)
{
    ESP_LOGW(TAG, "recon_host_link_attach: not an esp-hosted build");
    return ESP_ERR_NOT_SUPPORTED;
}

void recon_host_link_detach(void) {}

#endif
