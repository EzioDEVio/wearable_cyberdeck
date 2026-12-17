# P4 Recon component — integration into the Navigator app

Two drop-in ESP-IDF components for the existing ESP32-P4 Navigator firmware:

- `recon_client/` — host side of the C6 link: sends commands, parses events, keeps
  AP/station/BLE/drone lists, writes PMKID/EAPOL captures to the SD under `/captures`.
- `recon_ui/` — the "Recon" LVGL page (mode bar + Wi-Fi/BLE tables + animated drone
  radar). Talks only to `recon_client`.
- `recon_ota/` — **no-adapter C6 flashing**: pushes the C6 image over the ESP-Hosted
  SDIO link (`recon_ota_probe()` to safely check, then `recon_ota_push_file()`).
  See the main `firmware/README.md` "Path A". Build the P4 app WITH `esp_hosted`
  and `-DRECON_OTA_STUB=0` to bind the real OTA API.

Both are **receive/decode only** — the P4 just drives the C6 and renders results.

## 1. Add the components
Copy both folders into the Navigator app's `components/`, and make the shared
schema resolvable by adding to the app's top-level `CMakeLists.txt`:
```cmake
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_SOURCE_DIR}/../firmware/recon_protocol")
```
(adjust the path to wherever `firmware/recon_protocol` lives relative to the app).

## 2. Provide the link to the C6
`recon_client` is link-agnostic. Give it a writer and feed it RX bytes.

**On-board (final):** use `recon_host_link.c` (shipped in `recon_client/`). It is
the host-side counterpart of the C6's `recon_transport_sdio.c` and rides the same
supported ESP-Hosted **custom-data** channel (esp_hosted 2.11.x) — no private
if_type, no transport changes:

| direction | call | msg-id |
|-----------|------|--------|
| host → C6 | `esp_hosted_send_custom_data(RECON_MSGID_CMD, …)` | `0x5245434D` `'RECM'` |
| C6 → host | `esp_hosted_register_custom_callback(RECON_MSGID_EVT, cb)` | `0x52454556` `'REEV'` |

`recon_host_link_attach()` registers the inbound callback and starts an RX task
that drains into `recon_client_feed()` — you do **not** wire RX yourself.

```c
#include "recon_client.h"
#include "recon_host_link.h"

static void on_recon_update(void){ recon_ui_mark_dirty(); }   // thread-safe flag

void recon_feature_init(void){
    recon_client_config_t cc = {
        .link_write  = recon_host_link_writer(),   // host -> C6 (custom-data)
        .on_update   = on_recon_update,
        .capture_dir = "/captures",                // must exist on the mounted SD
    };
    recon_client_init(&cc);
    recon_host_link_attach();      // AFTER esp_hosted is up — see note below
}
```

**Call `recon_host_link_attach()` only after the esp-hosted link to the C6 is
up.** In the Navigator app that is after `net_task` reports ready (the C6 link
comes up once `esp_wifi_init` succeeds). Registering earlier is harmless but the
callback won't fire until the slave is running.

**Bench (first):** `recon_client` can equally take a UART writer and be fed from a
UART RX ISR — the API is identical; only the writer/feed differ.

## 2b. Full-screen Recon from the TOOLS tab
Ezio's chosen placement: the Recon tool opens as a **full-screen layer** from the
TOOLS (Utilities) tab, not as an 11th tab. The glue lives in
`examples/p4_navigator/page_recon.c` + `page_recon.h` (copy into the app's
`main/ui/`). It uses the deck's own `ui_fullscreen()` and palette; `recon_ui.c`
itself stays deck-agnostic. Add the entry button to `page_utils.c`:

```c
#include "page_recon.h"
/* inside page_utils_create(...) — a RECON button among the tools: */
lv_obj_t *b = ui_btn(tab, "\xE2\x9A\xA0 RECON");   // or ui_btn_red(...)
lv_obj_add_event_cb(b, recon_btn_cb, LV_EVENT_CLICKED, NULL);
/* ... */
static void recon_btn_cb(lv_event_t *e){ (void)e; page_recon_open(); }
```
`page_recon.c` is marked where to confirm the exact `ui.h` helper names.

## 3. (optional) Feed GPS for real drone bearings
When the deck has a GPS fix, call:
```c
recon_ui_set_own_pos(lat_1e7, lon_1e7, true);
```
With a fix, drones that broadcast a location are plotted at their true bearing and
range on the radar. Without it, they're placed by signal strength (range) at a
stable angle and ringed grey to show the bearing is estimated.

## 4. Captures
PMKID/EAPOL frames stream from the C6 and are written to `/captures/eapol_*.bin`
as length-prefixed raw 802.11 frames (`[u16 len][frame]…`). Convert to pcap or a
hashcat 22000 file on a PC. Create `/captures` on the SD (or change `capture_dir`).

## Notes
- LVGL 9 is assumed (the app uses LVGL 9). If your managed LVGL component is named
  `lvgl__lvgl`, change the `REQUIRES` in `recon_ui/CMakeLists.txt`.
- The radar allocates a ~96 KB RGB565 canvas from PSRAM (falls back to internal).
- Entering a recon mode suspends NORMAL Wi-Fi on the C6; grey out the Net tab's
  Wi-Fi actions while the Recon page holds a recon mode (the mode banner says so).
