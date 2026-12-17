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

**On-board (final):** use the private ESP-Hosted SDIO channel — the host-side
counterpart of `recon_transport_sdio.c`. `link_write` enqueues on the recon
if_type; your SDIO RX handler calls `recon_client_feed(buf,len)`.

**Bench (first):** point it at a UART wired to the C6.

```c
#include "recon_client.h"
#include "recon_ui.h"

static int c6_write(const uint8_t *b, uint32_t n){ /* sdio or uart send */ return 0; }
static void on_recon_update(void){ recon_ui_mark_dirty(); }   // thread-safe flag

void recon_feature_init(lv_obj_t *tabview){
    recon_client_config_t cc = {
        .link_write  = c6_write,
        .on_update   = on_recon_update,
        .capture_dir = "/captures",     // must exist on the mounted SD
    };
    recon_client_init(&cc);

    lv_obj_t *tab = lv_tabview_add_tab(tabview, "Recon");   // or any container
    recon_ui_create(tab);
}
```
Call `recon_feature_init(...)` where the other tabs are built. From your SDIO/UART
RX path call `recon_client_feed(bytes, len)`.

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
