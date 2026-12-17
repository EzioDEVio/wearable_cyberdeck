# c6_onboard — integrated C6 recon firmware (esp-hosted 2.11.7 slave + recon)

This is the **on-board** C6 image: the ESP-Hosted-MCU **slave** (so the P4 keeps
normal WiFi/BT over SDIO) **plus** the passive recon engine, with recon riding
the esp-hosted **custom-data** channel. It is the image the P4 OTA-flashes onto
the C6. Passive / receive-only — it never transmits recon frames.

It is **not** vendored here (the slave is ~Espressif source generated per
version). Instead this folder is an **overlay** applied onto a freshly generated
2.11.7 slave project, reusing the recon components from `../c6_recon/components`.

## Architecture

- **C6 (this image):** esp-hosted slave + WiFi recon (promiscuous sniff, EAPOL,
  WiFi Remote-ID). `NORMAL` mode = hosted WiFi/BT bridging to the P4; recon modes
  borrow `esp_wifi` and hand it back. Built with `RECON_NO_BLE` + `RECON_ONBOARD`.
- **BLE recon is on the P4**, not here: the C6's Bluetooth is the hosted
  keyboard's HCI controller (`BT_CONTROLLER_ONLY=y`), so a NimBLE scanner can't
  also run on the C6 in the same image. The P4's own BLE host does BLE scanning +
  BLE Remote-ID (see `../p4_recon_component`).
- **Transport:** `esp_hosted_send_custom_data()` / `esp_hosted_register_custom_callback()`
  with msg-ids `RECON_MSGID_CMD` (host→C6) and `RECON_MSGID_EVT` (C6→host).
- **app_main:** `overlay/components/recon_app/recon_coproc_main.c` replaces the
  slave's built-in app_main (`CONFIG_ESP_HOSTED_COPROCESSOR_APP_MAIN=n`): NVS →
  event loop → `esp_hosted_coprocessor_init()` → recon engine + transport.

## Build (on a machine with ESP-IDF 5.5.4)

```powershell
# 1. generate the 2.11.7 slave base (once):
cd <workdir>
idf.py create-project-from-example "espressif/esp_hosted^2.11.7:slave"   # -> .\slave
Rename-Item .\slave c6_onboard

# 2. apply this overlay (copies recon components, app_main, sdkconfig, CMake flags):
pwsh <repo>/firmware/c6_onboard/setup_c6_onboard.ps1 `
     -RepoFirmware <repo>/firmware -Proj <workdir>/c6_onboard

# 3. build:
cd <workdir>/c6_onboard
idf.py set-target esp32c6
idf.py build          # -> build/network_adapter.bin  (the OTA image for the C6)
```

The overlay sets (in the generated project's top `CMakeLists.txt`, before
`project()`): `set(RECON_ONBOARD 1)` and `set(RECON_NO_BLE 1)`, and appends the
recon components to the project `COMPONENTS` list so `recon_app`'s `app_main`
is force-linked. It appends `overlay/sdkconfig.defaults.recon` to the project's
`sdkconfig.defaults`.
