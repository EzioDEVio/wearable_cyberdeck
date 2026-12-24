# Wearable Cyberdeck (Pip-Boy Style)

![Wearable Cyberdeck](wearable_cyberdeck_thumbnail.jpeg)

A dual-computer, arm-mounted wearable cyberdeck inspired by the wrist computers of post-apocalyptic games. Designed for off-grid survival operations, it combines an **ESP32-P4** touchscreen running a custom survival HUD with a **Raspberry Pi Zero** and a 3.5" Waveshare display mounted in the lid—powered by a LiPo cell, 5V boost converter, and an integrated mini solar panel.

Every enclosure part was 3D printed, finished in olive drab spray paint with hand-drawn markings, then wired, soldered, and tested for real-world wearable use.

---

## Features

- **Dual-Computer Architecture:**
  - **ESP32-P4 Touchscreen (Primary HUD):** Custom survival interface featuring:
    - GPS navigation & coordinates
    - LoRa mesh chat (Meshtastic-compatible off-grid messaging)
    - Flashlight & SOS beacon
    - System monitor
    - Wi-Fi (via ESP32-C6)
    - Built-in games, file browser, and music player
  - **Raspberry Pi Zero (Lid Display):** Paired with a 3.5" Waveshare LCD for secondary Linux computing tasks.
- **Off-Grid Power & Solar:** 1000 mAh 3.7V LiPo battery stepped up through a 5V DC-DC boost converter, topped up by a mini solar panel built directly into the lid.
- **Long-Range Comms:** Dedicated LoRa radio module with an external SMA antenna.

---

## Parts List

- ESP32-P4 touchscreen board (with ESP32-C6 Wi-Fi)
- Raspberry Pi Zero + Waveshare 3.5" LCD
- LoRa radio module + SMA antenna
- GPS module
- 1000 mAh 3.7V LiPo battery
- DC-DC boost converter (5V)
- Mini solar panel
- 3D-printed enclosure, olive drab spray paint, and paint markers



## 3D Files

All `.stl` / `.3mf` / CAD files for the enclosure are included in this repository.

---

## Firmware

The ESP32-P4 screen runs [`firmware/p4_navigator`](firmware/p4_navigator): LoRa messaging, offline maps, GPS
navigation, music, files, games and a Bluetooth keyboard for the Pi. The passive recon tools are described in
[`firmware/README.md`](firmware/README.md).

## Disclaimer

This is a fan-inspired DIY build. It is not affiliated with or endorsed by any game publisher.

`#cyberdeck` `#esp32` `#raspberrypi` `#lora` `#meshtastic` `#diy` `#3dprinting` `#maker` `#wearabletech`
