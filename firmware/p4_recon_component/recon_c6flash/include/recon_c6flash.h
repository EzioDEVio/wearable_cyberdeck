/*
 * recon_c6flash.h  —  one-tap C6 firmware update from the P4 (no adapter).
 *
 * Embeds the integrated C6 image (firmware/c6_onboard build/network_adapter.bin)
 * into the P4 app and pushes it to the C6 over the ESP-Hosted SDIO link via
 * recon_ota. The actual write goes to the C6's SPARE OTA slot; the stock slave
 * is kept and the C6 rolls back to it if the new image can't confirm the link.
 *
 * recon_c6flash_start_task() runs the whole update on a background task (NOT the
 * LVGL/event task — the OTA is a multi-second blocking transfer) and logs every
 * step (probe -> flash -> result) so a serial monitor shows the full progress.
 * It is SELF-GATING: it runs the safe probe first and aborts (no write) if the
 * C6 has no spare slot (-> a USB-UART adapter would be required).
 */
#ifndef RECON_C6FLASH_H
#define RECON_C6FLASH_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "recon_ota.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Pointer + length of the embedded C6 image. */
void recon_c6flash_image(const uint8_t **start, size_t *len);

/* Safe capability check (writes nothing to the running stock firmware). */
recon_ota_result_t recon_c6flash_probe(void);

/* Spawn the background update task (probe -> flash -> log). Returns false if an
 * update is already running or the task couldn't be created. Observe progress
 * on the serial monitor (tag "recon.c6flash"). */
bool recon_c6flash_start_task(void);

/* True while an update task is in flight. */
bool recon_c6flash_busy(void);

/* Unattended auto-update: spawns a task that waits for the recon link to settle,
 * pings the C6 for recon caps, and — only if the C6 does NOT answer (i.e. it is
 * still the stock esp-hosted slave) — runs recon_c6flash_start_task(). A C6 that
 * already runs our recon firmware answers, so this is a no-op after the first
 * successful update. Safe either way (probe-first, spare-slot-only, rollback).
 * Call once, after recon_client is initialised. */
void recon_c6flash_autorun_if_stock(void);

#ifdef __cplusplus
}
#endif
#endif /* RECON_C6FLASH_H */
