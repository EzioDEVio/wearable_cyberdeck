/*
 * recon_host_link.h  —  P4 host transport for the recon link over the
 * ESP-Hosted "custom data" channel (esp_hosted 2.11.x).
 *
 * This is the host-side counterpart of the C6's recon_transport_sdio.c. It
 * rides the same supported custom-data extension point — no private if_type,
 * no change to the esp-hosted transport:
 *   host -> C6 : esp_hosted_send_custom_data(RECON_MSGID_CMD, ...)
 *   C6 -> host : esp_hosted_register_custom_callback(RECON_MSGID_EVT, cb)
 *
 * Wire it into recon_client as the byte link:
 *   recon_client_config_t cc = {
 *       .link_write  = recon_host_link_writer(),   // host -> C6
 *       .on_update   = on_recon_update,
 *       .capture_dir = "/captures",
 *   };
 *   recon_client_init(&cc);
 *   recon_host_link_attach();      // AFTER esp_hosted is up (net ready)
 *
 * The inbound callback runs in the esp-hosted RPC RX thread and only copies
 * bytes into a stream buffer; a dedicated task drains it into
 * recon_client_feed().
 */
#ifndef RECON_HOST_LINK_H
#define RECON_HOST_LINK_H

#include "recon_client.h"   /* rc_link_write_fn */

#ifdef __cplusplus
extern "C" {
#endif

/* Returns the writer to put in recon_client_config_t.link_write. Never NULL. */
rc_link_write_fn recon_host_link_writer(void);

/* Register the inbound custom-data callback and start the RX drain task.
 * Call once, AFTER the esp-hosted link to the C6 is up (e.g. after the deck's
 * net_task reports ready). Safe to call again (idempotent). */
esp_err_t recon_host_link_attach(void);

/* Stop receiving (deregister the callback). The RX task stays parked. */
void recon_host_link_detach(void);

#ifdef __cplusplus
}
#endif
#endif /* RECON_HOST_LINK_H */
