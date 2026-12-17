/*
 * recon_transport.h  —  RECON message framing + command dispatch for the C6.
 *
 * Turns the recon_engine's events into framed RECON messages on a byte link, and
 * turns inbound framed commands into engine calls. The byte link is pluggable:
 *
 *   - RECON_TP_UART    : a real UART (works today for bench testing; also the
 *                        path over the board's C6 UART0 header pins). Use this to
 *                        validate sniff/BLE/drone before SDIO integration.
 *   - RECON_TP_SDIO    : a private channel riding the ESP-Hosted SDIO link. This
 *                        is the final on-board path; see recon_transport_sdio.c
 *                        for the one integration hook into the pinned esp-hosted
 *                        slave source.
 */
#ifndef RECON_TRANSPORT_H
#define RECON_TRANSPORT_H

#include <stdint.h>
#include "esp_err.h"
#include "recon_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { RECON_TP_UART = 0, RECON_TP_SDIO = 1 } recon_tp_backend_t;

typedef struct {
    recon_tp_backend_t backend;
    int      uart_num;     /* RECON_TP_UART: UART port */
    int      uart_tx_gpio; /* -1 to leave default */
    int      uart_rx_gpio;
    int      uart_baud;    /* default 921600 */
} recon_transport_config_t;

/* Init the transport AND the engine event wiring. Call after recon_engine_init(). */
esp_err_t recon_transport_init(const recon_transport_config_t *cfg);

/* Engine event callback bridge (registered automatically by init). Exposed so a
 * host app could re-route if needed. */
void recon_transport_on_engine_event(recon_msg_type_t type, const void *data, uint16_t len);

/* Feed raw inbound bytes from the link into the frame parser (SDIO backend calls
 * this from its RX path; the UART backend calls it internally). */
void recon_transport_feed(const uint8_t *bytes, uint32_t len);

/* Low-level: send one framed message out on the active link. */
esp_err_t recon_transport_send(recon_msg_type_t type, uint8_t seq,
                               const void *payload, uint16_t len);

/* ---- SDIO backend integration hook (implemented in recon_transport_sdio.c) --
 * Provide a function the transport can call to push bytes onto the private
 * ESP-Hosted channel, and call recon_transport_feed() from the slave RX path. */
typedef int (*recon_sdio_write_fn)(const uint8_t *buf, uint32_t len);
void recon_transport_set_sdio_writer(recon_sdio_write_fn fn);

/* Attach the SDIO backend. On the on-board build (RECON_WITH_ESP_HOSTED) this
 * registers the esp-hosted custom-data channel (cmd/evt) and the writer; in the
 * standalone build it installs the stub writer. Call from app_main after the
 * esp-hosted coprocessor is up. Defined in recon_transport_sdio.c. */
void recon_transport_sdio_attach(void);

#ifdef __cplusplus
}
#endif
#endif /* RECON_TRANSPORT_H */
