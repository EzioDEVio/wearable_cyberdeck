# Cyberdeck Recon Firmware (P4 + on-board C6) — passive / receive-only

Custom firmware that turns the wearable cyberdeck's **on-board ESP32-C6** (the
radio co-processor the P4 already uses for Wi-Fi) into a **passive recon sensor**,
driven from the P4 and shown on a new "Recon" page with an animated drone radar.

> **Scope:** everything here is **receive / decode only**. There is no deauth, no
> beacon/probe spam, no fake-AP or BLE advertising, and no raw 802.11 transmission
> of any kind. The C6 only listens, parses, and reports. Normal Wi-Fi still works
> in NORMAL mode (that path is untouched). This is for the owner's **own personal
> device and authorized testing on networks/devices they control**.

## What it does

| Mode | Radio use | Function |
|---|---|---|
| **NORMAL** | stock ESP-Hosted Wi-Fi | the deck's normal internet/Net tab — unchanged |
| **WIFI_SNIFF** | promiscuous RX (hopping) | AP + station discovery, channel activity counters, **PMKID/EAPOL capture** to the P4 SD |
| **BLE_SCAN** | NimBLE observer (passive) | nearby BLE device list (name, addr, RSSI) |
| **DRONE_ID** | Wi-Fi + BLE RX | **Drone Remote ID "radar"** — decodes OpenDroneID / ASTM F3411 broadcasts (Wi-Fi beacon + BLE), plots drones on an animated scope, optional LoRa alert |

Only one mode is active at a time (one radio). Entering a recon mode suspends
normal Wi-Fi; **GPS and LoRa keep running** (separate radios), so GPS-tagged
drone bearings and wardrive-style logging still work.

## Why a custom C6 build (not Marauder)

The board's only radio is the ESP32-C6, which runs **open-source ESP-Hosted-MCU
slave** firmware (confirmed from the shipped `JC-C6-slave_v2.3.2.bin`). Marauder
does not target the C6 (it's RISC-V). So this is our own build: ESP-Hosted slave
(for NORMAL mode) + a recon engine, switchable at runtime. We reference the open
projects for *how* techniques work, but the binary is ours.

## Layout

```
firmware/
  recon_protocol/recon_protocol.h   shared P4<->C6 wire schema (one source of truth)
  c6_recon/                         ESP32-C6 firmware (ESP-IDF project)
    components/recon_engine/        mode mgr + wifi sniff + ble scan + drone decode
    components/recon_transport/     framing + dispatch (UART bench + SDIO hook)
    main/app_main.c                 entry (standalone-UART or on-board-SDIO)
  p4_navigator/                     the deck's P4 app: LoRa, maps, GPS, OTA, keyboard (own README)
  p4_recon_component/               drop-in components for the P4 Navigator app
    recon_client/                   host link + list store + capture-to-SD
    recon_ui/                       "Recon" LVGL page + animated drone radar
  tools/recon_console.py            serial bench tool to drive/verify the C6
```

## Build

Requires **ESP-IDF v5.3+** (the project README notes v5.5.4 is installed).

### C6 firmware — standalone bench build (recommended first)
Builds without ESP-Hosted so you can verify sniff/BLE/drone over serial first.
```bash
cd firmware/c6_recon
idf.py set-target esp32c6
idf.py build
```
### C6 firmware — on-board (SDIO) build
Adds the ESP-Hosted slave so NORMAL Wi-Fi keeps working and recon rides SDIO.
1. In `main/idf_component.yml` enable the `espressif/esp_hosted` dependency.
2. Add the esp-hosted-mcu **slave** sources and start it in `app_main` (see the
   `RECON_WITH_ESP_HOSTED` block), and wire the 3 lines in
   `components/recon_transport/recon_transport_sdio.c`.
3. `idf.py build` with `-DRECON_WITH_ESP_HOSTED=1`.

### P4 side
Copy `p4_recon_component/recon_client` and `recon_ui` into the P4 Navigator app's
`components/`, add `../../firmware/recon_protocol` to its `EXTRA_COMPONENT_DIRS`,
then see `p4_recon_component/README.md` for the ~6 lines that add the Recon tab.

## Flashing the C6 — two paths

### Path A (recommended, **no adapter**): ESP-Hosted slave OTA over SDIO
The stock C6 runs open ESP-Hosted, which supports **host-driven slave OTA** — the
P4 pushes our firmware to the C6 over the link they already share (Espressif's
`ota/coprocessor_ota/mcu_host` example: `esp_hosted_slave_ota_begin/write/end/
activate`). No USB-UART adapter, no boot pins.

**How the pieces fit:**
1. The **first OTA image must be the integrated build** (`RECON_WITH_ESP_HOSTED=1`,
   ESP-Hosted slave + recon). If you OTA'd the standalone/UART build you'd lose the
   link and couldn't flash again.
2. The P4 runs `recon_ota_probe()` first — a **safe check that writes nothing to
   the running stock firmware** (at most it erases the spare slot). If it returns
   `NO_PARTITION`, the stock build is single-slot and you need Path B.
3. The P4 streams the image with `recon_ota_push_file("/sdcard/c6_recon.bin", cb)`
   (see `p4_recon_component/recon_ota`). The C6 writes it to its **spare** OTA slot
   and reboots into it.
4. **Anti-brick auto-rollback:** the new C6 image is booted as *pending-verify* and
   marks itself valid **only after the P4 link is confirmed** (first recon command
   received). If the link never comes up within ~40 s it reboots and the bootloader
   **reverts to the stock slot automatically** (enabled by
   `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). So a bad image self-heals back to stock.

**Backup/rollback on Path A:**
- Your **stock firmware is never erased** — OTA writes the spare slot, stock stays
  in its own slot. Rollback = boot the stock slot (auto-rollback, or
  `esp_ota_set_boot_partition` back to it, or OTA the stock image in again).
- The board docs ship the exact stock image (`8-Burn operation/Burn files/
  JC-C6-slave_v2.3.2.bin`) as a second copy to OTA back if ever needed.
- **Gap:** without the adapter you cannot take a full byte-for-byte flash *dump*
  (NVS / radio calibration). App OTA never touches those partitions, so this is
  low-stakes — but it's the one thing Path A can't give you.
- Flashing the **P4** itself (to add the OTA pusher + Recon page) is over its own
  USB (COM3) — also no adapter.

### Path B (fallback, needs a **$3 adapter**): direct UART
Only needed if the probe shows the stock slave has no spare OTA slot. Use a **3.3 V
USB-UART adapter** — a **CH340 or CP2102** module (~$3; the board docs ship the
CH340 driver, so CH340 is the expected one). This path also lets you take a real
full-flash backup.

#### Wiring to flash/read the C6 (Path B)
The C6's programming pins are on the JP1 header:
`pin20 C6_U0RXD, pin22 C6_U0TXD, pin24 C6_IO9 (boot), pin26 C6_CHIP_PU (reset)` +
`3V3` + `GND`. Connect a 3.3 V USB-UART adapter:
adapter TX→pin20, adapter RX→pin22, GND→GND. To enter download mode: tie
**C6_IO9 (pin24) to GND**, briefly tie **C6_CHIP_PU (pin26) to GND** and release,
then run esptool. (The P4 can also reset the C6 via its GPIO54, but it cannot pull
IO9 — so first flash uses the adapter.)

### 1. Back up the C6 (before flashing)
```bash
# identify flash size first
esptool --chip esp32c6 --port <C6_PORT> flash_id
# full dump (use the real size; 4MB shown)
esptool --chip esp32c6 --port <C6_PORT> --baud 921600 read_flash 0 0x400000 c6_stock_backup.bin
```
Keep `c6_stock_backup.bin`. The board docs also ship `8-Burn operation/Burn files/
JC-C6-slave_v2.3.2.bin` as a secondary recovery image, but your own full dump is
the authoritative backup.

### 2. Back up the P4 (recommended)
COM3 on your PC is the P4's port. Over the board's burn USB:
```bash
esptool --chip esp32p4 --port COM3 flash_id
esptool --chip esp32p4 --port COM3 --baud 921600 read_flash 0 0x1000000 p4_stock_backup.bin
```
(adjust size to the reported flash size). You will reflash the P4 only when you add
the Recon page to the Navigator app; keep this image to roll the P4 back too.

### 3. Flash the recon build to the C6
```bash
cd firmware/c6_recon
idf.py --chip esp32c6 --port <C6_PORT> flash monitor
```

### 4. Roll back (restore stock)
```bash
# C6 back to exactly what shipped:
esptool --chip esp32c6 --port <C6_PORT> --baud 921600 write_flash 0 c6_stock_backup.bin
# (or, as a fallback, write the shipped slave app image at its offset)
# P4 back to stock (if you reflashed it):
esptool --chip esp32p4 --port COM3 --baud 921600 write_flash 0 p4_stock_backup.bin
```
After restoring the C6, NORMAL Wi-Fi behaves exactly as before.

## Test (standalone build, over serial)
```bash
pip install pyserial
python firmware/tools/recon_console.py --port <C6_PORT> --baud 921600
# then:
caps
mode wifi
sniff on            # watch AP/STA/EAPOL lines
mode ble
ble on              # watch BLE device lines
mode drone
drone on            # fly/replay a Remote ID beacon nearby -> DRONE lines
```
Verify each mode prints events, then move on to the SDIO integration + the P4 UI.

## Known items to verify on silicon
- **Wi-Fi + BLE coexistence in DRONE_ID** (both receive at once) — confirm the C6
  decodes both transports with software coexistence enabled.
- **OpenDroneID Wi-Fi vendor-IE OUI** (`FA:0B:BC`/type `0x0D`) and field offsets —
  validated against opendroneid-core-c + receiver-android, but worth a live-capture
  check; NAN transport is not decoded yet (beacon + BLE are).
- **SDIO private channel** — the 3-line hook in `recon_transport_sdio.c` must be
  wired into the pinned esp-hosted slave; until then use the UART build.

## References
- `opendroneid/opendroneid-core-c` (message encoding/offsets)
- `opendroneid/receiver-android` (BLE company 0xFFFA / app 0x0D framing)
- `cemaxecuter` RemoteIDReceiver / Mesh Mapper (field cross-check)
- Espressif ESP-Hosted-MCU (C6 slave base) and ESP-IDF Wi-Fi/NimBLE docs
