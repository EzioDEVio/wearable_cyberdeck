# P4-side BLE recon (NimBLE passive scan + Remote ID). Shares the app's NimBLE
# host (component "bt"). Receive/decode only.
idf_component_register(
    SRCS "recon_ble_p4.c"
    INCLUDE_DIRS "include"
    REQUIRES recon_client recon_protocol bt esp_timer
)
