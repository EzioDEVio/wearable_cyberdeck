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
- `recon_ble_p4/` — **BLE recon on the P4**. The on-board C6 recon image is Wi-Fi-only
  (it hands its BT controller to the P4 for the keyboard), so BLE scanning and BLE
  Remote-ID run here on the P4's own NimBLE host, alongside the keyboard. **Passive
  discovery only** — no SCAN_REQ is transmitted. Decoded devices/drones are injected
  into `recon_client`, so the UI renders them like C6 events. Shares the ODID decoder
  `firmware/recon_protocol/odid_decode.h` with the C6 Wi-Fi Remote-ID path.

All are **receive/decode only** — the P4 drives the C6, listens on its own NimBLE
host, and renders results; nothing transmits in a way that disrupts other devices.

### Who does what per mode
| Recon mode | C6 (Wi-Fi radio) | P4 (NimBLE host) |
|------------|------------------|------------------|
| Wi-Fi Sniff | promiscuous sniff + channel hop | — |
| BLE Scan | stays NORMAL (Wi-Fi unaffected) | passive scan → device list |
| Drone Radar | Wi-Fi Remote-ID (beacon/NAN) | BLE Remote-ID (0xFFFA) |
| Flock | promiscuous sniff all (beacons + probes) | passive BLE scan |

The keyboard keeps working in every mode; BLE Scan / Drone Radar / Flock add a
passive scanner to the same NimBLE host.

### Drone Radar
An animated sweeping scope with: a cached static background (range rings +
compass N/E/S/W + range labels) memcpy'd each frame so only the moving parts
cost CPU; a comet-trail sweep; a sonar detection ping on every new contact;
breathing glow-halo blips; a targeting reticle + heading vector on the newest
contact; and an operator/pilot marker (diamond + dashed tie-line) when the RID
System message carries the operator location. A live stats strip (CONTACTS /
CLOSEST / SIGNAL) sits under the scope, and each contact gets a detail card
(ID, UA type, RID source, RSSI bar, dist/alt/speed/heading, age). Feed the deck
GPS via `recon_ui_set_own_pos()` for true bearings; without it, contacts are
placed by RSSI with a dashed "estimated" ring.

### Flock detector (passive ALPR-camera watch)
`recon_protocol/flock_sig.h` is a header-only signature matcher drawn from the
open-source community sets (colonelpanichacks/flock-you and forks, DeFlock).
`recon_client` runs it centrally over the Wi-Fi AP/STA and BLE records it
already stores, so both C6 Wi-Fi frames and P4 BLE adverts are matched, and
keeps a Flock list (`recon_client_get_flock()`). Matched on:
- Wi-Fi: 34 OUIs (Flock's registered `b4:1e:52` → HIGH; community/firmware set →
  MED) and `Flock-*` SSIDs (HIGH);
- BLE: names `Penguin-*` / `FS Ext Battery` (HIGH), `DfuTarg` + bare numeric
  (LOW), and the `0x09C8` (XUNTONG) manufacturer id (MED).

Every hit carries a **confidence** (LOW/MED/HIGH) shown in the UI, because the
OUI lists are community-maintained and evolve — MED/LOW are hints, not proof.
Entirely passive: it only recognises frames already received; nothing is
transmitted, and it never connects to or interferes with any camera.

**Required NimBLE config.** The scanner needs the NimBLE *observer* role, which
the keyboard-only app leaves off. Add to the app's `sdkconfig.defaults` and
regenerate `sdkconfig` (delete it or run menuconfig):
```
CONFIG_BT_NIMBLE_ROLE_OBSERVER=y
```
Without it, `ble_gap_disc()` compiles but returns `BLE_HS_ENOTSUP`, so BLE Scan /
Drone Radar would find nothing. CENTRAL is **not** needed (we only observe); the
existing PERIPHERAL/BROADCASTER roles (the keyboard) are unaffected. The scanner
also guards on `ble_hs_synced()`, so starting it before the host syncs is safe.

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
Chosen placement: the Recon tool opens as a **full-screen layer** from the TOOLS
(Utilities) tab, not as an 11th tab. The glue lives in
`examples/p4_navigator/page_recon.c` + `page_recon.h` (copy into the app's
`main/ui/`; `main/` already globs `ui/*.c`). It owns both the client wiring and
the full-screen layer, using the deck's own `ui_fullscreen()`/`ui_btn()`/
`ui_label()` and palette; `recon_ui.c` stays deck-agnostic. **Verified building
in p4_navigator (IDF 5.5.4, esp32p4).**

Two integration points in the app:

1. **`net.c`** — call the wiring once in `net_task`, right after `esp_wifi_init()`
   succeeds (same spot as `ble_kbd_init()`; the esp-hosted link is up there):
   ```c
   #include "page_recon.h"
   page_recon_link_init();     // recon_client_init + recon_host_link_attach
   ```
   `net_status_t.ready` is only raised on STA start / Wi-Fi-off, so it is **not**
   the hook — use the post-`esp_wifi_init()` point. The link is independent of
   whether Wi-Fi is enabled in settings.

2. **`page_utils.c`** — add the entry button (the app's `ui_btn` signature is
   `ui_btn(parent, text, cb, user)`):
   ```c
   #include "page_recon.h"
   static void recon_btn_cb(lv_event_t *e){ (void)e; page_recon_open(); }
   /* inside the tools list (LV_SYMBOL_WARNING renders; raw U+26A0 is tofu): */
   ui_btn_red(list, LV_SYMBOL_WARNING " RECON", recon_btn_cb, NULL);
   ```

`page_recon_open()` shows a toast instead of opening if the link isn't initialised
yet, and BACK **hides** the layer (does not delete it) because recon_ui's 80 ms
timer holds pointers into the page — see the header of `page_recon.c`.

## 3. (optional) Feed GPS for real drone bearings
When the deck has a GPS fix, call:
```c
recon_ui_set_own_pos(lat_1e7, lon_1e7, true);
```
With a fix, drones that broadcast a location are plotted at their true bearing and
range on the radar. Without it, they're placed by signal strength (range) at a
stable angle and ringed grey to show the bearing is estimated.

## 3b. Flashing the C6 from the deck (no adapter) — recon_c6flash
`recon_c6flash/` embeds the integrated C6 image and flashes it to the C6 over the
existing SDIO link — **no USB-UART adapter**. It is the "Phase 2" step and is kept
separate so the normal app build doesn't depend on the ~1.2 MB image.

Integration (do this only for the C6-flash build):
1. Build the C6 image first: `firmware/c6_onboard` → `build/network_adapter.bin`.
2. Copy that file into `components/recon_c6flash/network_adapter.bin` (not committed;
   `EMBED_FILES` fails the build if it's missing — that's the reminder).
3. Add `recon_c6flash` to the app's `main/CMakeLists.txt` REQUIRES.
4. The Recon page's footer gains an **"UPDATE C6 FW"** button (see
   `examples/p4_navigator/page_recon.c`). One tap runs it on a background task:
   **safe probe → (if a spare slot exists) write to the spare slot → log**. The
   stock slave is kept; the C6 rolls back to it if the new image can't confirm the
   P4 link. Watch the serial monitor (tag `recon.c6flash`) for probe/flash/result.
   If the probe reports no spare slot, it aborts without writing (that case needs
   the adapter).

Do this with the deck in view the first time — it's the only step that writes to
the C6.

## 4. Captures
PMKID/EAPOL frames stream from the C6 and are written to `<capture_dir>/eapol_*.bin`
as length-prefixed raw 802.11 frames (`[u16 len][frame]…`). Convert to pcap or a
hashcat 22000 file on a PC. On the deck the SD card mounts at `SD_ROOT` (`/sdcard`),
so `capture_dir` is `"/sdcard/captures"` (the glue creates it at init). The
component's built-in default is `/captures`; always pass the right path for your
mount via `recon_client_config_t.capture_dir`.

## Notes
- LVGL 9 is assumed (the app uses LVGL 9). If your managed LVGL component is named
  `lvgl__lvgl`, change the `REQUIRES` in `recon_ui/CMakeLists.txt`.
- The radar allocates a ~96 KB RGB565 canvas from PSRAM (falls back to internal).
- Entering a recon mode suspends NORMAL Wi-Fi on the C6; grey out the Net tab's
  Wi-Fi actions while the Recon page holds a recon mode (the mode banner says so).
