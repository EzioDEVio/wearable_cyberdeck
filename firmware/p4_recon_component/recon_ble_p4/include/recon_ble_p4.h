/*
 * recon_ble_p4.h  —  P4-side BLE recon (scanning + Remote ID).
 *
 * The on-board C6 recon image is Wi-Fi-only (it hands its BT controller to the
 * P4 for the keyboard), so BLE recon runs here on the P4's own NimBLE host,
 * alongside the existing HID keyboard advertising/connection.
 *
 * RECEIVE / DECODE ONLY: PASSIVE discovery (no SCAN_REQ is transmitted), so it
 * only listens. Decoded devices and BLE Remote-ID drones are injected into the
 * shared recon_client lists, so the Recon UI renders them exactly like C6
 * events.
 *
 * Usage:
 *   recon_ble_p4_init();     // once, after recon_client_init(); registers the
 *                            // local-BLE driver with recon_client
 * The Recon UI then starts/stops scanning via recon_client when BLE Scan or
 * Drone Radar mode is entered. The NimBLE host itself must already be up
 * (ble_kbd owns it); this module never initialises or deinitialises the host.
 */
#ifndef RECON_BLE_P4_H
#define RECON_BLE_P4_H

#ifdef __cplusplus
extern "C" {
#endif

/* Register this module as recon_client's local-BLE driver. Call once after
 * recon_client_init(). Does not start scanning. */
void recon_ble_p4_init(void);

/* Start / stop passive BLE discovery on the shared NimBLE host. Idempotent.
 * (Normally driven by the UI through recon_client, not called directly.) */
void recon_ble_p4_start(void);
void recon_ble_p4_stop(void);

#ifdef __cplusplus
}
#endif
#endif /* RECON_BLE_P4_H */
