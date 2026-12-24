# Cyberdeck P4 Navigator

Firmware for the **Guition JC4880P443C_I_W** (ESP32-P4 + ESP32-C6, 4.3" 480x800 touch) that turns it into a
cyberdeck companion screen with:

- **ATGM336H GPS + BeiDou** (UART NMEA, auto baud detect)
- **XIAO ESP32S3 + Wio-SX1262 running Meshtastic** (UART, Meshtastic stream protobuf API)
- An 800x480 landscape LVGL 9 UI with 10 tabs, styled after the cyberdeck wallpaper (black, green circuit traces,
  yellow/black hazard stripes, stencil type)

| Tab | What it does |
|---|---|
| **Home** | Wallpaper, big stencil clock (GPS/NTP time), status tiles for GPS, mesh, WiFi, audio, battery/SD |
| **LoRa** | Meshtastic chats, one per channel and per person, with delivery ticks and history kept on the SD card. Node list with distance and bearing, trace route, quick messages, SOS (repeats every 60 s) and incoming SOS alert, tap-to-navigate on shared positions |
| **Nav** | Compass, radar and satellite views, plus an offline map: map styles, area packs, place search, pins and waypoints, GPS trail, tappable mesh nodes with a "show all nodes" button, recon sightings, MGRS, GPX export, automatic night mode |
| **Music** | MP3/WAV player for `/music` on the SD card |
| **Files** | SD card viewer (images, PDF text, text files) and USB drive mode, which exposes the card to a PC |
| **Games** | Chess, Snake, Stack Ops |
| **Net** | WiFi through the on-board ESP32-C6: scan, connect, forget, radio off ("offline mode"), NTP time sync |
| **Tools** | Stopwatch, countdown, flashlight, SOS screen beacon, position formats, system monitor, and the Recon page (see [`../README.md`](../README.md)) |
| **Keys** | Bluetooth keyboard and touchpad for the cyberdeck's Raspberry Pi |
| **Setup** | Display, sound, time, units, GPS, mesh and night mode settings |

The on-screen keyboard shows the text being typed in a bar above the keys.

## Wiring

Everything goes to the **2x13 pin header** (JP1). Pin numbers below are header pin numbers
(odd = left column, even = right column, pin 1 is the top-left `3V3`).

```
 JP1 header                         ATGM336H GPS+BDS
 pin 1  3V3   ───────────────────── VCC
 pin 5  GND   ───────────────────── GND
 pin 19 GPIO32 (P4 RX) ◄─────────── TX
 pin 8  GPIO33 (P4 TX) ───────────► RX
 pin 21 GPIO28 (optional) ◄──────── PPS

 JP1 header                         XIAO ESP32S3 + Wio-SX1262
 pin 2  5V    ───────────────────── 5V   (or power the XIAO from its own USB-C / battery)
 pin 6  GND   ───────────────────── GND  (always connect GND)
 pin 10 GPIO31 (P4 RX) ◄─────────── D6 / GPIO43 (TX)
 pin 12 GPIO30 (P4 TX) ───────────► D7 / GPIO44 (RX)
```

Notes:
- Both modules are 3.3 V logic, so no level shifters are needed. The ATGM336H runs from 3.3 V to 5 V.
- **Don't use the MX1.25 "UART" connector (GPIO26/27) for the radio.** On this board it is wired to the on-board
  MAX485 RS-485 transceiver, whose receiver output actively drives the RX1 line and would fight the XIAO.
- Avoid header pins GPIO34/GPIO35 (strapping pins). Free spare pins: GPIO29, 49, 50, 51, 52.
- Keep the GPS antenna (ceramic patch) facing the sky and away from the LoRa antenna and the display.
- Speaker: MX1.25 2P speaker port. LiPo: MX1.25 2P battery port (battery % is read on GPIO53).

## Meshtastic radio setup (one-time)

Flash Meshtastic to the XIAO ESP32S3 (Seeed XIAO ESP32S3 + Wio-SX1262 target) with the web flasher, then in the
Meshtastic app (Bluetooth or USB) set **Module config → Serial**:

| Setting | Value |
|---|---|
| Enabled | on |
| Mode | **PROTO** |
| Baud | **115200** |
| RX pin | **44** |
| TX pin | **43** |
| Echo | off |

Also set your LoRa region in **Radio config → LoRa**. The P4 then shows up as a client of the radio: it requests the
node database on boot, shows every text message, and can send broadcasts, direct messages and position reports.

## SD card

FAT32, 32 GB or smaller. Everything is optional.

```
/music/                *.mp3, *.wav
/images/               *.jpg, *.png, *.bmp   (800x480 or smaller decodes fastest)
/maps/areas.txt        one line per area: name S W N E zmin zmax
/maps/<style>/<pack>/  {z}/{x}/{y}.r565 tiles, style = amber, night or street
/maps/places.txt       place search index
/update/p4.bin, c6.bin firmware to install at boot
```

The deck itself writes `/mesh` (message history), `/tracks` and `/gpx` (where you have been), `/recon` and
`/captures`. These are personal: do not publish a copy of the card.

## Offline maps

`tools/` builds the map packs on a PC. Run each script with `--help` for its options.

1. `osm_fetch.py` downloads OpenStreetMap data for a bounding box.
2. `osm_sea.py` builds sea polygons from the coastline, for coastal areas.
3. `osm_render.py` renders the tiles, once per style.
4. `build_places.py` builds `places.txt`.

`fetch_map_tiles.py` fetches USGS satellite or topo tiles (public domain) instead.
Map data is © OpenStreetMap contributors, ODbL. Keep that credit if you share rendered tiles.

## Files you supply before building

These are ignored by git on purpose.

| File | Where it comes from |
|---|---|
| `main/assets/stencil.ttf` | The Stencil font may not be redistributed. The build copies it from `C:\Windows\Fonts` if it is there. Otherwise save another stencil TTF under this name, for example "Black Ops One" (OFL). |
| `../p4_recon_component/recon_c6flash/network_adapter.bin` | The C6 image, built from [`../c6_onboard`](../c6_onboard). The deck updates its C6 from it. |
| `ota_key.txt` | Made by the first build. It is the password for WiFi updates and is compiled into the firmware, so do not share it or your built `.bin`. |

## Build and flash

Needs ESP-IDF **v5.5.4**. `build.ps1` expects it in `C:\Espressif\esp-idf-v5.5.4`.

```powershell
.\build.ps1                 # build only
.\build.ps1 -Flash COM3     # first install over USB, then open the monitor
```

The first build downloads the managed components. Tested versions: lvgl 9.5.0, esp_lvgl_port 2.8.0~1,
esp_hosted 2.11.7, esp_wifi_remote 1.6.5, esp_jpeg 1.3.2, esp_tinyusb 1.7.6~2, esp-audio-player 1.0.7.

## Updates without USB

`partitions.csv` has two app slots. A new image has to run for 30 seconds before it is kept; if it resets
earlier, the bootloader goes back to the previous one.

```powershell
.\ota.ps1 -Ip <deck-ip>     # build and send over WiFi; the IP is on the Net tab and is remembered
.\ota.ps1 -Info             # what the deck is running
.\ota.ps1 -Sd E:\           # copy the image to an SD card instead
.\ota.ps1 -Target c6 -File <network_adapter.bin>
```

The update server speaks plain HTTP on port 8032, so use it only on a network you trust.

## Project layout

```
main/
  app_config.h      pin map + constants
  gps.c, geo.c      NMEA parser; distance, bearing, position formats, sun elevation
  mesh.c, pb.c      Meshtastic stream API client + tiny protobuf codec
  maptiles.c        map tile cache and area packs
  places.c, tracklog.c, sightings.c   place search, GPS trail + GPX, recon sightings
  net.c             WiFi via ESP32-C6 + SNTP
  ble_kbd.c         Bluetooth keyboard
  ota_update.c      WiFi and SD card updates
  storage.c, usbdrive.c, settings.c, power.c, music.c, sfx.c, imgdec.c, pdftext.c
  ui/               LVGL UI: theme, shell, one file per page
components/         BSP for this board: Espressif components (Apache-2.0) with the board vendor's changes
tools/              map preparation scripts (PC)
```

The recon components are not duplicated here: the build takes them from `../p4_recon_component` and
`../recon_protocol`. `main/third_party/stb_image.h` is public domain / MIT.
