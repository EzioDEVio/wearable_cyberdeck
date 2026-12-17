/*
 * recon_transport_sdio.c  —  SDIO (ESP-Hosted) backend integration hook.
 *
 * This is the ONE place that must be wired into the pinned ESP-Hosted slave
 * source for the on-board build. It is intentionally thin: recon_transport.c
 * already does all framing/dispatch. Here we only need to (a) give the transport
 * a function that pushes bytes onto a private ESP-Hosted channel, and (b) feed
 * inbound bytes from that channel back into recon_transport_feed().
 *
 * INTEGRATION STEPS (esp-hosted-mcu slave, v2.3.x):
 *   1. In the slave transport, reserve a private interface for recon. ESP-Hosted
 *      tags every SDIO payload with {if_type, if_num}. Pick an if_type/if_num not
 *      used by STA/AP/SERIAL/HCI (e.g. define ESP_RECON_IF). The host-side P4
 *      driver uses the same tag (see firmware/p4_recon_component).
 *   2. On slave RX for that tag, call:  recon_transport_feed(buf, len);
 *   3. Implement recon_sdio_tx() below to enqueue a TX buffer on that tag using
 *      the slave's existing SDIO send path, then at boot call:
 *          recon_transport_set_sdio_writer(recon_sdio_tx);
 *
 * Until these three lines are wired, build with RECON_TP_UART (the default) and
 * drive/verify the engine over the C6 UART0 header pins. Everything above the
 * link (engine, framing, UI) is identical on both backends.
 */
#include "recon_transport.h"
#include "esp_log.h"

#define TAG "recon.sdio"

/* TODO(on-board integration): replace the body with a call into the esp-hosted
 * slave's SDIO send for the reserved recon if_type. Return 0 on success. */
__attribute__((weak)) int recon_sdio_tx(const uint8_t *buf, uint32_t len)
{
    (void)buf; (void)len;
    ESP_LOGW(TAG, "recon_sdio_tx not wired to esp-hosted slave yet");
    return -1;
}

/* Call this from app_main for the SDIO build after the slave transport is up. */
void recon_transport_sdio_attach(void)
{
    recon_transport_set_sdio_writer(recon_sdio_tx);
    ESP_LOGI(TAG, "recon SDIO writer attached; feed slave RX -> recon_transport_feed()");
}
