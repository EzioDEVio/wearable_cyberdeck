/*
 * recon_ota.h  —  P4 host: flash the C6 with no adapter, over the ESP-Hosted
 * SDIO link, using ESP-Hosted's "host performs slave OTA" feature.
 *
 * This is the no-adapter first-flash path. The P4 streams our integrated
 * (esp-hosted-slave + recon) image to the C6; the C6 writes it to its SPARE OTA
 * slot and reboots into it. The stock firmware stays in its own slot untouched,
 * and the C6 image auto-rolls-back to stock if the P4 link doesn't come up
 * (see the rollback watchdog in the C6 app_main).
 *
 * Reference: ESP-Hosted example "ota/coprocessor_ota/mcu_host"
 *   esp_hosted_slave_ota_begin() / _write(chunk) / _end() / _activate()
 *
 * Build note: binds to the esp_hosted host OTA API. Until you build the P4 app
 * WITH esp_hosted and define RECON_OTA_STUB=0, the calls are stubbed so the
 * component still compiles. Confirm the exact API names/signatures against your
 * pinned esp_hosted version.
 */
#ifndef RECON_OTA_H
#define RECON_OTA_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RECON_OTA_OK            = 0,
    RECON_OTA_NO_LINK       = 1,  /* can't reach the C6 over SDIO */
    RECON_OTA_NO_PARTITION  = 2,  /* stock slave has no spare OTA slot -> need adapter */
    RECON_OTA_IMG_ERROR     = 3,  /* image missing/invalid */
    RECON_OTA_WRITE_FAIL    = 4,
    RECON_OTA_NOT_WIRED     = 5,  /* esp_hosted OTA API not compiled in (RECON_OTA_STUB) */
} recon_ota_result_t;

typedef void (*recon_ota_progress_cb)(int pct, const char *stage);

/* SAFE capability check — writes nothing to the active stock firmware. It
 * confirms the link, then does an OTA begin/abort which at most erases the
 * SPARE slot (never the running stock slot). Returns:
 *   RECON_OTA_OK           -> a spare OTA slot exists; no-adapter flashing will work
 *   RECON_OTA_NO_PARTITION -> stock build is single-slot; you need the USB-UART adapter
 *   RECON_OTA_NO_LINK      -> couldn't talk to the C6 */
recon_ota_result_t recon_ota_probe(void);

/* Flash the C6 from a file on the mounted SD (e.g. "/sdcard/c6_recon.bin").
 * On success the C6 reboots into the new image; the P4 should then re-establish
 * the recon link (which also confirms the image and cancels its rollback). */
recon_ota_result_t recon_ota_push_file(const char *path, recon_ota_progress_cb cb);

/* Flash the C6 from an in-memory image (e.g. embedded via EMBED_FILES). */
recon_ota_result_t recon_ota_push_mem(const uint8_t *img, size_t len, recon_ota_progress_cb cb);

const char *recon_ota_strerror(recon_ota_result_t r);

#ifdef __cplusplus
}
#endif
#endif /* RECON_OTA_H */
