/* page_recon.h — Navigator-app glue for the Recon tool (full-screen from TOOLS). */
#ifndef PAGE_RECON_H
#define PAGE_RECON_H
#ifdef __cplusplus
extern "C" {
#endif

/* Wire the recon client to the C6 over the esp-hosted custom-data channel.
 * Call ONCE from net_task, right after esp_wifi_init() succeeds (same spot as
 * ble_kbd_init — the esp-hosted link is up there). Safe when Wi-Fi is disabled
 * in settings; the link is independent of STA state. */
void page_recon_link_init(void);

/* Open the Recon tool as a full-screen layer. Call from the RECON button on the
 * Utilities (TOOLS) page. If the C6 link isn't initialised yet it shows a toast
 * instead of opening (the recon client's lock would otherwise be NULL). */
void page_recon_open(void);

#ifdef __cplusplus
}
#endif
#endif /* PAGE_RECON_H */
