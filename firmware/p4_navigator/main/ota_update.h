/*
 * ota_update.h - over-the-air updates for the P4 app and the C6 co-processor.
 *
 * Two ways to deliver an update (no USB cable needed):
 *
 *  1. WiFi push from the PC  (ota.ps1 in the project root)
 *       POST http://<deck-ip>:8032/ota/p4   body = p4_navigator.bin
 *       POST http://<deck-ip>:8032/ota/c6   body = network_adapter.bin
 *       GET  http://<deck-ip>:8032/ota      -> running version / slot
 *     Every request must carry the header  X-OTA-Key: <key in ota_key.txt>.
 *
 *  2. SD card drop
 *       /sdcard/update/p4.bin   installed at boot, then renamed p4.bin.done
 *       /sdcard/update/c6.bin   pushed to the C6 once its link is up, renamed c6.bin.done
 *
 * The P4 app has two slots (ota_0 / ota_1) and bootloader rollback: a new image
 * boots "pending verify" and is only marked good after it has run for
 * OTA_CONFIRM_SECONDS. If it crashes or resets before that, the bootloader goes
 * back to the previous image on the next boot.
 */
#pragma once
#include <stdbool.h>

#define OTA_HTTP_PORT        8032
#define OTA_CONFIRM_SECONDS  30
#define OTA_SD_DIR           "/sdcard/update"

/* Call right after storage_mount(): installs /sdcard/update/p4.bin if present
 * (reboots on success) and arms the "mark this image good" timer. */
void ota_boot_check(void);

/* Call after net_init(): starts the WiFi OTA server whenever WiFi has an IP,
 * and pushes /sdcard/update/c6.bin to the C6 once the hosted link is up. */
void ota_start_services(void);

/* Short status line for the UI, e.g. "OTA :8032 slot ota_0 v1.0.0". */
const char *ota_status_line(void);
